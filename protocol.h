#pragma once
#include <cstring>
#include "net.h"

using namespace std;

#define MAGIC 0xC4A7
#define VERSION 2
#define MAX_PAYLOAD 65536
#define HEADER_SIZE 20

// msg_type values
#define REQUEST 1
#define RESPONSE 2
#define PUSH 3
#define ERROR_MSG 4

// what recv_frame and take_frame can return
#define FRAME_OK 0
#define FRAME_CLOSED 1
#define FRAME_BAD_MAGIC 2
#define FRAME_BAD_VERSION 3
#define FRAME_BAD_TYPE 4
#define FRAME_TOO_BIG 5

// flags bits
#define FLAG_MAC 1

struct Header {
    uint16_t magic = MAGIC;
    uint8_t version = VERSION;
    uint8_t msg_type = 0;
    uint32_t request_id = 0;
    uint16_t proc_id = 0;
    uint16_t flags = 0;
    uint32_t seq_num = 0;
    uint32_t payload_len = 0;
};

// header into 20 bytes, network order
inline void write_header(char* b, const Header& h) {
    uint16_t s;
    uint32_t n;
    s = htons(h.magic);       memcpy(b, &s, 2);
    b[2] = h.version;
    b[3] = h.msg_type;
    n = htonl(h.request_id);  memcpy(b + 4, &n, 4);
    s = htons(h.proc_id);     memcpy(b + 8, &s, 2);
    s = htons(h.flags);       memcpy(b + 10, &s, 2);
    n = htonl(h.seq_num);     memcpy(b + 12, &n, 4);
    n = htonl(h.payload_len); memcpy(b + 16, &n, 4);
}

// 20 bytes back into a header
inline void read_header(const char* b, Header& h) {
    uint16_t s;
    uint32_t n;
    memcpy(&s, b, 2);      h.magic = ntohs(s);
    h.version = b[2];
    h.msg_type = b[3];
    memcpy(&n, b + 4, 4);  h.request_id = ntohl(n);
    memcpy(&s, b + 8, 2);  h.proc_id = ntohs(s);
    memcpy(&s, b + 10, 2); h.flags = ntohs(s);
    memcpy(&n, b + 12, 4); h.seq_num = ntohl(n);
    memcpy(&n, b + 16, 4); h.payload_len = ntohl(n);
}

// header checks, before making room
inline int check_header(const Header& h) {
    if (h.magic != MAGIC) return FRAME_BAD_MAGIC;
    if (h.version != VERSION) return FRAME_BAD_VERSION;
    if (h.msg_type < REQUEST || h.msg_type > ERROR_MSG) return FRAME_BAD_TYPE;
    if (h.payload_len > MAX_PAYLOAD) return FRAME_TOO_BIG;
    return FRAME_OK;
}

// header + payload as one string
inline string encode_frame(Header h, const string& payload) {
    h.payload_len = payload.size();
    char b[HEADER_SIZE];
    write_header(b, h);
    string out(b, HEADER_SIZE);
    out += payload;
    return out;
}

// sends header + payload in one go
inline bool send_frame(int fd, Header h, const string& payload) {
    string out = encode_frame(h, payload);
    return send_all(fd, out.data(), out.size()) >= 0;
}

// reads one frame, blocking (client side)
inline int recv_frame(int fd, Header& h, string& payload) {
    char b[HEADER_SIZE];
    if (recv_all(fd, b, HEADER_SIZE) <= 0) return FRAME_CLOSED;
    read_header(b, h);
    int r = check_header(h);
    if (r != FRAME_OK) return r;

    payload.resize(h.payload_len);
    if (h.payload_len > 0 && recv_all(fd, &payload[0], h.payload_len) <= 0) return FRAME_CLOSED;
    return FRAME_OK;
}

// cuts one frame out of a byte buffer (server side)
// 1 = got one, 0 = need more bytes, negative = bad frame
inline int take_frame(string& buf, string& frame) {
    if (buf.size() < HEADER_SIZE) return 0;
    Header h;
    read_header(buf.data(), h);
    int r = check_header(h);
    if (r != FRAME_OK) return -r;
    if (buf.size() < HEADER_SIZE + (size_t)h.payload_len) return 0;
    frame.assign(buf, 0, HEADER_SIZE + h.payload_len);
    buf.erase(0, HEADER_SIZE + h.payload_len);
    return 1;
}
