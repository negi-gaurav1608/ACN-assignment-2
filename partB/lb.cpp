#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "nlohmann/json.hpp"
using json = nlohmann::json;


static const int NUM_BACKENDS = 4;
static const int CONNECT_TIMEOUT_MS = 2000;
static const int BACKEND_IO_TIMEOUT_MS = 30000;
static const int CLIENT_HEADER_TIMEOUT_MS = 5000;
static const size_t MAX_HEADER_LEN = 4096;


// State kept for each backend. Atomics because the health threads write
// these values while the client threads read them.
struct Backend {
    std::string ip;
    int port = 0;
    std::atomic<long long> forwarded{0};     // requests sent to this backend
    std::atomic<bool> healthy{true};         // result of the last probe
    std::atomic<long long> queue_depth{0};   // depth reported by the last probe
    std::atomic<long long> in_flight{0};     // exchanges open right now
};
static Backend g_backends[NUM_BACKENDS];

static std::string g_lb_ip;
static int g_lb_port = 0;
static int g_health_interval_ms = 1000;
static std::string g_algo = "rr";

static volatile sig_atomic_t g_stop = 0;
static std::atomic<int> g_active{0};

static std::mutex g_log_mu;
static std::ofstream g_log;

static std::mutex g_health_log_mu;
static std::ofstream g_health_log;

// wall clock in ms, only used for log timestamps
static long long epoch_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

static void log_line(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    if (g_log.is_open()) {
        g_log << epoch_ms() << " " << s << std::endl;
    }
}

static void health_log_line(int backend, const std::string& status, double rtt_ms, long long depth) {
    std::lock_guard<std::mutex> lk(g_health_log_mu);
    if (g_health_log.is_open()) {
        g_health_log << epoch_ms() << "," << backend << "," << status << ","
                     << rtt_ms << "," << depth << std::endl;
    }
}


// Config parsing. Every field is checked for presence and type so that the
// error message can name the exact field.

static bool bad_missing(const std::string& f) {
    std::cerr << "error: missing required field '" << f << "'" << std::endl;
    return false;
}

static bool bad_type(const std::string& f, const char* expected) {
    std::cerr << "error: field '" << f << "' has the wrong type (expected " << expected << ")" << std::endl;
    return false;
}

static std::string join_path(const std::string& p, const char* k) {
    if (p.empty()) {
        return std::string(k);
    }
    return p + "." + k;
}

static bool get_int(const json& o, const std::string& path, const char* k, int& out, int lo, int hi) {
    std::string full = join_path(path, k);
    if (!o.is_object() || !o.contains(k)) {
        return bad_missing(full);
    }
    const json& v = o.at(k);
    if (!v.is_number_integer()) {
        return bad_type(full, "integer");
    }
    long long x = v.get<long long>();
    if (x < lo || x > hi) {
        std::cerr << "error: field '" << full << "' out of range (" << lo << ".." << hi << ")" << std::endl;
        return false;
    }
    out = (int)x;
    return true;
}

static bool get_str(const json& o, const std::string& path, const char* k, std::string& out) {
    std::string full = join_path(path, k);
    if (!o.is_object() || !o.contains(k)) {
        return bad_missing(full);
    }
    const json& v = o.at(k);
    if (!v.is_string()) {
        return bad_type(full, "string");
    }
    out = v.get<std::string>();
    return true;
}

static const json* get_obj(const json& o, const std::string& path, const char* k) {
    std::string full = join_path(path, k);
    if (!o.is_object() || !o.contains(k)) {
        bad_missing(full);
        return nullptr;
    }
    const json& v = o.at(k);
    if (!v.is_object()) {
        bad_type(full, "object");
        return nullptr;
    }
    return &v;
}

