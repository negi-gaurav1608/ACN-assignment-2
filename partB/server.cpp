#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <cstring>
#include <cstdio>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <dirent.h>
#include <csignal>
#include <chrono>

#include <queue>
#include <pthread.h>

#include <deque>
#include <algorithm>
#include <memory>

#include <atomic>
//for timestamps

#include <sys/select.h>
// to add timeout to select() call in main so accept checks the running var val 

#include <cerrno>
// for robust graceful shutdown

#include "nlohmann/json.hpp"

using json = nlohmann::json;

// Global configuration
struct Config {
    std::string ip;
    int port;
    int server_threads;
    int client_threads;
    std::string sched_policy;
    int quantum;
    std::string file_dir;
    int packetization;
    std::string metrics_out;
};

Config g_config;
volatile sig_atomic_t running = 1;

// Utility functions

// Get current time in nanoseconds (CLOCK_MONOTONIC)
int64_t get_time_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

// Helper: Send all bytes
bool send_all(int fd, const char* buf, int n) {
    int total = 0;
    while (total < n) {
        int sent = send(fd, buf + total, n - total, 0);
        if (sent < 0) {
            perror("send");
            return false;
        }
        if (sent == 0) {
            return false;
        }
        total += sent;
    }
    return true;
}

// Helper: Receive exactly n bytes
bool recv_n(int fd, char* buf, int n) {
    int total = 0;
    while (total < n) {
        int received = recv(fd, buf + total, n - total, 0);
        if (received < 0) {
            perror("recv");
            return false;
        }
        if (received == 0) {
            return false;  
            // Connection closed
        }
        total += received;
    }
    return true;
}

// Helper: Receive until newline (for header)
bool recv_until_newline(int fd, std::string& line) {
    line.clear();
    char c;
    while (true) {
        int n = recv(fd, &c, 1, 0);
        if (n <= 0) {
            return false;
        }
        if (c == '\n') {
            return true;
        }
        line += c;
    }
}

// Configuration parsing

bool parse_config(const std::string& config_file) {
    try {
        std::ifstream file(config_file);
        if (!file.is_open()) {
            std::cerr << "error: cannot open config file '" << config_file << "'" << std::endl;
            return false;
        }
        
        json config;
        file >> config;
        
        // Validate server section
        if (!config.contains("server")) {
            std::cerr << "error: missing required field 'server'" << std::endl;
            return false;
        }
        
        json& server = config["server"];
        
        if (!server.contains("ip")) {
            std::cerr << "error: missing required field 'server.ip'" << std::endl;
            return false;
        }
        if (!server.contains("port")) {
            std::cerr << "error: missing required field 'server.port'" << std::endl;
            return false;
        }
        if (!server.contains("server_threads")) {
            std::cerr << "error: missing required field 'server.server_threads'" << std::endl;
            return false;
        }
        if (!server.contains("client_threads")) {
            std::cerr << "error: missing required field 'server.client_threads'" << std::endl;
            return false;
        }
        
        g_config.ip = server["ip"].get<std::string>();
        g_config.port = server["port"].get<int>();
        g_config.server_threads = server["server_threads"].get<int>();
        g_config.client_threads = server["client_threads"].get<int>();
        
        return true;
    } catch (const std::exception& e) {
        std::cerr << "error: invalid JSON in config file: " << e.what() << std::endl;
        return false;
    }
}

// Request parsing

struct Request {
    long long request_id = 0;
    int client_fd;
    std::string op;           // "GET", "PUT", "HEALTH"
    std::string filename;
    long long bytes = 0;           // GET: file size (fetched before enqueue). PUT: declared count.
    int64_t arrival_time = 0, start_time = 0;
    long long offset = 0;          
    // bytes transferred so far

    long long deficit = 0;         
    int rounds = 0;

    long long forfeited_bytes = 0;
    size_t line_idx = 0;  
    
    std::shared_ptr<std::vector<std::string>> get_lines; 
    Request() : client_fd(-1) {}
};


