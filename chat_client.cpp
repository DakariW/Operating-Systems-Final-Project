#include <iostream>
#include <string>
#include <sstream>
#include <cstring>
#include <cstdlib>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <poll.h>
#include <fcntl.h>
#include <map>
#include <set>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <fstream>
#include "rpc.h"
#include "security.h"
#include <openssl/err.h>
#include <openssl/x509.h>
#include <openssl/evp.h>

using namespace std;

int client_fd;
SSL* ssl;              // encrypted connection
mutex ssl_mutex;  // one thread uses ssl at a time

// a call waiting for its reply
struct Slot {
    bool done = false;
    Header h;
    string payload;
};

mutex pending_mutex;
condition_variable cv;
map<uint32_t, Slot*> pending;  // request_id -> waiting call
uint32_t next_request = 1;
uint32_t seq = 0;
set<int> joined = {1};  // server puts you in #1 general
int current_group = 1;       // group you're typing in
string token;           // signs every request after login

struct GroupInfo {
    int id;
    string name;
    int count;
};

// sends bytes over tls
bool send_tls(const string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int n, err = 0;
        {
            lock_guard<mutex> lock(ssl_mutex);
            ERR_clear_error();  // forget old errors
            n = SSL_write(ssl, data.data() + sent, data.size() - sent);
            if (n <= 0) err = SSL_get_error(ssl, n);
        }
        if (n > 0) sent += n;
        else if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
            pollfd p = {client_fd, POLLOUT | POLLIN, 0};
            poll(&p, 1, 100);
        } else return false;
    }
    return true;
}

// prints pushes, hands replies to callers
void* receive_loop(void*) {
    string buffer, frame;
    char bytes[4096];
    for (;;) {
        int n, err = 0;
        {
            lock_guard<mutex> lock(ssl_mutex);
            ERR_clear_error();  // forget old errors
            n = SSL_read(ssl, bytes, sizeof(bytes));
            if (n <= 0) err = SSL_get_error(ssl, n);
        }
        if (n <= 0) {
            if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) break;
            pollfd p = {client_fd, POLLIN, 0};  // wait without holding the lock
            poll(&p, 1, -1);
            continue;
        }
        buffer.append(bytes, n);
        int result;
        while ((result = take_frame(buffer, frame)) == 1) {  // same framing as the server
            Header h;
            read_header(frame.data(), h);
            string payload = frame.substr(HEADER_SIZE);
            if (h.msg_type == PUSH) {
                try {
                    Reader r(payload);
                    cout << r.getString() << endl;
                } catch (exception& e) {}
                continue;
            }
            lock_guard<mutex> lock(pending_mutex);
            auto it = pending.find(h.request_id);
            if (it != pending.end()) {  // late replies are ignored
                it->second->h = h;
                it->second->payload = payload;
                it->second->done = true;
                cv.notify_all();
            }
        }
        if (result < 0) break;
    }
    cout << "Server closed the connection." << endl;
    exit(0);
}

// sends a request, retries 3 times
bool call(int proc, const string& args, string& reply) {
    uint32_t id = next_request++;
    Slot slot;
    {
        lock_guard<mutex> lock(pending_mutex);
        pending[id] = &slot;
    }

    bool ok = false;
    for (int t = 0; t < 4; t++) {  // first try + 3 retries
        Header h;
        h.msg_type = REQUEST;
        h.request_id = id;  // same id on every retry
        h.proc_id = proc;
        h.seq_num = ++seq;
        if (token == "") send_tls(encode_frame(h, args));
        else send_tls(sign_frame(h, args, token));

        unique_lock<mutex> lock(pending_mutex);
        if (cv.wait_for(lock, chrono::seconds(3), [&] { return slot.done; })) {
            ok = true;
            break;
        }
        lock.unlock();
        if (t < 3) {
            cout << "(no reply, retrying...)" << endl;
            usleep(200000 << t);  // 200, 400, 800 ms
        }
    }

    {
        lock_guard<mutex> lock(pending_mutex);
        pending.erase(id);
    }
    if (!ok) {
        cout << "Server didn't answer." << endl;
        return false;
    }
    if (slot.h.msg_type == ERROR_MSG) {
        Reader r(slot.payload);
        cout << "Error: " << r.getString() << endl;
        return false;
    }
    reply = slot.payload;
    return true;
}

