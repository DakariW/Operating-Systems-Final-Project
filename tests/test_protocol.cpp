#include <iostream>
#include <string>
#include <unistd.h>
#include <sys/socket.h>
#include "../rpc.h"

using namespace std;

int passed = 0, failed = 0;

void check(bool ok, const string& name) {
    cout << (ok ? "PASS  " : "FAIL  ") << name << endl;
    if (ok) passed++;
    else failed++;
}

// two connected sockets inside one program
void make_pair(int& a, int& b) {
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    a = sv[0];
    b = sv[1];
}

// sends a raw header with chosen fields
void send_raw(int fd, Header h) {
    char b[HEADER_SIZE];
    write_header(b, h);
    send_all(fd, b, HEADER_SIZE);
}

int main() {
    int a, b;
    Header h, got;
    string p;

    // 1. good frame comes out the same
    make_pair(a, b);
    h.msg_type = REQUEST; h.request_id = 77; h.proc_id = SEND_MESSAGE; h.seq_num = 5;
    send_frame(a, h, "hello");
    int r = recv_frame(b, got, p);
    check(r == FRAME_OK && got.request_id == 77 && got.proc_id == 5 && got.seq_num == 5 && p == "hello", "good frame round trip");
    close(a); close(b);

    // 2. header bytes are big-endian
    char raw[HEADER_SIZE];
    h.payload_len = 5;
    write_header(raw, h);
    check((unsigned char)raw[0] == 0xC4 && (unsigned char)raw[1] == 0xA7 && raw[2] == 2 && (unsigned char)raw[7] == 77, "network byte order (C4 A7 first)");

    // 3. bad magic
    make_pair(a, b);
    Header bad = h; bad.magic = 0x1234; bad.payload_len = 0;
    send_raw(a, bad);
    check(recv_frame(b, got, p) == FRAME_BAD_MAGIC, "bad magic rejected");
    close(a); close(b);

    // 4. wrong version
    make_pair(a, b);
    bad = h; bad.version = 1; bad.payload_len = 0;
    send_raw(a, bad);
    check(recv_frame(b, got, p) == FRAME_BAD_VERSION, "wrong version rejected");
    close(a); close(b);

    // 5. bad msg_type
    make_pair(a, b);
    bad = h; bad.msg_type = 9; bad.payload_len = 0;
    send_raw(a, bad);
    check(recv_frame(b, got, p) == FRAME_BAD_TYPE, "bad msg_type rejected");
    close(a); close(b);

    // 6. 4 GB length, rejected before allocating
    make_pair(a, b);
    bad = h; bad.payload_len = 4000000000u;
    send_raw(a, bad);
    p = "";
    check(recv_frame(b, got, p) == FRAME_TOO_BIG && p.capacity() < 1000, "4 GB payload_len rejected, no memory used");
    close(a); close(b);

    // 7. half a header, then hang up
    make_pair(a, b);
    send_all(a, raw, 10);
    close(a);
    check(recv_frame(b, got, p) == FRAME_CLOSED, "cut-off header rejected");
    close(b);

    // 8. payload shorter than payload_len, then hang up
    make_pair(a, b);
    bad = h; bad.payload_len = 50;
    send_raw(a, bad);
    send_all(a, "only10byte", 10);
    close(a);
    check(recv_frame(b, got, p) == FRAME_CLOSED, "cut-off payload rejected");
    close(b);

    // 9. two frames back to back
    make_pair(a, b);
    h.request_id = 1; send_frame(a, h, "one");
    h.request_id = 2; send_frame(a, h, "two");
    string p1, p2;
    Header g1, g2;
    bool ok = recv_frame(b, g1, p1) == FRAME_OK && recv_frame(b, g2, p2) == FRAME_OK;
    check(ok && p1 == "one" && p2 == "two" && g1.request_id == 1 && g2.request_id == 2, "two frames in a row both read");
    close(a); close(b);

    // 10. Writer and Reader match
    Writer w;
    w.putU32(42);
    w.putString("cs-team");
    w.putVector({"a", "bb"});
    Reader rd(w.buf);
    uint32_t n = rd.getU32();
    string s = rd.getString();
    vector<string> v = rd.getVector();
    check(n == 42 && s == "cs-team" && v.size() == 2 && v[1] == "bb", "Writer/Reader round trip");

    // 11. Reader throws when the buffer is too short
    string shortbuf = w.buf.substr(0, 6);
    bool threw = false;
    try {
        Reader r2(shortbuf);
        r2.getU32();
        r2.getString();
    } catch (exception& e) {
        threw = true;
    }
    check(threw, "Reader throws on buffer underrun");

    // 12. take_frame waits for a whole frame (server side)
    string buf, f;
    Header th;
    th.msg_type = REQUEST; th.request_id = 9; th.proc_id = LIST_GROUPS;
    string full = encode_frame(th, "abc");
    buf = full.substr(0, 10);
    int t1 = take_frame(buf, f);
    buf += full.substr(10, 11);  // header done, body not yet
    int t2 = take_frame(buf, f);
    buf += full.substr(21);
    int t3 = take_frame(buf, f);
    check(t1 == 0 && t2 == 0 && t3 == 1 && f == full && buf.empty(), "take_frame waits for the rest, then gives one frame");

    // 13. take_frame, two frames in one buffer
    buf = encode_frame(th, "one") + encode_frame(th, "two");
    string f1, f2;
    bool two = take_frame(buf, f1) == 1 && take_frame(buf, f2) == 1 && buf.empty();
    check(two && f1.substr(HEADER_SIZE) == "one" && f2.substr(HEADER_SIZE) == "two", "take_frame splits two frames in a row");

    // 14. take_frame rejects bad headers before waiting for the body
    Header tb = th; tb.payload_len = 4000000000u;
    char tbuf[HEADER_SIZE];
    write_header(tbuf, tb);
    buf.assign(tbuf, HEADER_SIZE);
    int t4 = take_frame(buf, f);
    tb = th; tb.magic = 0x1234; tb.payload_len = 0;
    write_header(tbuf, tb);
    buf.assign(tbuf, HEADER_SIZE);
    int t5 = take_frame(buf, f);
    check(t4 == -FRAME_TOO_BIG && t5 == -FRAME_BAD_MAGIC, "take_frame rejects 4 GB length and bad magic");

    cout << passed << " passed, " << failed << " failed" << endl;
    return failed == 0 ? 0 : 1;
}
