#pragma once
// Framing helpers shared by the client and the server.
// Wire format for now: [4 byte length, big-endian][text]
// (Binary Protocol v2 / RPC from Steps 2-3 will replace encode_msg/take_msg.)
#include <string>
#include <cstdint>
#include <cstring>
#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#define MAX_MSG 1024

// from file transfer lab, sends every byte (blocking sockets, used by the client)
inline ssize_t send_all(int sock, const void* buffer, size_t length) {
    const char* p = (const char*)buffer;
    size_t total = 0;
    while (total < length) {
        ssize_t n = send(sock, p + total, length - total, MSG_NOSIGNAL);
        if (n < 0) return -1;
        total += n;
    }
    return total;
}

// from file transfer lab, reads every byte (blocking sockets, used by the client)
inline ssize_t recv_all(int sock, void* buffer, size_t length) {
    char* p = (char*)buffer;
    size_t total = 0;
    while (total < length) {
        ssize_t n = recv(sock, p + total, length - total, 0);
        if (n < 0) return -1;
        if (n == 0) return 0;
        total += n;
    }
    return total;
}

// sends [4 byte length][text]
inline bool send_msg(int sock, const std::string& s) {
    uint32_t n = htonl((uint32_t)s.size());
    if (send_all(sock, &n, 4) < 0) return false;
    return send_all(sock, s.data(), s.size()) >= 0;
}

// reads [4 byte length][text]
inline bool recv_msg(int sock, std::string& s) {
    uint32_t n;
    if (recv_all(sock, &n, 4) <= 0) return false;
    n = ntohl(n);
    if (n > MAX_MSG) return false;  // too big, check before reading
    s.resize(n);
    if (n == 0) return true;
    return recv_all(sock, &s[0], n) > 0;
}

// --- used by the server's non-blocking I/O thread ---

// builds [4 byte length][text] as one string so it can be queued and sent later
inline std::string encode_msg(const std::string& s) {
    uint32_t n = htonl((uint32_t)s.size());
    std::string out(4, '\0');
    memcpy(&out[0], &n, 4);
    out += s;
    return out;
}

// Pulls one whole message out of a byte buffer. TCP is a byte stream, so buf can
// hold half a message, or two and a half. Returns:
//   1  = got a message (put in out, removed from buf)
//   0  = need more bytes
//  -1  = length is over MAX_MSG (checked BEFORE we wait for or store the body)
inline int take_msg(std::string& buf, std::string& out) {
    if (buf.size() < 4) return 0;
    uint32_t n;
    memcpy(&n, buf.data(), 4);
    n = ntohl(n);
    if (n > MAX_MSG) return -1;
    if (buf.size() < 4 + (size_t)n) return 0;
    out.assign(buf, 4, n);
    buf.erase(0, 4 + n);
    return 1;
}