static bool load_config(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) {
        std::cerr << "error: cannot open config file '" << path << "'" << std::endl;
        return false;
    }
    json j;
    try {
        j = json::parse(f);
    }
    catch (const json::parse_error& e) {
        std::cerr << "error: malformed JSON in '" << path << "': " << e.what() << std::endl;
        return false;
    }
    if (!j.is_object()) {
        std::cerr << "error: top level of '" << path << "' must be a JSON object" << std::endl;
        return false;
    }

    // server section is not used by the LB but the config format requires it
    const json* srv = get_obj(j, "", "server");
    if (!srv)
        return false;
    std::string sip;
    int sport, sthreads, cthreads;
    if (!get_str(*srv, "server", "ip", sip))
        return false;
    if (!get_int(*srv, "server", "port", sport, 1, 65535))
        return false;
    if (!get_int(*srv, "server", "server_threads", sthreads, 1, 1024))
        return false;
    if (!get_int(*srv, "server", "client_threads", cthreads, 1, 1024))
        return false;

    const json* lb = get_obj(j, "", "load_balancer");
    if (!lb)
        return false;
    if (!get_str(*lb, "load_balancer", "ip", g_lb_ip))
        return false;
    if (!get_int(*lb, "load_balancer", "port", g_lb_port, 1, 65535))
        return false;
    if (!get_int(*lb, "load_balancer", "health_interval_ms", g_health_interval_ms, 1, 600000))
        return false;

    if (!lb->contains("backends"))
        return bad_missing("load_balancer.backends");
    const json& arr = lb->at("backends");
    if (!arr.is_array())
        return bad_type("load_balancer.backends", "array");
    if (arr.size() != (size_t)NUM_BACKENDS) {
        std::cerr << "error: field 'load_balancer.backends' must contain exactly "
                  << NUM_BACKENDS << " entries (found " << arr.size() << ")" << std::endl;
        return false;
    }
    for (int i = 0; i < NUM_BACKENDS; i++) {
        std::string p = "load_balancer.backends[" + std::to_string(i) + "]";
        if (!arr[i].is_object())
            return bad_type(p, "object");
        if (!get_str(arr[i], p, "ip", g_backends[i].ip))
            return false;
        if (!get_int(arr[i], p, "port", g_backends[i].port, 1, 65535))
            return false;
    }
    return true;
}


// Socket helpers

static bool send_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t s = send(fd, p, n, MSG_NOSIGNAL);
        if (s < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (s == 0)
            return false;
        p += s;
        n -= (size_t)s;
    }
    return true;
}

static bool send_str(int fd, const std::string& s) {
    return send_all(fd, s.data(), s.size());
}

// Reads one byte at a time up to '\n' so nothing after the header is consumed.
// Returns 1 on a full line, 0 on error/close/timeout, -1 if the line is too long.
static int recv_line(int fd, std::string& line) {
    line.clear();
    char c;
    while (true) {
        ssize_t r = recv(fd, &c, 1, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return 0;
        }
        if (r == 0)
            return 0;
        if (c == '\n')
            return 1;
        line.push_back(c);
        if (line.size() > MAX_HEADER_LEN)
            return -1;
    }
}

// Copies exactly n bytes from src to dst.
// Returns 0 on success, -1 if reading src failed, -2 if writing dst failed.
static int relay_n(int src, int dst, long long n) {
    char buf[8192];
    while (n > 0) {
        size_t want = (size_t)std::min<long long>((long long)sizeof(buf), n);
        ssize_t r = recv(src, buf, want, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            return -1;
        if (!send_all(dst, buf, (size_t)r))
            return -2;
        n -= r;
    }
    return 0;
}

static timeval ms_to_timeval(int ms) {
    timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return tv;
}

// Connects to a backend. On Linux SO_SNDTIMEO also bounds connect().
// After connecting, the io timeout is applied to send and recv.
static int connect_backend(const Backend& b, int connect_ms, int io_ms) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    timeval ct = ms_to_timeval(connect_ms);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &ct, sizeof(ct));

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)b.port);
    if (inet_pton(AF_INET, b.ip.c_str(), &a.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (connect(fd, (sockaddr*)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }

    timeval io = ms_to_timeval(io_ms);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &io, sizeof(io));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &io, sizeof(io));
    return fd;
}

