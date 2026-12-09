#include <iostream>
#include <string>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <vector>
#include <signal.h>
#include <cstdlib>

using namespace std;

// from client-server lab part 3
queue<int> task_queue;  // Queue of client_fds
mutex queue_mutex;
condition_variable cv;
bool stop_pool = false;
const int NUM_THREADS = 10;

int delay_ms = 0;  // so i have time
int server_fd;
volatile sig_atomic_t stop_server = 0;  // true after ctrl+c

// ctrl+c stops accept()
void handle_sigint(int) {
    stop_server = true;
    shutdown(server_fd, SHUT_RDWR);
}

// worker takes clients off the queue
void worker_thread() {
    while (true) {
        int client_fd;
        {
            unique_lock<mutex> lock(queue_mutex);
            cv.wait(lock, [&] { return !task_queue.empty() || stop_pool; });
            if (stop_pool && task_queue.empty()) return;
            client_fd = task_queue.front();
            task_queue.pop();
            cout << "Queue size after pop: " << task_queue.size() << endl;
        }

        usleep(delay_ms * 1000);

        // Handle client
        char buffer[1024];
        ssize_t bytes_read;
        while ((bytes_read = read(client_fd, buffer, sizeof(buffer) - 1)) > 0) {  // keep reading till client is done
            buffer[bytes_read] = '\0';
            cout << "Received: " << buffer << endl;
            if (write(client_fd, buffer, bytes_read) < 0) perror("write");
        }
        close(client_fd);
    }
}

int main(int argc, char* argv[]) {
    int port = 8080;
    if (argc > 1) port = atoi(argv[1]);
    if (port < 1 || port > 65535) {  // make sure port is real
        cerr << "Invalid port. Use 1-65535." << endl;
        return 1;
    }
    if (argc > 2) delay_ms = atoi(argv[2]);
    signal(SIGINT, handle_sigint);

    // same setup as part 1
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return 1;
    }

    sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(server_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }

    if (listen(server_fd, 128) < 0) {  // 5 was too small
        perror("listen");
        return 1;
    }

    vector<thread> workers;
    for (int i = 0; i < NUM_THREADS; ++i) {
        workers.emplace_back(worker_thread);
    }

    cout << "Thread-pool echo server listening on port " << port << endl;

    while (true) {
        sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(server_fd, (sockaddr*)&client_addr, &client_len);
        if (client_fd < 0) {
            if (stop_server) break;  // stop on ctrl+c
            perror("accept");
            continue;
        }

        cout << "Client queued from " << inet_ntoa(client_addr.sin_addr) << endl;

        {
            lock_guard<mutex> lock(queue_mutex);
            task_queue.push(client_fd);
            cout << "Queue size after push: " << task_queue.size() << endl;
        }
        cv.notify_one();
    }

    // Cleanup
    cout << "Shutting down. Finishing queued clients..." << endl;
    {
        lock_guard<mutex> lock(queue_mutex);
        stop_pool = true;
    }
    cv.notify_all();
    for (auto& w : workers) w.join();
    close(server_fd);
    cout << "All workers stopped." << endl;
    return 0;
}
