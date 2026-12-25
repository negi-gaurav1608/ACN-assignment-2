#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <dirent.h>
#include <csignal>

#include <cstdlib>
#include <ctime>

#include <atomic>
#include <pthread.h>
// for concurrrency

#include "nlohmann/json.hpp"

using json = nlohmann::json;

// Configuration

struct Config {
    std::string ip;
    int port;
    int client_threads = 1;
};

Config g_config;

// Utility functions

bool send_all(int fd, const char* buf, int n) {
    int total = 0;
    while (total < n) {
        int sent = send(fd, buf + total, n - total, 0);
        if (sent < 0) {
            perror("send");
            return false;
        }
        if (sent == 0) return false;
        total += sent;
    }
    return true;
}

bool recv_n(int fd, char* buf, int n) {
    int total = 0;
    while (total < n) {
        int received = recv(fd, buf + total, n - total, 0);
        if (received < 0) {
            perror("recv");
            return false;
        }
        if (received == 0) return false;
        total += received;
    }
    return true;
}

bool recv_until_newline(int fd, std::string& line) {
    line.clear();
    char c;
    while (true) {
        int n = recv(fd, &c, 1, 0);
        if (n <= 0) return false;
        if (c == '\n') return true;
        line += c;
    }
}

bool parse_config(const std::string& config_file) {
    try {
        std::ifstream file(config_file);
        if (!file.is_open()) {
            std::cerr << "error: cannot open config file '" << config_file << "'" << std::endl;
            return false;
        }
        
        json config;
        file >> config;
        
        if (!config.contains("server")) {
            std::cerr << "error: missing required field 'server'" << std::endl;
            return false;
        }
        
        json& server = config["server"];
        
        if (!server.contains("ip") || !server.contains("port")) {
            std::cerr << "error: missing server.ip or server.port" << std::endl;
            return false;
        }
        if (server.contains("client_threads"))
            g_config.client_threads = server["client_threads"].get<int>();

        g_config.ip = server["ip"].get<std::string>();
        g_config.port = server["port"].get<int>();
        
        return true;
    } catch (const std::exception& e) {
        std::cerr << "error: invalid JSON: " << e.what() << std::endl;
        return false;
    }
}

// Connect to server

int connect_to_server() {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        perror("socket");
        return -1;
    }
    
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(g_config.port);
    if (inet_pton(AF_INET, g_config.ip.c_str(), &addr.sin_addr) <= 0) {
        std::cerr << "Invalid IP address" << std::endl;
        close(sock);
        return -1;
    }
    
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("connect");
        close(sock);
        return -1;
    }
    
    return sock;
}

// Client operations

void cmd_put(const std::string& local_path) {
    std::cout << "PUT " << local_path << std::endl;
    
    // Open local file
    std::ifstream file(local_path, std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "Error: cannot open file '" << local_path << "'" << std::endl;
        return;
    }
    
    // Get file size
    file.seekg(0, std::ios::end);
    int file_size = file.tellg();
    file.seekg(0, std::ios::beg);
    
    // Extract base name (everything after last /)
    std::string filename = local_path;
    size_t pos = filename.rfind('/');
    if (pos != std::string::npos) {
        filename = filename.substr(pos + 1);
    }
    
    // Connect to server
    int sock = connect_to_server();
    if (sock < 0) return;
    
    // Send header: PUT filename filesize\n
    std::string header = "PUT " + filename + " " + std::to_string(file_size) + "\n";
    if (!send_all(sock, header.c_str(), header.length())) {
        close(sock);
        return;
    }
    
    // Receive OK 0
    std::string response;
    if (!recv_until_newline(sock, response)) {
        std::cerr << "Error: failed to receive response" << std::endl;
        close(sock);
        return;
    }
    
    if (response.substr(0, 2) != "OK") {
        std::cerr << "Error: " << response << std::endl;
        close(sock);
        return;
    }
    
    // Send file contents
    const int CHUNK_SIZE = 4096;
    char buffer[CHUNK_SIZE];
    while (file.good()) {
        file.read(buffer, CHUNK_SIZE);
        int bytes_read = file.gcount();
        if (bytes_read > 0) {
            if (!send_all(sock, buffer, bytes_read)) {
                std::cerr << "Error: failed to send file" << std::endl;
                close(sock);
                return;
            }
        }
    }
    
    file.close();
    
    // Receive final OK
    if (!recv_until_newline(sock, response)) {
        std::cerr << "Error: failed to receive final response" << std::endl;
        close(sock);
        return;
    }
    
    if (response.substr(0, 2) != "OK") {
        std::cerr << "Error: " << response << std::endl;
        close(sock);
        return;
    }
    
    std::cout << "Upload successful: " << file_size << " bytes" << std::endl;
    close(sock);
}