// Accepts only plain digits, so "-5", "12abc" and "" are rejected.
static bool parse_nonneg(const std::string& s, long long& out) {
    if (s.empty() || s.size() > 15)
        return false;
    for (char c : s) {
        if (c < '0' || c > '9')
            return false;
    }
    out = std::stoll(s);
    return true;
}


// Health checking: one thread per backend so a slow probe never delays the others.

static void probe_backend(int idx) {
    Backend& b = g_backends[idx];

    auto t0 = std::chrono::steady_clock::now();

    // connect and reply must both finish inside one health interval
    int fd = connect_backend(b, g_health_interval_ms, g_health_interval_ms);

    bool ok = false;
    long long depth = 0;

    if (fd >= 0) {
        if (send_str(fd, "HEALTH\n")) {
            std::string reply;
            if (recv_line(fd, reply) == 1 && reply.substr(0, 3) == "OK ") {
                if (parse_nonneg(reply.substr(3), depth)) {
                    ok = true;
                }
            }
        }
        close(fd);
    }

    auto t1 = std::chrono::steady_clock::now();
    double rtt_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    // a probe that took longer than the interval counts as failed
    if (rtt_ms > g_health_interval_ms) {
        ok = false;
    }

    if (ok) {
        if (!b.healthy) {
            log_line("backend=" + std::to_string(idx) + " back in service");
        }
        b.healthy = true;
        b.queue_depth = depth;
        health_log_line(idx, "healthy", rtt_ms, depth);
    }
    else {
        if (b.healthy) {
            log_line("backend=" + std::to_string(idx) + " marked down");
        }
        b.healthy = false;
        health_log_line(idx, "down", rtt_ms, 0);
    }
}

