#pragma once
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>

#define LOG_SOCKET "/tmp/chat_log.sock"

inline int log_fd = -1;

// sends a line to the log service
inline void send_log(std::string line) {
    if (log_fd < 0) log_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, LOG_SOCKET);
    sendto(log_fd, line.data(), line.size(), MSG_DONTWAIT, (sockaddr*)&addr, sizeof(addr));  // never waits
}