void cmd_get(const std::string& filename) {
    std::cout << "GET " << filename << std::endl;
    
    // Connect to server
    int sock = connect_to_server();
    if (sock < 0) return;
    
    // Send header: GET filename\n
    std::string header = "GET " + filename + "\n";
    if (!send_all(sock, header.c_str(), header.length())) {
        close(sock);
        return;
    }
    
    // Receive response header: OK size
    std::string response;
    if (!recv_until_newline(sock, response)) {
        std::cerr << "Error: failed to receive response" << std::endl;
        close(sock);
        return;
    }
    
    std::cout << "Response: " << response << std::endl;
    
    if (response.substr(0, 3) == "ERR") {
        std::cerr << "Error: " << response << std::endl;
        close(sock);
        return;
    }
    
    if (response.substr(0, 2) != "OK") {
        std::cerr << "Error: unexpected response" << std::endl;
        close(sock);
        return;
    }
    
    // Parse file size
    int file_size = std::stoi(response.substr(3));
    std::cout << "File size: " << file_size << " bytes" << std::endl;
    
    // Receive file contents
    std::ofstream outfile(filename, std::ios::binary);
    if (!outfile.is_open()) {
        std::cerr << "Error: cannot write to file" << std::endl;
        close(sock);
        return;
    }
    
    int total_received = 0;
    const int CHUNK_SIZE = 4096;
    char buffer[CHUNK_SIZE];
    
    while (total_received < file_size) {
        int to_read = std::min(CHUNK_SIZE, file_size - total_received);
        if (!recv_n(sock, buffer, to_read)) {
            std::cerr << "Error: failed to receive file" << std::endl;
            close(sock);
            return;
        }
        outfile.write(buffer, to_read);
        total_received += to_read;
    }
    
    outfile.close();
    std::cout << "Download successful: " << total_received << " bytes" << std::endl;
    close(sock);
}

void cmd_health() {
    std::cout << "HEALTH check" << std::endl;
    
    // Connect to server
    int sock = connect_to_server();
    if (sock < 0) return;
    
    // Send header: HEALTH\n
    std::string header = "HEALTH\n";
    if (!send_all(sock, header.c_str(), header.length())) {
        close(sock);
        return;
    }
    
    // Receive response: OK queue_depth
    std::string response;
    if (!recv_until_newline(sock, response)) {
        std::cerr << "Error: failed to receive response" << std::endl;
        close(sock);
        return;
    }
    
    std::cout << "Response: " << response << std::endl;
    close(sock);
}

// void cmd_load(const std::string& workload_dir, int num_requests) {
//     std::vector<std::string> files;
//     DIR* dir = opendir(workload_dir.c_str());
//     if (!dir) { std::cerr << "Error: cannot open " << workload_dir << std::endl; return; }
//     struct dirent* entry;
//     while ((entry = readdir(dir)) != NULL) {
//         if (entry->d_type == DT_REG) files.push_back(entry->d_name);
//     }
//     closedir(dir);
//     if (files.empty()) { std::cerr << "Error: no files" << std::endl; return; }