static void health_check_thread(int idx) {
    auto next = std::chrono::steady_clock::now();
    while (!g_stop) {
        probe_backend(idx);

        // fixed cadence: next probe is one interval after the previous start,
        // sleeping in small steps so shutdown is not delayed
        next += std::chrono::milliseconds(g_health_interval_ms);
        while (!g_stop && std::chrono::steady_clock::now() < next) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
}


// Backend selection
//   rr    : plain rotation, reads no load state (baseline)
//   queue : lowest queue depth from the last probe (probe-cadence state)
//   conn  : fewest exchanges in flight right now (state kept at the LB)

static std::atomic<unsigned> g_next_backend{0};

static int pick_backend() {
    if (g_algo == "rr") {
        for (int tries = 0; tries < NUM_BACKENDS; tries++) {
            unsigned turn = g_next_backend++;
            int idx = (int)(turn % NUM_BACKENDS);
            if (g_backends[idx].healthy) {
                return idx;
            }
        }
        return -1;
    }
    else if (g_algo == "queue") {
        int best = -1;
        long long best_depth = 0;
        for (int i = 0; i < NUM_BACKENDS; i++) {
            if (!g_backends[i].healthy)
                continue;
            long long depth = g_backends[i].queue_depth.load();
            if (best == -1 || depth < best_depth) {
                best = i;
                best_depth = depth;
            }
        }
        return best;
    }
    else {
        int best = -1;
        long long best_count = 0;
        for (int i = 0; i < NUM_BACKENDS; i++) {
            if (!g_backends[i].healthy)
                continue;
            long long count = g_backends[i].in_flight.load();
            if (best == -1 || count < best_count) {
                best = i;
                best_count = count;
            }
        }
        return best;
    }
}

// Increments in_flight when created and decrements when the exchange ends,
// so every return path in serve_client keeps the count correct.
struct InFlightGuard {
    Backend& backend;
    InFlightGuard(Backend& b) : backend(b) {
        backend.in_flight++;
    }
    ~InFlightGuard() {
        backend.in_flight--;
    }
};


static bool parse_request(const std::string& header, std::string& op, std::string& name,
                          long long& length) {
    std::istringstream words(header);
    std::string length_text;
    std::string extra;
    length = 0;
    words >> op;
    if (op == "GET") {
        if (!(words >> name))
            return false;
        if (words >> extra)
            return false;
        return true;
    }
    else if (op == "PUT") {
        if (!(words >> name >> length_text))
            return false;
        if (words >> extra)
            return false;
        return parse_nonneg(length_text, length);
    }
    else {
        return false;
    }
}

// Runs one exchange between the client and the chosen backend.
// Until the first response line has been passed to the client, a backend
// failure is reported with ERR. After that the client socket is just closed,
// and the short body tells the client the transfer failed.
// Returns a short outcome string for the log.
static std::string forward_exchange(int client_fd, int backend_fd, const std::string& header,
                                    const std::string& op, long long put_length) {
    if (!send_str(backend_fd, header + "\n")) {
        send_str(client_fd, "ERR backend failed\n");
        return "err_before_reply";
    }

    std::string first_line;
    if (recv_line(backend_fd, first_line) != 1) {
        send_str(client_fd, "ERR backend failed\n");
        return "err_before_reply";
    }
    if (!send_str(client_fd, first_line + "\n")) {
        return "client_gone";
    }

    // backend refused the request (e.g. file not found), already passed on
    if (first_line.substr(0, 3) != "OK ") {
        return "backend_err";
    }

    if (op == "GET") {
        long long size = 0;
        if (!parse_nonneg(first_line.substr(3), size)) {
            return "bad_reply";
        }
        if (relay_n(backend_fd, client_fd, size) != 0) {
            return "closed_mid_body";
        }
        return "ok";
    }
    else {
        if (relay_n(client_fd, backend_fd, put_length) != 0) {
            return "closed_mid_body";
        }
        std::string last_line;
        if (recv_line(backend_fd, last_line) != 1) {
            return "closed_mid_body";
        }
        send_str(client_fd, last_line + "\n");
        return "ok";
    }
}

static void serve_client(int client_fd) {
    timeval header_timeout = ms_to_timeval(CLIENT_HEADER_TIMEOUT_MS);
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &header_timeout, sizeof(header_timeout));

    std::string header;
    if (recv_line(client_fd, header) != 1) {
        send_str(client_fd, "ERR bad request\n");
        return;
    }

    std::string op;
    std::string name;
    long long length = 0;
    if (!parse_request(header, op, name, length)) {
        send_str(client_fd, "ERR bad request\n");
        return;
    }

    // longer timeout once the header is in, the PUT body can take a while
    timeval body_timeout = ms_to_timeval(BACKEND_IO_TIMEOUT_MS);
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &body_timeout, sizeof(body_timeout));

    int index = pick_backend();
    if (index < 0) {
        send_str(client_fd, "ERR no healthy backend\n");
        log_line("no_backend op=" + op + " name=" + name);
        return;
    }

    Backend& backend = g_backends[index];
    InFlightGuard guard(backend);

    int backend_fd = connect_backend(backend, CONNECT_TIMEOUT_MS, BACKEND_IO_TIMEOUT_MS);
    if (backend_fd < 0) {
        send_str(client_fd, "ERR backend unreachable\n");
        log_line("unreachable backend=" + std::to_string(index) + " op=" + op + " name=" + name);
        return;
    }

    backend.forwarded++;
    log_line("forwarded backend=" + std::to_string(index) + " op=" + op + " name=" + name);

    std::string outcome = forward_exchange(client_fd, backend_fd, header, op, length);
    close(backend_fd);
    log_line("done backend=" + std::to_string(index) + " outcome=" + outcome);
}

static void handle_connection(int client_fd) {
    serve_client(client_fd);
    close(client_fd);
}


static void on_signal(int) {
    g_stop = 1;
}

