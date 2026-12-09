#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <random>
#include <arpa/inet.h>
#include <openssl/err.h>
#include "rpc.h"
#include "security.h"
#include "logger.h"
using namespace std;
using namespace std::chrono;

string host;
int port;
SSL_CTX* settings;  // client tls settings, made once

vector<long> times;  // reply times in microseconds
mutex times_mutex;
atomic<int> errors{0};
atomic<int> ready{0};       // clients logged in
atomic<bool> go{false};     // start sending
atomic<bool> done{false};   // chat clients finished

// one fake user
struct Client {
    int fd = -1;
    SSL* ssl = nullptr;
    string buffer;  // bytes read but not used yet
    string token;
    uint32_t request_id = 0;
    uint32_t seq = 0;
};

// microseconds since start
long since(steady_clock::time_point start) {
    return duration_cast<microseconds>(steady_clock::now() - start).count();
}

// tls connection, 5 s reply timeout
bool connect_tls(Client& c) {
    c.fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
    if (connect(c.fd, (sockaddr*)&addr, sizeof(addr)) < 0) return false;
    timeval wait = {5, 0};
    setsockopt(c.fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    c.ssl = SSL_new(settings);
    SSL_set_fd(c.ssl, c.fd);
    return SSL_connect(c.ssl) == 1;
}

// closes the connection
void disconnect(Client& c) {
    SSL_free(c.ssl);
    close(c.fd);
}

// next frame, false on timeout
bool next_frame(Client& c, Header& h, string& payload) {
    char bytes[16384];
    string frame;
    while (true) {
        if (take_frame(c.buffer, frame) == 1) {
            read_header(frame.data(), h);
            payload = frame.substr(HEADER_SIZE);
            return true;
        }
        ERR_clear_error();
        int n = SSL_read(c.ssl, bytes, sizeof(bytes));
        if (n <= 0) return false;
        c.buffer.append(bytes, n);
    }
}

// sends a request, signed after login
void send_request(Client& c, int proc, string args) {
    Header h;
    h.msg_type = REQUEST;
    h.request_id = ++c.request_id;
    h.proc_id = proc;
    h.seq_num = ++c.seq;
    string frame = c.token == "" ? encode_frame(h, args) : sign_frame(h, args, c.token);
    SSL_write(c.ssl, frame.data(), frame.size());
}

// one rpc: us, -1 none, -2 error
long call(Client& c, int proc, string args, string& reply) {
    auto start = steady_clock::now();
    send_request(c, proc, args);
    Header h;
    string payload;
    while (next_frame(c, h, payload)) {
        if (h.msg_type == PUSH || h.request_id != c.request_id) continue;  // skip chat lines
        reply = payload;
        if (h.msg_type != RESPONSE) return -2;
        return since(start);
    }
    return -1;
}

// logs in, keeps the token
bool login(Client& c, string name) {
    Writer w;
    w.putString(name);
    w.putString("bench1234");
    string reply;
    if (call(c, LOGIN, w.buf, reply) < 0) return false;
    Reader r(reply);
    r.getU32();
    c.token = r.getString();
    return true;
}

// waits until everyone is logged in
void wait_for_go() {
    ready++;
    while (!go) this_thread::sleep_for(milliseconds(1));
}

// ms at a percentile
double percentile(vector<long>& sorted, double percent) {
    if (sorted.empty()) return 0;
    size_t i = (size_t)(percent / 100.0 * (sorted.size() - 1));
    return sorted[i] / 1000.0;
}

// sends chat messages and times replies
void chat_client(int id, int messages, int pause_ms) {
    Client c;
    if (!connect_tls(c) || !login(c, "bench" + to_string(id))) {
        errors++;
        ready++;
        return;
    }
    wait_for_go();
    vector<long> mine;
    for (int i = 0; i < messages; i++) {
        Writer w;
        w.putU32(1);
        w.putString("bench message " + to_string(i));
        string reply;
        long us = call(c, SEND_MESSAGE, w.buf, reply);
        if (us < 0) errors++;
        else mine.push_back(us);
        if (pause_ms > 0) this_thread::sleep_for(milliseconds(pause_ms));
    }
    {
        lock_guard<mutex> lock(times_mutex);
        times.insert(times.end(), mine.begin(), mine.end());
    }
    disconnect(c);
}

// asks the bot nonstop
void flood_client(int id) {
    Client c;
    if (!connect_tls(c) || !login(c, "flood" + to_string(id))) {
        ready++;
        return;
    }
    wait_for_go();
    for (int i = 0; !done; i++) {
        Writer w;
        w.putU32(1);
        w.putString("ask");
        w.putString("flood question " + to_string(id) + " " + to_string(i));
        string reply;
        call(c, ASK_BOT, w.buf, reply);
    }
    disconnect(c);
}

// throughput and reply times
void run_load(int clients, int messages, int floods, int pause_ms) {
    vector<thread> chatters, flooders;
    for (int i = 0; i < floods; i++) flooders.push_back(thread(flood_client, i));
    for (int i = 0; i < clients; i++) chatters.push_back(thread(chat_client, i, messages, pause_ms));
    while (ready < clients + floods) this_thread::sleep_for(milliseconds(5));

    auto start = steady_clock::now();
    go = true;
    for (thread& t : chatters) t.join();
    double seconds = since(start) / 1e6;
    done = true;
    for (thread& t : flooders) t.join();

    sort(times.begin(), times.end());
    double rate = times.size() / seconds;
    cout << times.size() << " replies in " << seconds << " s, " << errors << " errors" << endl;
    cout << "messages/sec " << rate << ", p50 " << percentile(times, 50) << " ms, p95 "
         << percentile(times, 95) << " ms, p99 " << percentile(times, 99) << " ms" << endl;
    cout << "csv," << rate << "," << percentile(times, 50) << "," << percentile(times, 95) << ","
         << percentile(times, 99) << "," << errors << endl;
}

// waits for the bot's answer
long wait_for_bot(Client& c, steady_clock::time_point start) {
    Header h;
    string payload;
    while (since(start) < 60000000) {  // give up after 60 s
        if (!next_frame(c, h, payload)) continue;
        if (h.msg_type != PUSH) continue;
        Reader r(payload);
        if (r.getString().find("] bot(") != string::npos) return since(start);
    }
    return -1;
}

// bot answer times, new then cached
void run_bot(int questions) {
    string topics[] = {"what is a mutex", "what is a semaphore", "what is a deadlock",
                       "what is paging", "what is a context switch"};
    Client c;
    if (!connect_tls(c) || !login(c, "benchbot")) {
        cout << "couldn't connect" << endl;
        return;
    }
    for (int round = 0; round < 2; round++) {  // round 2 should hit the cache
        for (int i = 0; i < questions; i++) {
            Writer w;
            w.putU32(1);
            w.putString("ask");
            w.putString(topics[i % 5] + (i >= 5 ? " " + to_string(i) : ""));
            auto start = steady_clock::now();
            send_request(c, ASK_BOT, w.buf);
            long us = wait_for_bot(c, start);
            string kind = round == 0 ? "new" : "cached";
            cout << kind << " answer " << i << ": " << us / 1000.0 << " ms" << endl;
            cout << "csv," << kind << "," << i << "," << us / 1000.0 << endl;
        }
    }
    disconnect(c);
}

// more groups than the cache holds
void run_groups(int count) {
    Client c;
    if (!connect_tls(c) || !login(c, "benchgroups")) {
        cout << "couldn't connect" << endl;
        return;
    }
    vector<int> gids;
    string reply;
    for (int i = 0; i < count; i++) {
        Writer w;
        w.putString("bench" + to_string(i));
        if (call(c, CREATE_GROUP, w.buf, reply) < 0) continue;  // already made last time
        Reader r(reply);
        gids.push_back(r.getU32());
    }
    for (int gid : gids) {  // one message each fills the cache
        Writer w;
        w.putU32(gid);
        w.putString("hello group");
        call(c, SEND_MESSAGE, w.buf, reply);
    }
    Client other;  // a new member reads each history
    if (connect_tls(other) && login(other, "benchgroups2")) {
        for (int gid : gids) {
            Writer w;
            w.putU32(gid);
            call(other, JOIN_GROUP, w.buf, reply);
        }
        disconnect(other);
    }
    cout << "made " << gids.size() << " groups" << endl;
    disconnect(c);
}

// random chats, joins and bot questions
void stress_client(int id, int seconds, atomic<long>& requests, atomic<long>& error_replies, atomic<long>& no_reply) {
    Client c;
    if (!connect_tls(c) || !login(c, "stress" + to_string(id))) {
        no_reply++;
        return;
    }
    mt19937 dice(id);
    int group = 1;
    string reply;
    auto start = steady_clock::now();
    for (int i = 0; since(start) < seconds * 1000000L; i++) {
        int roll = dice() % 10;
        Writer w;
        int proc;
        if (roll < 5) {  // half the time, chat
            proc = SEND_MESSAGE;
            w.putU32(group);
            w.putString("stress " + to_string(id) + " " + to_string(i));
        } else if (roll < 7) {  // join a random group
            proc = JOIN_GROUP;
            group = 1 + dice() % 6;
            w.putU32(group);
        } else if (roll < 8) {  // make a group
            proc = CREATE_GROUP;
            w.putString("s" + to_string(id) + "_" + to_string(i));
        } else if (roll < 9) {
            proc = LIST_GROUPS;
        } else {  // few questions, so some cache hits
            proc = ASK_BOT;
            w.putU32(group);
            w.putString("ask");
            w.putString("question " + to_string(dice() % 4));
        }
        long result = call(c, proc, w.buf, reply);
        requests++;
        if (result == -1) no_reply++;
        if (result == -2) error_replies++;  // like "you're not in that group"
        this_thread::sleep_for(milliseconds(dice() % 50));
    }
    disconnect(c);
}

// many clients at once
void run_stress(int clients, int seconds) {
    atomic<long> requests{0}, error_replies{0}, no_reply{0};
    vector<thread> threads;
    for (int i = 0; i < clients; i++)
        threads.push_back(thread(stress_client, i, seconds, ref(requests), ref(error_replies), ref(no_reply)));
    for (thread& t : threads) t.join();
    cout << clients << " clients, " << requests << " requests, " << error_replies << " error replies, "
         << no_reply << " with no reply" << endl;
    cout << (no_reply == 0 ? "PASS" : "FAIL") << "  every request got a reply" << endl;
}

// clients that vanish mid-message
void run_cut(int count) {
    for (int i = 0; i < count; i++) {
        Client c;
        if (!connect_tls(c) || !login(c, "cut" + to_string(i))) continue;
        Header h;
        h.msg_type = REQUEST;
        h.request_id = ++c.request_id;
        h.proc_id = SEND_MESSAGE;
        h.seq_num = ++c.seq;
        Writer w;
        w.putU32(1);
        w.putString("this message never finishes");
        string frame = sign_frame(h, w.buf, c.token);
        SSL_write(c.ssl, frame.data(), frame.size() / 2);  // only half
        linger hard = {1, 0};  // close with a reset
        setsockopt(c.fd, SOL_SOCKET, SO_LINGER, &hard, sizeof(hard));
        close(c.fd);
        SSL_free(c.ssl);
    }
    Client after;
    string reply;
    bool alive = connect_tls(after) && login(after, "aftercut") && call(after, STATS, "", reply) > 0;
    cout << (alive ? "PASS" : "FAIL") << "  server still works after " << count << " clients were cut off" << endl;
    if (alive) disconnect(after);
}

// prints the server's counters
void run_stats() {
    Client c;
    string reply;
    if (!connect_tls(c) || !login(c, "benchstats") || call(c, STATS, "", reply) < 0) {
        cout << "couldn't get stats" << endl;
        return;
    }
    Reader r(reply);
    cout << r.getString() << endl;
    disconnect(c);
}

// time per log service line
void run_log(int count) {
    auto start = steady_clock::now();
    for (int i = 0; i < count; i++) send_log("BENCH: log line " + to_string(i));
    double us = since(start) / (double)count;
    cout << "log service: " << us << " us per line (local, one way)" << endl;
    cout << "csv," << us << endl;
}

// tls and hmac cost, 4 ways
void run_tls(int frames) {
    string token = new_token();
    string text(100, 'x');  // a 100 byte chat message
    SSL_CTX* server_settings = tls_server("certs/server.crt", "certs/server.key");
    if (!server_settings) return;

    for (int way = 0; way < 4; way++) {
        bool use_tls = way >= 2;
        bool use_mac = way % 2 == 1;
        int fds[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
        SSL* sender = nullptr;
        SSL* receiver = nullptr;
        atomic<bool> receiver_ready{false};

        thread reader([&] {
            if (use_tls) {
                receiver = SSL_new(server_settings);
                SSL_set_fd(receiver, fds[1]);
                SSL_accept(receiver);
            }
            receiver_ready = true;
            string buffer, frame, payload;
            char bytes[65536];
            int got = 0;
            while (got < frames) {
                int n = use_tls ? SSL_read(receiver, bytes, sizeof(bytes)) : read(fds[1], bytes, sizeof(bytes));
                if (n <= 0) break;
                buffer.append(bytes, n);
                while (take_frame(buffer, frame) == 1) {
                    Header h;
                    if (use_mac) check_frame(frame, token, h, payload);
                    got++;
                }
            }
        });

        if (use_tls) {
            sender = SSL_new(settings);
            SSL_set_fd(sender, fds[0]);
            SSL_connect(sender);
        }
        while (!receiver_ready) this_thread::sleep_for(milliseconds(1));

        auto start = steady_clock::now();
        for (int i = 0; i < frames; i++) {
            Header h;
            h.msg_type = REQUEST;
            h.seq_num = i + 1;
            string frame = use_mac ? sign_frame(h, text, token) : encode_frame(h, text);
            if (use_tls) SSL_write(sender, frame.data(), frame.size());
            else if (write(fds[0], frame.data(), frame.size()) < 0) break;
        }
        reader.join();
        double rate = frames / (since(start) / 1e6);

        string name = use_tls ? (use_mac ? "tls+mac" : "tls") : (use_mac ? "mac" : "plain");
        cout << name << ": " << rate << " messages/sec" << endl;
        cout << "csv," << name << "," << rate << endl;
        if (sender) SSL_free(sender);
        if (receiver) SSL_free(receiver);
        close(fds[0]);
        close(fds[1]);
    }
}

int main(int argc, char* argv[]) {
    string mode = argc > 1 ? argv[1] : "";
    settings = tls_client();
    if (mode == "tls" && argc == 3) {
        run_tls(atoi(argv[2]));
        return 0;
    }
    if (mode == "log" && argc == 3) {
        run_log(atoi(argv[2]));
        return 0;
    }
    if (argc < 4) {
        cout << "Usage:" << endl
             << "  " << argv[0] << " load <host> <port> <clients> <messages> [flood_clients] [pause_ms]" << endl
             << "  " << argv[0] << " bot <host> <port> <questions>" << endl
             << "  " << argv[0] << " groups <host> <port> <count>" << endl
             << "  " << argv[0] << " stress <host> <port> <clients> <seconds>" << endl
             << "  " << argv[0] << " cut <host> <port> <count>" << endl
             << "  " << argv[0] << " stats <host> <port>" << endl
             << "  " << argv[0] << " tls <messages>" << endl
             << "  " << argv[0] << " log <lines>" << endl;
        return 1;
    }
    host = argv[2];
    if (host == "localhost") host = "127.0.0.1";
    port = atoi(argv[3]);

    if (mode == "load" && argc >= 6)
        run_load(atoi(argv[4]), atoi(argv[5]), argc > 6 ? atoi(argv[6]) : 0, argc > 7 ? atoi(argv[7]) : 0);
    else if (mode == "bot" && argc == 5)
        run_bot(atoi(argv[4]));
    else if (mode == "stress" && argc == 6)
        run_stress(atoi(argv[4]), atoi(argv[5]));
    else if (mode == "cut" && argc == 5)
        run_cut(atoi(argv[4]));
    else if (mode == "groups" && argc == 5)
        run_groups(atoi(argv[4]));
    else if (mode == "stats")
        run_stats();
    else
        cout << "Unknown mode" << endl;
    return 0;
}
