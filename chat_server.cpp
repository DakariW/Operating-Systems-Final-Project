// Multi-client, multi-group chat server (Step 1).
//
// Thread model (design doc, route b):
//   main thread   - sets up, then waits for Ctrl+C (SIGINT/SIGTERM) and shuts down cleanly
//   I/O thread    - owns every socket. epoll watches the listen socket, all clients and an
//                   eventfd. Reads whole messages and hands them to the worker pool; sends
//                   whatever the workers queued.
//   chat workers  - (default 4) run the chat logic: commands, join, send, list ...
//
// Workers never call send()/recv(). They append to a session's outbox and wake the I/O
// thread through the eventfd, so a slow client can never block a worker.
//
// Usage: ./chat_server [port] [workers]
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "net.h"
#include "chat_state.h"
#include "chat_server.h"
#include "scheduler.h"
#include <openssl/err.h>

static const size_t MAX_BACKLOG = 1 << 20;   // drop a client that stops reading (1 MB queued)

static int epfd = -1, wakefd = -1, listenfd = -1;
static ChatState* chat = nullptr;

// tls settings, one ssl per socket
static SSL_CTX* tls_settings = nullptr;
static std::map<int, SSL*> tls;

// ---------- logging (one line at a time, threads don't interleave) ----------
static std::mutex log_mtx;
static void log_line(const std::string& s) {
    std::lock_guard<std::mutex> lk(log_mtx);
    std::cout << s << std::endl;
}

// ---------- workers -> I/O thread: queued output ----------
static std::mutex pend_mtx;                          // leaf lock
static std::vector<SessionPtr> pending;              // sessions with new output
static std::atomic<bool> io_stop{false};

static void wake_io() {
    uint64_t one = 1;
    ssize_t r = write(wakefd, &one, sizeof(one));
    (void)r;
}

// Called by workers (through ChatState). Never does network I/O.
static void deliver(const SessionPtr& s, const std::string& text) {
    if (s->closed) return;
    {
        std::lock_guard<std::mutex> lk(s->out_mtx);
        s->outbuf += encode_push(text);
    }
    {
        std::lock_guard<std::mutex> lk(pend_mtx);
        pending.push_back(s);
    }
    wake_io();
}

// sends an RPC reply (already a full frame)
static void send_reply(const SessionPtr& s, const std::string& bytes) {
    if (s->closed || bytes.empty()) return;
    {
        std::lock_guard<std::mutex> lk(s->out_mtx);
        s->outbuf += bytes;
    }
    {
        std::lock_guard<std::mutex> lk(pend_mtx);
        pending.push_back(s);
    }
    wake_io();
}

// ---------- worker pool ----------
// The ready queue holds sessions that have work. A session is in the queue (or being run)
// at most once, so its messages are handled one at a time, in the order they arrived,
// while different clients run in parallel on different workers.
static std::mutex q_mtx;
static std::condition_variable q_cv;
static Scheduler ready;  // high (sjf) and low (fcfs) queues
static bool workers_stop = false;

static void push_ready(const SessionPtr& s) {
    {
        std::lock_guard<std::mutex> lk(q_mtx);
        ready.add(s);  // scheduler picks the queue
    }
    q_cv.notify_one();
}

// I/O thread: give a session a new task
static void submit(const SessionPtr& s, Incoming in) {
    bool queue_it = false;
    {
        std::lock_guard<std::mutex> lk(s->in_mtx);
        s->inbox.push_back(std::move(in));
        if (!s->scheduled) { s->scheduled = true; queue_it = true; }
    }
    if (queue_it) push_ready(s);
}

static const char* HELP =
    "* Commands:\n"
    "*   <text>             send to your current group\n"
    "*   /list              list groups\n"
    "*   /create <name>     make a group and join it\n"
    "*   /join <id|name>    join a group (shows the last 10 messages)\n"
    "*   /switch <id|name>  pick which joined group your messages go to\n"
    "*   /leave [id|name]   leave a group (default: current)\n"
    "*   /nick <name>       change your name\n"
    "*   /who               who's online\n"
    "*   /mygroups          groups you're in\n"
    "*   /quit              disconnect";