int main(int argc, char* argv[]) {
    std::string config_path = "config.json";
    std::string log_path = "lb.log";
    std::string health_log_path = "health.csv";

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (i + 1 >= argc) {
            std::cerr << "error: " << a << " requires a value" << std::endl;
            return 1;
        }
        if (a == "--config") {
            config_path = argv[++i];
        }
        else if (a == "--algo") {
            g_algo = argv[++i];
        }
        else if (a == "--log") {
            log_path = argv[++i];
        }
        else if (a == "--health-log") {
            health_log_path = argv[++i];
        }
        else {
            std::cerr << "error: unknown flag '" << a << "'" << std::endl;
            return 1;
        }
    }
    if (g_algo != "rr" && g_algo != "queue" && g_algo != "conn") {
        std::cerr << "error: unknown --algo '" << g_algo << "' (supported: rr, queue, conn)" << std::endl;
        return 1;
    }
    if (!load_config(config_path)) {
        return 1;
    }

    // both logs start empty for every run
    g_log.open(log_path, std::ios::out | std::ios::trunc);
    if (!g_log.is_open()) {
        std::cerr << "error: cannot open log file '" << log_path << "'" << std::endl;
        return 1;
    }
    g_health_log.open(health_log_path, std::ios::out | std::ios::trunc);
    if (!g_health_log.is_open()) {
        std::cerr << "error: cannot open health log '" << health_log_path << "'" << std::endl;
        return 1;
    }
    g_health_log << "timestamp,backend,status,rtt_ms,queue_depth" << std::endl;

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        perror("socket");
        return 1;
    }
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)g_lb_port);
    if (inet_pton(AF_INET, g_lb_ip.c_str(), &addr.sin_addr) != 1) {
        std::cerr << "error: invalid load_balancer.ip '" << g_lb_ip << "'" << std::endl;
        return 1;
    }
    if (bind(lfd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(lfd, SOMAXCONN) < 0) {
        perror("listen");
        return 1;
    }

    std::cout << "LB listening on " << g_lb_ip << ":" << g_lb_port << " algo=" << g_algo << std::endl;
    for (int i = 0; i < NUM_BACKENDS; i++) {
        std::cout << "  backend " << i << " -> " << g_backends[i].ip << ":" << g_backends[i].port << std::endl;
    }

    std::vector<std::thread> health_threads;
    for (int i = 0; i < NUM_BACKENDS; i++) {
        health_threads.emplace_back(health_check_thread, i);
    }

    // select with a timeout so the loop notices g_stop within 500 ms
    while (!g_stop) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(lfd, &rf);
        timeval tv{0, 500000};
        int rv = select(lfd + 1, &rf, nullptr, nullptr, &tv);
        if (rv < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            break;
        }
        if (rv == 0)
            continue;

        int cfd = accept(lfd, nullptr, nullptr);
        if (cfd < 0) {
            if (errno == EINTR || errno == ECONNABORTED || errno == EAGAIN)
                continue;
            perror("accept");
            break;
        }

        // one detached thread per client connection
        g_active++;
        try {
            std::thread([cfd] {
                handle_connection(cfd);
                g_active--;
            }).detach();
        }
        catch (...) {
            close(cfd);
            g_active--;
        }
    }

    // stop accepting, then wait for exchanges already in progress
    close(lfd);
    std::cout << "\nShutting down, waiting for " << g_active.load() << " in-flight exchange(s)..." << std::endl;
    while (g_active.load() > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    for (auto& t : health_threads) {
        t.join();
    }

    long long total = 0;
    for (int i = 0; i < NUM_BACKENDS; i++) {
        total += g_backends[i].forwarded.load();
    }
    std::cout << "=== Load balancer summary ===" << std::endl;
    for (int i = 0; i < NUM_BACKENDS; i++) {
        long long n = g_backends[i].forwarded.load();
        double pct = 0.0;
        if (total > 0) {
            pct = 100.0 * n / total;
        }
        std::cout << "backend " << i << " " << g_backends[i].ip << ":" << g_backends[i].port
                  << "  forwarded=" << n << " (" << pct << "%)" << std::endl;
    }
    std::cout << "total forwarded=" << total << std::endl;
    return 0;
}
