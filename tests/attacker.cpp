#include <iostream>
#include <string>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <openssl/err.h>
#include "rpc.h"
#include "security.h"
using namespace std;

string host;
int port;
int client_fd;
SSL* ssl;
string buffer;   // bytes read but not used yet
string token;
uint32_t request_id = 0;
uint32_t seq = 0;
int passed = 0, failed = 0;

// prints PASS or FAIL
void check(bool ok, string name) {
    if (ok) {
        cout << "PASS  " << name << endl;
        passed++;
    } else {
        cout << "FAIL  " << name << endl;
        failed++;
    }
}

// tls connection, 2 s reply timeout
void connect_tls() {
    client_fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
    connect(client_fd, (sockaddr*)&addr, sizeof(addr));

    timeval wait = {2, 0};
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));

    ssl = SSL_new(tls_client());
    SSL_set_fd(ssl, client_fd);
    SSL_connect(ssl);
    buffer = "";
    token = "";
}

// closes the connection
void disconnect() {
    SSL_free(ssl);
    close(client_fd);
}

// sends raw bytes
void send_bytes(string bytes) {
    SSL_write(ssl, bytes.data(), bytes.size());
}

// a request, signed after login
string make_request(int proc, string args) {
    Header h;
    h.msg_type = REQUEST;
    h.request_id = ++request_id;
    h.proc_id = proc;
    h.seq_num = ++seq;
    if (token == "") return encode_frame(h, args);
    return sign_frame(h, args, token);
}

// reply type, 0 none, -1 hung up
int get_reply(string& text) {
    char bytes[4096];
    string frame;
    while (true) {
        while (take_frame(buffer, frame) == 1) {
            Header h;
            read_header(frame.data(), h);
            if (h.msg_type == PUSH || h.request_id != request_id) continue;
            text = frame.substr(HEADER_SIZE);
            if (h.msg_type == ERROR_MSG) {
                Reader r(text);
                text = r.getString();
            }
            return h.msg_type;
        }
        ERR_clear_error();
        errno = 0;
        int n = SSL_read(ssl, bytes, sizeof(bytes));
        if (n > 0) buffer.append(bytes, n);
        else if (errno == EAGAIN) return 0;
        else return -1;
    }
}

// logs in, keeps the token
int login(string name, string password, string& text) {
    Writer w;
    w.putString(name);
    w.putString(password);
    send_bytes(make_request(LOGIN, w.buf));
    int type = get_reply(text);
    if (type == RESPONSE) {
        Reader r(text);
        r.getU32();
        token = r.getString();
    }
    return type;
}

int main(int argc, char* argv[]) {
    if (argc != 3) {
        cout << "Usage: " << argv[0] << " <host> <port>" << endl;
        return 1;
    }
    host = argv[1];
    if (host == "localhost") host = "127.0.0.1";
    port = atoi(argv[2]);
    string text;
    char header[HEADER_SIZE];

    cout << "--- Malformed packets ---" << endl;
    connect_tls();
    Header h;
    h.magic = 0xBEEF;
    h.msg_type = REQUEST;
    h.request_id = request_id;
    write_header(header, h);
    send_bytes(string(header, HEADER_SIZE));
    check(get_reply(text) == -1, "bad magic: server hangs up");
    disconnect();

    connect_tls();
    h.magic = MAGIC;
    h.payload_len = 4000000000;
    write_header(header, h);
    send_bytes(string(header, HEADER_SIZE));
    check(get_reply(text) == -1, "4 GB payload_len: server hangs up");
    disconnect();

    connect_tls();
    login("attacker", "attack123", text);
    Writer w;
    w.putU32(5000);  // claims 5000 bytes, sends none
    send_bytes(make_request(CREATE_GROUP, w.buf));
    check(get_reply(text) == ERROR_MSG && text == "buffer underrun", "payload too short: refused");

    cout << "--- Replay ---" << endl;
    Writer msg;
    msg.putU32(1);
    msg.putString("replay me");
    string request = make_request(SEND_MESSAGE, msg.buf);
    send_bytes(request);
    int first = get_reply(text);
    send_bytes(request);  // the exact same bytes again
    check(first == RESPONSE && get_reply(text) == ERROR_MSG, "same message twice: second one refused");

    request = make_request(SEND_MESSAGE, msg.buf);
    request[HEADER_SIZE + 8] = 'X';  // change the text's first letter
    send_bytes(request);
    check(get_reply(text) == ERROR_MSG, "changed message: refused");
    disconnect();

    cout << "--- Brute force ---" << endl;
    connect_tls();
    login("victim", "rightpass", text);  // the real owner
    disconnect();

    connect_tls();
    login("victim", "guess1", text);
    login("victim", "guess2", text);
    login("victim", "guess3", text);
    check(text == "Wrong password. Locked for 30 s.", "3 wrong passwords: account locked");
    check(login("victim", "rightpass", text) == ERROR_MSG, "right password while locked: refused");
    disconnect();

    cout << "--- Tokens ---" << endl;
    connect_tls();
    login("attacker", "attack123", text);
    string real = token;
    token = new_token();  // a made-up token
    send_bytes(make_request(LIST_GROUPS, ""));
    check(get_reply(text) == ERROR_MSG && text == "Bad or missing HMAC.", "forged token: refused");
    token = real;
    disconnect();

    cout << "--- Banned from a group ---" << endl;
    connect_tls();
    login("banowner", "owner123", text);
    w = Writer();
    w.putString("ban" + to_string(time(0) % 100000));  // new group each run
    send_bytes(make_request(CREATE_GROUP, w.buf));
    get_reply(text);
    int gid = Reader(text).getU32();
    w = Writer();
    w.putU32(gid);
    w.putString("attacker");
    w.putString("banned");
    send_bytes(make_request(SET_ROLE, w.buf));
    get_reply(text);
    disconnect();

    connect_tls();
    login("attacker", "attack123", text);
    w = Writer();
    w.putU32(gid);
    w.putString("let me in");
    send_bytes(make_request(SEND_MESSAGE, w.buf));
    check(get_reply(text) == ERROR_MSG && text == "You can't post in #" + to_string(gid) + ".", "post to a group you're banned from: refused");
    w = Writer();
    w.putU32(gid);
    send_bytes(make_request(JOIN_GROUP, w.buf));
    check(get_reply(text) == ERROR_MSG && text == "You're banned from #" + to_string(gid) + ".", "join a group you're banned from: refused");
    disconnect();

    cout << "--- After the attacks ---" << endl;
    connect_tls();
    check(login("attacker", "attack123", text) == RESPONSE, "server still running");
    disconnect();

    cout << passed << " passed, " << failed << " failed" << endl;
    return 0;
}