static void reply_err(const SessionPtr& s, const std::string& err) {
    if (!err.empty()) deliver(s, "! " + err);
}

static int group_arg(const SessionPtr& s, const std::string& arg) {
    int gid = chat->find_group(arg);
    if (!gid) deliver(s, "! No group '" + arg + "'. Try /list.");
    return gid;
}

// old text commands, rpc replaced them
[[maybe_unused]] static void handle_line(const SessionPtr& s, const std::string& line) {
    if (line.empty()) return;
    if (line[0] != '/') {                       // plain text -> current group
        reply_err(s, chat->send_message(s, line));
        return;
    }

    std::istringstream in(line);
    std::string cmd, arg;
    in >> cmd;
    std::getline(in, arg);
    size_t a = arg.find_first_not_of(' ');
    arg = (a == std::string::npos) ? "" : arg.substr(a, arg.find_last_not_of(' ') - a + 1);

    if (cmd == "/help") {
        deliver(s, HELP);
    } else if (cmd == "/list") {
        std::string out = "* Groups:";
        for (auto& g : chat->list_groups())
            out += "\n*   #" + std::to_string(g.id) + " " + g.name + " (" +
                   std::to_string(g.members) + " online)" +
                   (s->groups.count(g.id) ? (g.id == s->currentGroup ? "  <- current" : "  [joined]") : "");
        deliver(s, out);
    } else if (cmd == "/who") {
        auto users = chat->list_users();
        std::string out = "* Online (" + std::to_string(users.size()) + "):";
        for (auto& u : users) out += " " + u;
        deliver(s, out);
    } else if (cmd == "/mygroups") {
        std::string out = "* You're in:";
        for (int gid : s->groups)
            out += " [" + chat->label(gid) + (gid == s->currentGroup ? " *current*" : "") + "]";
        if (s->groups.empty()) out += " nothing";
        deliver(s, out);
    } else if (cmd == "/nick") {
        if (arg.empty()) return deliver(s, "! Usage: /nick <name>");
        reply_err(s, chat->set_name(s, arg));
    } else if (cmd == "/create") {
        if (arg.empty()) return deliver(s, "! Usage: /create <name>");
        reply_err(s, chat->create_group(s, arg));
    } else if (cmd == "/join") {
        if (arg.empty()) return deliver(s, "! Usage: /join <id|name>");
        if (int gid = group_arg(s, arg)) reply_err(s, chat->join_group(s, gid));
    } else if (cmd == "/switch") {
        if (arg.empty()) return deliver(s, "! Usage: /switch <id|name>");
        if (int gid = group_arg(s, arg)) reply_err(s, chat->switch_group(s, gid));
    } else if (cmd == "/leave") {
        int gid = arg.empty() ? s->currentGroup : group_arg(s, arg);
        if (arg.empty() && !gid) return deliver(s, "! You're not in a group.");
        if (gid) reply_err(s, chat->leave_group(s, gid));
    } else {
        deliver(s, "! Unknown command " + cmd + ". Type /help.");
    }
}

static void run_task(const SessionPtr& s, const Incoming& in) {
    switch (in.kind) {
    case Incoming::CONNECT:    chat->connect(s); break;
    case Incoming::MESSAGE:    send_reply(s, rpc_dispatch(*chat, s, in.text)); break;
    case Incoming::DISCONNECT: chat->disconnect(s);
                               log_line("User " + std::to_string(s->userId) + " (" + s->name + ") left");
                               break;
    }
}

static void worker_main() {
    for (;;) {
        SessionPtr s;
        {
            std::unique_lock<std::mutex> lk(q_mtx);
            q_cv.wait(lk, [] { return workers_stop || !ready.empty(); });
            if (workers_stop) return;
            s = ready.next();  // scheduler picks who goes next
        }
        Incoming in;
        {
            std::lock_guard<std::mutex> lk(s->in_mtx);
            in = std::move(s->inbox.front());
            s->inbox.pop_front();
        }
        run_task(s, in);
        bool again;
        {
            std::lock_guard<std::mutex> lk(s->in_mtx);
            again = !s->inbox.empty();
            if (!again) s->scheduled = false;
        }
        if (again) push_ready(s);   // back of the line, so one chatty client can't hog a worker
    }
}