// client stubs
int login(const string& name, const string& password, uint32_t& role) {
    Writer w;
    w.putString(name);
    w.putString(password);
    string rep;
    if (!call(LOGIN, w.buf, rep)) return 0;
    Reader r(rep);
    int id = r.getU32();
    token = r.getString();
    role = r.getU32();
    return id;
}

vector<GroupInfo> listGroups() {
    vector<GroupInfo> v;
    string rep;
    if (!call(LIST_GROUPS, "", rep)) return v;
    Reader r(rep);
    uint32_t n = r.getU32();
    for (uint32_t i = 0; i < n; i++) {
        GroupInfo g;
        g.id = r.getU32();
        g.name = r.getString();
        g.count = r.getU32();
        v.push_back(g);
    }
    return v;
}

int createGroup(const string& name) {
    Writer w;
    w.putString(name);
    string rep;
    if (!call(CREATE_GROUP, w.buf, rep)) return 0;
    Reader r(rep);
    return r.getU32();
}

bool joinGroup(int id) {
    Writer w;
    w.putU32(id);
    string rep;
    return call(JOIN_GROUP, w.buf, rep);
}

int sendMessage(int group, const string& text) {
    Writer w;
    w.putU32(group);
    w.putString(text);
    string rep;
    if (!call(SEND_MESSAGE, w.buf, rep)) return 0;
    Reader r(rep);
    return r.getU32();
}

bool leaveGroup(int id) {
    Writer w;
    w.putU32(id);
    string rep;
    return call(LEAVE_GROUP, w.buf, rep);
}

// owner or moderator sets a role
void setRole(int group, const string& name, const string& role) {
    Writer w;
    w.putU32(group);
    w.putString(name);
    w.putString(role);
    string rep;
    if (!call(SET_ROLE, w.buf, rep)) return;
    Reader r(rep);
    cout << r.getString() << endl;
}

// asks the bot, answer comes later
int askBot(int group, const string& mode, const string& text) {
    Writer w;
    w.putU32(group);
    w.putString(mode);
    w.putString(text);
    string rep;
    if (!call(ASK_BOT, w.buf, rep)) return 0;
    cout << "(bot is thinking...)" << endl;
    Reader r(rep);
    return r.getU32();
}

// same server as last time?
bool check_server(const string& name) {
    X509* cert = SSL_get1_peer_certificate(ssl);
    if (cert == nullptr) return false;
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int size = 0;
    X509_digest(cert, EVP_sha256(), hash, &size);
    X509_free(cert);
    string fingerprint;
    char hex[3];
    for (unsigned int i = 0; i < size; i++) {
        snprintf(hex, sizeof(hex), "%02x", hash[i]);
        fingerprint += hex;
    }

    ifstream in("certs/known_servers.txt");
    string server, saved;
    while (in >> server >> saved) {
        if (server == name) return saved == fingerprint;  // must match
    }
    ofstream out("certs/known_servers.txt", ios::app);  // first time, remember it
    out << name << " " << fingerprint << endl;
    cout << "First time connecting to " << name << ", saved its certificate." << endl;
    return true;
}