//     // Seed: PUT every file once (not counted)
//     for (auto& f : files) cmd_put(workload_dir + "/" + f);

//     // Issue N requests, 50/50 GET/PUT, random file
//     srand(time(0));
//     for (int i = 0; i < num_requests; i++) {
//         std::string f = files[rand() % files.size()];
//         if (rand() % 2 == 0) cmd_get(f);
//         else cmd_put(workload_dir + "/" + f);
//     }
//     std::cout << "load: " << num_requests << " requests completed" << std::endl;
// }

std::atomic<int> g_load_counter{0};
int g_load_total = 0;
std::vector<std::string>* g_load_files = nullptr;
std::string g_load_dir;

void* load_worker(void* arg) {
    unsigned seed = (unsigned)(size_t)pthread_self();
    while (true) {
        int i = g_load_counter.fetch_add(1);
        if (i >= g_load_total) break;
        std::string f = (*g_load_files)[rand_r(&seed) % g_load_files->size()];
        if (rand_r(&seed) % 2 == 0) cmd_get(f);
        else cmd_put(g_load_dir + "/" + f);
    }
    return nullptr;
}

void cmd_load(const std::string& workload_dir, int num_requests) {
    std::vector<std::string> files;
    DIR* dir = opendir(workload_dir.c_str());
    if (!dir) { std::cerr << "Error: cannot open " << workload_dir << std::endl; return; }
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL)
        if (entry->d_type == DT_REG) files.push_back(entry->d_name);
    closedir(dir);
    if (files.empty()) { std::cerr << "Error: no files" << std::endl; return; }

    for (auto& f : files) cmd_put(workload_dir + "/" + f);  // seed (uncounted)

    g_load_files = &files;
    g_load_dir = workload_dir;
    g_load_total = num_requests;
    g_load_counter = 0;

    int n = g_config.client_threads > 0 ? g_config.client_threads : 1;
    std::vector<pthread_t> threads(n);
    for (auto& t : threads) pthread_create(&t, NULL, load_worker, NULL);
    for (auto& t : threads) pthread_join(t, NULL);

    std::cout << "load: " << num_requests << " requests completed (" << n << " threads)" << std::endl;
}

// Main
void print_usage() {
    std::cout << "Usage:" << std::endl;
    std::cout << "  client put <local-path>         - Upload file" << std::endl;
    std::cout << "  client get <filename>           - Download file" << std::endl;
    std::cout << "  client health                   - Check server health" << std::endl;
    std::cout << std::endl;
    std::cout << "Options:" << std::endl;
    std::cout << "  --config <path>  Config file (default: config.json)" << std::endl;
}

int main(int argc, char* argv[]) {
    signal(SIGPIPE, SIG_IGN);

    std::string config_file = "config.json";

    int requests = 0;
    
    if (argc < 2) {
        print_usage();
        return 1;
    }
    
    // Parse --config flag
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "--config" && i+1 < argc)
            config_file = argv[++i];
        else if (std::string(argv[i]) == "--requests" && i+1 < argc)
            requests = std::stoi(argv[++i]);
    }
    
    // Parse config
    if (!parse_config(config_file)) {
        return 1;
    }
    
    std::cout << "Connected to " << g_config.ip << ":" << g_config.port << std::endl;
    std::cout << std::endl;
    
    // Parse command
    std::string cmd = argv[1];
    
    if (cmd == "put" && argc >= 3) {
        cmd_put(argv[2]);
    }
    else if (cmd == "get" && argc >= 3) {
        cmd_get(argv[2]);
    }
    else if (cmd == "health") {
        cmd_health();
    }
    else if (cmd == "load" && argc >= 3) {
        if (requests == 0){
            std::cerr << "error: --requests required for load" << std::endl; 
            return 1; 
        }
        cmd_load(argv[2], requests);
    }
    else {
        print_usage();
        return 1;
    }
    
    return 0;
}
