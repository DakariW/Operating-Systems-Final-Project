#include <iostream>
#include <fstream>
#include <string>
#include <ctime>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include "logger.h"
using namespace std;

int main() {
    if (getuid() == 0) {
        cout << "Don't run the log service as root." << endl;
        return 1;
    }
    umask(077);  // only this user can read them

    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, LOG_SOCKET);
    unlink(LOG_SOCKET);
    if (bind(fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }

    ofstream file("chat.log", ios::app);
    cout << "Log service listening on " << LOG_SOCKET << ", writing to chat.log" << endl;

    char line[2048];
    while (true) {
        int n = recv(fd, line, sizeof(line) - 1, 0);
        if (n <= 0) continue;
        line[n] = '\0';

        time_t now = time(0);
        char when[32];
        strftime(when, sizeof(when), "%m/%d/%y %I:%M:%S %p", localtime(&now));
        file << "[" << when << "] " << line << endl;
    }
}