// from echo client lab
int main(int argc, char* argv[]) {
    if (argc != 3) {
        cerr << "Usage: " << argv[0] << " <host> <port>" << endl;
        return 1;
    }
    string host = argv[1];
    int port = atoi(argv[2]);
    if (port < 1 || port > 65535) {  // make sure port is real
        cerr << "Invalid port '" << argv[2] << "'. Use a number from 1 to 65535." << endl;
        return 1;
    }
    if (host == "localhost") host = "127.0.0.1";  // inet_pton can't read localhost

    client_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (client_fd < 0) {
        perror("socket");
        return 1;
    }

    sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) <= 0) {  // bad address
        cerr << "Invalid address '" << argv[1] << "'" << endl;
        return 1;
    }

    if (connect(client_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("connect");
        cerr << "Nothing is listening on " << argv[1] << ":" << port << ". Is the server running?" << endl;
        return 1;
    }

    // tls connection to the server
    ssl = SSL_new(tls_client());
    SSL_set_fd(ssl, client_fd);
    if (SSL_connect(ssl) != 1) {
        cerr << "TLS failed." << endl;
        return 1;
    }
    if (!check_server(host + ":" + to_string(port))) {
        cerr << "This server's certificate changed, so it may not be our server." << endl;
        return 1;
    }
    fcntl(client_fd, F_SETFL, fcntl(client_fd, F_GETFL) | O_NONBLOCK);  // so reads never hold the lock

    // receive thread
    pthread_t t;
    pthread_create(&t, nullptr, receive_loop, nullptr);

    cout << "Commands: /login <name> <password>, /list, /create <name>, /join <id>, /leave [id], /role <name> <role>, @bot <question>, /summarize, /bench, /quit" << endl;
    cout << "Anything else is sent to your current group." << endl;

    string line;
    while (getline(cin, line)) {  // first word picks the command
        istringstream in(line);
        string cmd, a, b;
        in >> cmd >> a >> b;

        try {
            if (cmd == "/quit") {
                break;
            } else if (cmd == "/login") {
                uint32_t role = 0;
                int id = login(a, b, role);
                if (id) {
                    Permissions p = to_permissions(role);
                    cout << "Logged in as user " << id << ". You can:" << (p.chat ? " chat" : "") << (p.create ? " create" : "")
                              << (p.bot ? " bot" : "") << (p.admin ? " admin" : "") << endl;
                }
            } else if (cmd == "/list") {
                for (auto& g : listGroups())
                    cout << "  " << g.id << "  " << g.name << "  (" << g.count << " online)" << endl;
            } else if (cmd == "/create") {
                int id = createGroup(a);
                if (id) {
                    joined.insert(id);
                    current_group = id;
                }
            } else if (cmd == "/join") {
                int id = atoi(a.c_str());
                if (joinGroup(id)) {
                    joined.insert(id);
                    current_group = id;
                }
            } else if (cmd == "/leave") {
                int id = a.empty() ? current_group : atoi(a.c_str());
                if (leaveGroup(id)) {
                    joined.erase(id);
                    if (id == current_group) current_group = joined.empty() ? 0 : *joined.begin();  // same pick as the server
                }
            } else if (cmd == "/role") {
                setRole(current_group, a, b);  // in your current group
            } else if (cmd == "/bench") {
                int n = 1000;
                double total = 0, worst = 0;
                cout << "running " << n << " calls..." << endl;
                for (int i = 0; i < n; i++) {  // time 1000 ListGroups calls
                    auto t0 = chrono::steady_clock::now();
                    listGroups();
                    double ms = chrono::duration<double, milli>(chrono::steady_clock::now() - t0).count();
                    total += ms;
                    if (ms > worst) worst = ms;
                }
                cout << n << " calls, average " << total / n << " ms, slowest " << worst << " ms" << endl;
            } else if (cmd == "@bot") {
                askBot(current_group, "ask", line.size() > 5 ? line.substr(5) : "");
            } else if (cmd == "/summarize") {
                askBot(current_group, "summarize", "");
            } else if (!cmd.empty() && cmd[0] == '/') {
                cout << "Unknown command" << endl;
            } else if (!line.empty()) {
                if (current_group == 0) cout << "Join a group first (/list, then /join <id>)" << endl;
                else sendMessage(current_group, line);  // group id filled in for you
            }
        } catch (exception& e) {
            cout << "Bad reply from server: " << e.what() << endl;
        }
    }

    close(client_fd);
    return 0;
}
