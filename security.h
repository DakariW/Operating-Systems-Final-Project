#pragma once
#include <string>
#include <cstdint>
#include <openssl/ssl.h>
#include "protocol.h"
using namespace std;

// ACL bitmask, one bit per thing a user can do
#define CAN_CHAT   1
#define CAN_CREATE 2
#define CAN_BOT    4
#define ADMIN      8
#define ROLE_USER  (CAN_CHAT | CAN_CREATE | CAN_BOT)

// what a user can do in one group
#define PERM_READ   1
#define PERM_WRITE  2
#define PERM_INVITE 4
#define PERM_KICK   8
#define PERM_ADMIN  16

// group roles as permission sets
#define OWNER     (PERM_READ | PERM_WRITE | PERM_INVITE | PERM_KICK | PERM_ADMIN)
#define MODERATOR (PERM_READ | PERM_WRITE | PERM_INVITE | PERM_KICK)
#define MEMBER    (PERM_READ | PERM_WRITE | PERM_INVITE)
#define MUTED     PERM_READ
#define BANNED    0

#define TOKEN_SIZE   32
#define TOKEN_SECONDS 3600  // a token lasts an hour
#define MAC_SIZE     32
#define MAX_TRIES    3
#define LOCK_SECONDS 30

struct Permissions {
    bool chat;
    bool create;
    bool bot;
    bool admin;
};

extern string users_file;

Permissions to_permissions(uint32_t role);

string hash_password(string password);

bool check_password(string password, string hash);

string login_user(string name, string password, uint32_t& role);

string new_token();

string make_mac(string token, string data);

bool check_mac(string token, string data, string mac);

string sign_frame(Header header, string payload, string token);

bool check_frame(string frame, string token, Header& header, string& payload);

SSL_CTX* tls_server(string cert_file, string key_file);
SSL_CTX* tls_client();