class SchedQueue {
    std::deque<Request> q;
    pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
public:
    void push(Request r) {
        pthread_mutex_lock(&lock);
        q.push_back(r);                 // new and requeued requests both go to the tail
        pthread_cond_signal(&cv);
        pthread_mutex_unlock(&lock);
    }
    bool pop(Request& r) {
        pthread_mutex_lock(&lock);
        while (q.empty() && running) pthread_cond_wait(&cv, &lock);
        if (q.empty()) { pthread_mutex_unlock(&lock); return false; }
        if (g_config.sched_policy == "sjf") {
            auto it = std::min_element(q.begin(), q.end(),
                [](const Request&a, const Request&b){ return a.bytes < b.bytes; }); // smallest declared size first
            r = *it; q.erase(it);
        } else {
            r = q.front(); q.pop_front();
        }
        pthread_mutex_unlock(&lock);
        return true;
    }
    int size() {
        pthread_mutex_lock(&lock);
        int s = q.size();
        pthread_mutex_unlock(&lock);
        return s;
    }
    void wake_all() { pthread_cond_broadcast(&cv); }
};
SchedQueue g_queue;


std::atomic<long long> g_request_id_counter{0};

struct CompletedRequest {
    long long request_id;
    std::string op, filename;
    long long bytes;
    int rounds;
    long long forfeited_bytes;
    int64_t arrival_ns, start_ns, finish_ns;
};

class MetricsLog {
    std::vector<CompletedRequest> records;
    pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
public:
    void add(const CompletedRequest& r) {
        pthread_mutex_lock(&lock);
        records.push_back(r);
        pthread_mutex_unlock(&lock);
    }

    void write_csv(const std::string& path) {
        std::ofstream f(path);
        f << "request_id,op,filename,bytes,rounds,forfeited_bytes,arrival_ns,start_ns,finish_ns\n";
        for (auto& r : records) {
            f << r.request_id << "," << r.op << "," << r.filename << "," << r.bytes << ","
              << r.rounds << "," << r.forfeited_bytes << "," << r.arrival_ns << ","
              << r.start_ns << "," << r.finish_ns << "\n";
        }
        std::cout << "Wrote " << records.size() << " records to " << path << std::endl;
    }

    void print_summary() {
        pthread_mutex_lock(&lock);
        long long total_bytes = 0; 
        int gets = 0, puts = 0;
        for (auto& r : records) {
            total_bytes += r.bytes;
            if (r.op == "GET") 
                gets++; 
            else if (r.op == "PUT") 
                puts++;
        }
        int n = records.size();
        pthread_mutex_unlock(&lock);
        std::cout << "=== Summary ===\n"<< "Completed: " << n << " (GET: " << gets << ", PUT: " << puts << ")\n"<< "Total bytes: " << total_bytes << std::endl;
    }
};
MetricsLog g_metrics;



// Parse the header line: "GET filename", "PUT filename bytes", "HEALTH"
Request parse_header(const std::string& header_line) {
    Request req;
    req.arrival_time = get_time_ns();
    
    std::istringstream iss(header_line);
    iss >> req.op;
    
    if (req.op == "GET") {
        iss >> req.filename;
        req.bytes = -1;  // Will get actual size from file
        return req;
    }
    else if (req.op == "PUT") {
        iss >> req.filename;
        iss >> req.bytes;
        if (!iss || req.bytes < 0) {
            req.op = "INVALID";
        }
        return req;
    }
    else if (req.op == "HEALTH") {
        req.bytes = -1;
        return req;
    }
    else {
        req.op = "INVALID";
        return req;
    }
}

// Validate filename: no "/" and not "." or ".."
bool validate_filename(const std::string& filename) {
    if (filename.empty()) return false;
    if (filename == "." || filename == "..") return false;
    if (filename.find('/') != std::string::npos) return false;
    return true;
}



