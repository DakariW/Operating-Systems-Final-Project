#pragma once
#include <vector>
#include <stdexcept>
#include "protocol.h"

using namespace std;

// proc_id values
#define LOGIN 1
#define LIST_GROUPS 2
#define CREATE_GROUP 3
#define JOIN_GROUP 4
#define SEND_MESSAGE 5
#define LEAVE_GROUP 6
#define ASK_BOT 7  // bot, goes to the low queue
#define STATS 8    // counters for the benchmarks
#define SET_ROLE 9

// packs values into bytes
class Writer {
public:
    string buf;

    void putU32(uint32_t n) {
        n = htonl(n);
        buf.append((char*)&n, 4);
    }
    void putString(const string& s) {
        putU32(s.size());
        buf += s;
    }
    void putVector(const vector<string>& v) {
        putU32(v.size());
        for (auto& s : v) putString(s);
    }
};

// unpacks values, throws if too short
class Reader {
public:
    const string& buf;
    size_t pos = 0;

    Reader(const string& b) : buf(b) {}

    void need(size_t n) {
        if (pos + n > buf.size()) throw runtime_error("buffer underrun");
    }
    uint32_t getU32() {
        need(4);
        uint32_t n;
        memcpy(&n, buf.data() + pos, 4);
        pos += 4;
        return ntohl(n);
    }
    string getString() {
        uint32_t n = getU32();
        need(n);
        string s = buf.substr(pos, n);
        pos += n;
        return s;
    }
    vector<string> getVector() {
        uint32_t n = getU32();
        if (n > 1000) throw runtime_error("list too long");
        vector<string> v;
        for (uint32_t i = 0; i < n; i++) v.push_back(getString());
        return v;
    }
};

// a chat line as a PUSH frame
inline string encode_push(const string& text) {
    Header h;
    h.msg_type = PUSH;
    h.proc_id = SEND_MESSAGE;
    Writer w;
    w.putString(text);
    return encode_frame(h, w.buf);
}