// ---------- I/O thread ----------
static std::map<int, SessionPtr> conns;   // fd -> session, I/O thread only

static void set_events(const SessionPtr& s, bool want_write) {
    epoll_event ev{};
    ev.events = EPOLLIN | EPOLLRDHUP;
    if (want_write) ev.events |= EPOLLOUT;
    ev.data.fd = s->fd;
    epoll_ctl(epfd, EPOLL_CTL_MOD, s->fd, &ev);
    s->want_write = want_write;
}

static void close_conn(SessionPtr s, const std::string& why) {   // by value: we erase it from conns
    if (s->closed) return;
    s->closed = true;
    epoll_ctl(epfd, EPOLL_CTL_DEL, s->fd, nullptr);
    SSL_free(tls[s->fd]);
    tls.erase(s->fd);
    close(s->fd);
    conns.erase(s->fd);
    log_line("Connection from " + s->ip + " closed (" + why + "), " +
             std::to_string(conns.size()) + " connected");
    submit(s, {Incoming::DISCONNECT, ""});   // runs after any messages it already sent
}

static void flush(const SessionPtr& s) {
    if (s->closed) return;
    {
        std::lock_guard<std::mutex> lk(s->out_mtx);
        s->sendbuf += s->outbuf;
        s->outbuf.clear();
    }
    bool handshaking = false;
    while (!s->sendbuf.empty()) {
        ERR_clear_error();  // forget old errors
        int n = SSL_write(tls[s->fd], s->sendbuf.data(), s->sendbuf.size());
        if (n > 0) { s->sendbuf.erase(0, n); continue; }
        int err = SSL_get_error(tls[s->fd], n);
        if (err == SSL_ERROR_WANT_WRITE) break;                          // socket full, wait for EPOLLOUT
        if (err == SSL_ERROR_WANT_READ) { handshaking = true; break; }   // handshake not done yet
        return close_conn(s, "send failed");
    }
    if (s->sendbuf.size() > MAX_BACKLOG) return close_conn(s, "not reading, too far behind");
    bool want = !s->sendbuf.empty() && !handshaking;
    if (want != s->want_write) set_events(s, want);
}

static void read_conn(const SessionPtr& s) {
    char buf[4096];
    for (;;) {
        ERR_clear_error();  // forget old errors
        int n = SSL_read(tls[s->fd], buf, sizeof(buf));  // also does the handshake
        if (n > 0) {
            s->inbuf.append(buf, n);
            std::string msg;
            int r;
            while ((r = take_frame(s->inbuf, msg)) == 1)
                submit(s, {Incoming::MESSAGE, msg});
            if (r < 0) return close_conn(s, "message too big");
            continue;
        }
        int err = SSL_get_error(tls[s->fd], n);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) return flush(s);   // read everything for now
        return close_conn(s, "client disconnected or not TLS");
    }
}

static void accept_all() {
    for (;;) {
        sockaddr_in a{};
        socklen_t len = sizeof(a);
        int fd = accept4(listenfd, (sockaddr*)&a, &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) perror("accept");
            return;
        }
        auto s = std::make_shared<Session>();
        s->fd = fd;
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
        s->ip = ip;
        s->userId = chat->new_user_id();

        epoll_event ev{};
        ev.events = EPOLLIN | EPOLLRDHUP;
        ev.data.fd = fd;
        if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) < 0) { perror("epoll_ctl"); close(fd); continue; }
        SSL* ssl = SSL_new(tls_settings);  // tls on every connection
        SSL_set_fd(ssl, fd);
        SSL_set_accept_state(ssl);
        tls[fd] = ssl;
        conns[fd] = s;
        log_line("Client connected from " + s->ip + " as user " + std::to_string(s->userId) +
                 ", " + std::to_string(conns.size()) + " connected");
        submit(s, {Incoming::CONNECT, ""});
    }
}

static void drain_pending() {
    std::vector<SessionPtr> batch;
    {
        std::lock_guard<std::mutex> lk(pend_mtx);
        batch.swap(pending);
    }
    for (auto& s : batch) flush(s);
}