std::shared_ptr<std::vector<std::string>> split_lines(const std::string& filepath) {
    auto lines = std::make_shared<std::vector<std::string>>();
    std::ifstream f(filepath, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t pos = 0;
    while (pos < content.size()) {
        size_t nl = content.find('\n', pos);
        if (nl == std::string::npos) { lines->push_back(content.substr(pos)); pos = content.size(); }
        else { lines->push_back(content.substr(pos, nl - pos + 1)); pos = nl + 1; }
    }
    return lines;
}

// Returns true if request finished this call
bool handle_get_round(Request& req, long long Q, bool unlimited) {
    if (req.rounds == 0) {
        req.get_lines = split_lines(g_config.file_dir + "/" + req.filename);
        std::string header = "OK " + std::to_string(req.bytes) + "\n";
        send_all(req.client_fd, header.c_str(), header.size());
    }

    long long allowance = unlimited ? -1 : (req.deficit + Q);
    long long used = 0;

    while (req.line_idx < req.get_lines->size()) {
        const std::string& line = (*req.get_lines)[req.line_idx];
        long long len = line.size();

        if (!unlimited && used + len > allowance) {
            if (used == 0 && g_config.sched_policy == "rr") {   // line longer than Q is sent whole (rr only)
                send_all(req.client_fd, line.c_str(), len);
                req.line_idx++; req.offset += len; used += len;
            }
            break; // drr waits for the deficit to grow, rr forfeits the rest
        }
        send_all(req.client_fd, line.c_str(), len);
        req.line_idx++; req.offset += len; used += len;
        if (!unlimited && used >= allowance) break;
    }

    req.rounds++;
    if (!unlimited) {
        if (g_config.sched_policy == "rr") {
            req.forfeited_bytes += std::max(0LL, allowance - used);  // unused allowance is lost
            req.deficit = 0;
        } else if (g_config.sched_policy == "drr") {
            req.deficit = allowance - used;                          // unused allowance carried over
        }
    }

    bool finished = (req.line_idx >= req.get_lines->size());
    if (finished) req.deficit = 0;  // deficit dropped when the request leaves
    return finished;
}

bool handle_put_round(Request& req, long long Q, bool unlimited) {
    // body is written to a temporary file and renamed over the real one at the end,
    // so a GET running at the same time never reads a half written file
    std::string final_path = g_config.file_dir + "/" + req.filename;
    std::string tmp_path = g_config.file_dir + "/.tmp_" + std::to_string(req.request_id) + "_" + req.filename;

    if (req.rounds == 0) {
        std::string resp = "OK 0\n";
        send_all(req.client_fd, resp.c_str(), resp.size());
        std::ofstream init(tmp_path, std::ios::binary | std::ios::trunc);
    }

    long long remaining = req.bytes - req.offset;
    long long allowance = unlimited ? remaining : (req.deficit + Q);  // PUT rounds take exactly Q bytes
    long long to_read = unlimited ? remaining : std::min(allowance, remaining);

    std::fstream file(tmp_path, std::ios::binary | std::ios::in | std::ios::out);
    file.seekp(req.offset);

    char buf[4096]; long long got = 0;
    while (got < to_read) {
        long long chunk = std::min((long long)sizeof(buf), to_read - got);
        if (!recv_n(req.client_fd, buf, chunk)) {
            // client went away, drop the partial upload
            file.close();
            std::remove(tmp_path.c_str());
            return true;
        }
        file.write(buf, chunk);
        got += chunk;
    }
    req.offset += got;
    req.rounds++;
    if (!unlimited && g_config.sched_policy == "drr") req.deficit = allowance - got; // no forfeiture on PUT

    bool finished = (req.offset >= req.bytes);
    if (finished) {
        file.close();
        std::rename(tmp_path.c_str(), final_path.c_str());
        std::string r = "OK 0\n";
        send_all(req.client_fd, r.c_str(), r.size());
    }
    return finished;
}

void handle_health(int client_fd, int queue_depth) {

    std::string response = "OK " + std::to_string(queue_depth) + "\n";
    send_all(client_fd, response.c_str(), response.length());
    
    std::cout << "[HEALTH] queue_depth=" << queue_depth << std::endl;
}


// ACCEPTOR SIDE: parse header only, enqueue, or answer HEALTH directly
void acceptor_handle(int client_fd) {
    struct timeval tv{5,0};
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::string header_line;
    if (!recv_until_newline(client_fd, header_line)) {
        close(client_fd);
        return;
    }

    Request req = parse_header(header_line);
    req.client_fd = client_fd;
    req.arrival_time = get_time_ns();

    if (req.op == "HEALTH") {
        handle_health(client_fd, g_queue.size());  // answered immediately, no queue
        close(client_fd);
        return;
    }
    if (req.op == "INVALID" ||
        ((req.op=="GET"||req.op=="PUT") && !validate_filename(req.filename))) {
        std::string e = "ERR invalid request\n";
        send_all(client_fd, e.c_str(), e.length());
        close(client_fd);
        return;
    }

    if( req.op == "GET"){
        std::ifstream f(g_config.file_dir + "/" + req.filename, std::ios::binary | std::ios::ate);
        if( !f.is_open()){
            std::string e = "ERR file not found\n";
            send_all(client_fd, e.c_str(), e.size());
            close(client_fd);
            return;
        }
        req.bytes = f.tellg();
        // byte count checking needed for sjf 
    }

    req.request_id = g_request_id_counter++;

    g_queue.push(req);  // admitted to scheduler queue
}

// WORKER SIDE: dequeue, serve, close
void* worker_thread(void* arg) {
    (void)arg;
    Request req;
    while (g_queue.pop(req)) {
        if (req.rounds == 0) 
            req.start_time = get_time_ns();
    
        bool unlimited = (g_config.sched_policy == "fcfs" || g_config.sched_policy == "sjf");
        bool finished = (req.op == "GET") ? handle_get_round(req, g_config.quantum, unlimited) : handle_put_round(req, g_config.quantum, unlimited);

        if (finished) {
            int64_t finish_ns = get_time_ns();
            // finish time for csv

            close(req.client_fd);

            CompletedRequest rec;
            rec.request_id = req.request_id;
            rec.op = req.op;
            rec.filename = req.filename;
            rec.bytes = req.bytes;
            rec.rounds = req.rounds;
            rec.forfeited_bytes = req.forfeited_bytes;
            rec.arrival_ns = req.arrival_time;
            rec.start_ns = req.start_time;
            rec.finish_ns = finish_ns;

            g_metrics.add(rec);
            // metrics saved to be print to csv later
        } else {
            g_queue.push(req); 
            //requeue at tail with preserved state 
        }

        // if (req.op == "GET") handle_get(req.client_fd, req.filename);
        // else if (req.op == "PUT") handle_put(req.client_fd, req.filename, req.bytes);
        // close(req.client_fd);
    }
    return nullptr;
}


// Server main loop
void setup_signal_handlers() {
    signal(SIGINT, [](int) { running = 0; });
    signal(SIGTERM, [](int) { running = 0; });
    signal(SIGPIPE, SIG_IGN);

}

int main(int argc, char* argv[]) {
    // Parse command-line arguments
    std::string config_file = "config.json";
    g_config.sched_policy = "fcfs";
    g_config.quantum = 0;
    g_config.file_dir = "./data";
    g_config.packetization = 1;
    g_config.metrics_out = "metrics.csv";
    
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_file = argv[++i];
        } else if (arg == "--sched" && i + 1 < argc) {
            g_config.sched_policy = argv[++i];
        } else if (arg == "--quantum" && i + 1 < argc) {
            g_config.quantum = std::stoi(argv[++i]);
        } else if (arg == "--file" && i + 1 < argc) {
            g_config.file_dir = argv[++i];
        } else if (arg == "--p" && i + 1 < argc) {
            g_config.packetization = std::stoi(argv[++i]);
        } else if (arg == "--metrics-out" && i + 1 < argc) {
            g_config.metrics_out = argv[++i];
        }
    }
    
    // Validate required arguments
    if (g_config.sched_policy.empty()) {
        std::cerr << "error: missing required flag '--sched'" << std::endl;
        return 1;
    }
    if (g_config.file_dir.empty()) {
        std::cerr << "error: missing required flag '--file'" << std::endl;
        return 1;
    }
    
    // Check if quantum is required in case of rr or drr
    if ((g_config.sched_policy == "rr" || g_config.sched_policy == "drr") && g_config.quantum == 0) {
        std::cerr << "error: --quantum is required for sched policy '" << g_config.sched_policy << "'" << std::endl;
        return 1;
    }
    if ((g_config.sched_policy == "fcfs" || g_config.sched_policy == "sjf") && g_config.quantum != 0) {
        std::cerr << "error: --quantum should not be used with sched policy '" << g_config.sched_policy << "'" << std::endl;
        return 1;
    }
    
    // Create file directory if it doesn't exist
    mkdir(g_config.file_dir.c_str(), 0755);
    
    // Parse config file
    if (!parse_config(config_file)) {
        return 1;
    }
    
    std::cout << "Server config:" << std::endl;
    std::cout << "  IP: " << g_config.ip << std::endl;
    std::cout << "  Port: " << g_config.port << std::endl;
    std::cout << "  Scheduling: " << g_config.sched_policy << std::endl;
    if (g_config.quantum > 0) {
        std::cout << "  Quantum: " << g_config.quantum << " bytes" << std::endl;
    }
    std::cout << "  File dir: " << g_config.file_dir << std::endl;
    std::cout << std::endl;
    
    setup_signal_handlers();
    
    // Create listening socket
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) {
        perror("socket");
        return 1;
    }
    
    // Allow reuse of address
    int reuse = 1;
    if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        perror("setsockopt SO_REUSEADDR");
        return 1;
    }
    
    // Bind to address
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(g_config.port);
    if (inet_pton(AF_INET, g_config.ip.c_str(), &addr.sin_addr) <= 0) {
        std::cerr << "Invalid IP address: " << g_config.ip << std::endl;
        return 1;
    }
    
    if (bind(listener, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    
    // Listen for incoming connections
    if (listen(listener, SOMAXCONN) < 0) {
        perror("listen");
        return 1;
    }
    
    std::cout << "Listening on " << g_config.ip << ":" << g_config.port << std::endl;
    std::cout << "Press Ctrl+C to stop" << std::endl;
    std::cout << std::endl;

    // worker threads
    std::vector<pthread_t> workers(g_config.server_threads);
    for (auto& t : workers) pthread_create(&t, NULL, worker_thread, NULL);
    


    // Main loop accept connections and handle requests
    while (running) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(listener, &readfds);

        struct timeval tv{0, 500000}; // 500ms poll interval
        int rv = select(listener + 1, &readfds, NULL, NULL, &tv);

        if (rv < 0) {
            if( errno == EINTR)
                continue;
            perror("select");
            break;
        }
        if (rv == 0) continue; // timeout, loop back and re-check `running`

        struct sockaddr_in client_addr = {};
        socklen_t addr_len = sizeof(client_addr);
        
        // Accept incoming connection
        int client_fd = accept(listener, (struct sockaddr*)&client_addr, &addr_len);
        
        if (client_fd < 0) {
            if (running) {
                perror("accept");
            }
            break;
        }
        
        // acceptor_handle(client_fd);
        pthread_t acceptor_tid;
        int* fd_ptr = new int(client_fd);
        pthread_create(&acceptor_tid, NULL, [](void* arg) -> void* {
            int fd = *(int*)arg;
            delete (int*)arg;
            acceptor_handle(fd);
            return nullptr;
        }, fd_ptr);
        pthread_detach(acceptor_tid);

    }
    
    close(listener);
    g_queue.wake_all();
    // unblock workers waiting on empty queue

    for( auto &t: workers )
        pthread_join(t,NULL);

    g_metrics.print_summary();

    g_metrics.write_csv(g_config.metrics_out);
    // printing metrics for arrival, start, finish times among other request data 

    std::cout << "Server stopped" << std::endl;
    return 0;
}