static void io_main() {
    epoll_event evs[64];
    while (!io_stop) {
        int n = epoll_wait(epfd, evs, 64, -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            break;
        }
        for (int i = 0; i < n; i++) {
            int fd = evs[i].data.fd;
            uint32_t e = evs[i].events;
            if (fd == listenfd) {
                accept_all();
            } else if (fd == wakefd) {
                uint64_t v;
                ssize_t r = read(wakefd, &v, sizeof(v));
                (void)r;
                drain_pending();
            } else {
                auto it = conns.find(fd);
                if (it == conns.end()) continue;    // closed earlier in this batch
                SessionPtr s = it->second;
                if (e & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR)) read_conn(s);
                if (!s->closed && (e & EPOLLOUT)) flush(s);
            }
        }
    }

    // shutdown: send what's queued plus a goodbye, then close every socket
    drain_pending();
    for (auto& c : conns) {
        SessionPtr s = c.second;
        {
            std::lock_guard<std::mutex> lk(s->out_mtx);
            s->outbuf += encode_push("* Server is shutting down. Bye!");
        }
        flush(s);
        if (s->closed) continue;
        SSL_free(tls[s->fd]);
        shutdown(s->fd, SHUT_RDWR);
        close(s->fd);
        s->closed = true;
    }
    conns.clear();
    tls.clear();
}

// ---------- main ----------
int main(int argc, char* argv[]) {
    int port = 8080;
    if (argc > 1) port = atoi(argv[1]);
    if (port < 1 || port > 65535) {
        std::cerr << "Invalid port. Use 1-65535." << std::endl;
        return 1;
    }
    int nworkers = 4;   // design doc: 4 chat workers
    if (argc > 2) nworkers = atoi(argv[2]);
    if (nworkers < 1 || nworkers > 64) {
        std::cerr << "Workers must be 1-64." << std::endl;
        return 1;
    }
    for (int i = 1; i < argc; i++)
        if (std::string(argv[i]) == "--mock-llm") mock_llm = true;  // canned bot answers

    signal(SIGPIPE, SIG_IGN);   // a closed client won't kill the server

    // Block SIGINT/SIGTERM in every thread (threads inherit this mask). Only the main
    // thread receives them, through sigwait() below, so no worker is interrupted mid-task.
    sigset_t sigs;
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGINT);
    sigaddset(&sigs, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &sigs, nullptr);

    listenfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listenfd < 0) { perror("socket"); return 1; }
    int opt = 1;
    setsockopt(listenfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(listenfd, (sockaddr*)&addr, sizeof(addr)) < 0) { perror("bind"); return 1; }
    if (listen(listenfd, 128) < 0) { perror("listen"); return 1; }

    epfd = epoll_create1(EPOLL_CLOEXEC);
    wakefd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (epfd < 0 || wakefd < 0) { perror("epoll/eventfd"); return 1; }
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = listenfd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, listenfd, &ev);
    ev.data.fd = wakefd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, wakefd, &ev);

    tls_settings = tls_server("certs/server.crt", "certs/server.key");
    if (!tls_settings) {
        std::cerr << "Can't load certs/server.crt and certs/server.key. Run: bash certs/make_cert.sh" << std::endl;
        return 1;
    }

    ChatState state(deliver);
    chat = &state;

    std::thread io(io_main);
    std::vector<std::thread> workers;
    for (int i = 0; i < nworkers; i++) workers.emplace_back(worker_main);

    log_line("Chat server listening on port " + std::to_string(port) + " with " +
             std::to_string(nworkers) + " workers. Ctrl+C to stop.");

    int sig = 0;
    sigwait(&sigs, &sig);
    log_line(std::string("\nGot ") + (sig == SIGINT ? "SIGINT" : "SIGTERM") + ", shutting down...");

    // 1. stop the workers (they finish the task they're on)
    {
        std::lock_guard<std::mutex> lk(q_mtx);
        workers_stop = true;
    }
    q_cv.notify_all();
    for (auto& t : workers) t.join();
    bot_stop();  // stop the bot before memory is freed

    // 2. stop the I/O thread: it flushes, says goodbye, closes every socket
    io_stop = true;
    wake_io();
    io.join();

    close(listenfd);
    close(epfd);
    close(wakefd);
    log_line("Server stopped cleanly.");
    return 0;
}
