#include "security.h"
#include <sodium.h>
#include <openssl/rand.h>
#include <openssl/hmac.h>
#include <openssl/crypto.h>
#include <sys/stat.h>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
using namespace std;

string users_file = "users.txt";

struct User {
    string hash;
    uint32_t role = 0;
    int fails = 0;
    time_t locked_until = 0;
};

mutex users_mutex;
map<string, User> users;

// bitmask into bools
Permissions to_permissions(uint32_t role) {
    Permissions perms;
    perms.chat = role & CAN_CHAT;
    perms.create = role & CAN_CREATE;
    perms.bot = role & CAN_BOT;
    perms.admin = role & ADMIN;
    return perms;
}

// argon2id hash of the password
string hash_password(string password) {
    if (sodium_init() < 0) return "";
    char hash[crypto_pwhash_argon2id_STRBYTES];
    unsigned long long rounds = crypto_pwhash_argon2id_OPSLIMIT_INTERACTIVE;
    size_t memory = crypto_pwhash_argon2id_MEMLIMIT_INTERACTIVE;
    if (crypto_pwhash_argon2id_str(hash, password.c_str(), password.size(), rounds, memory) != 0) return "";
    return hash;
}

// true if password matches hash
bool check_password(string password, string hash) {
    if (sodium_init() < 0) return false;
    return crypto_pwhash_argon2id_str_verify(hash.c_str(), password.c_str(), password.size()) == 0;
}

// 32 random bytes for the token
string new_token() {
    unsigned char bytes[TOKEN_SIZE];
    RAND_bytes(bytes, TOKEN_SIZE);
    return string((char*)bytes, TOKEN_SIZE);
}

// hmac of the data, token is key
string make_mac(string token, string data) {
    unsigned char mac[MAC_SIZE];
    HMAC(EVP_sha256(), token.data(), token.size(), (unsigned char*)data.data(), data.size(), mac, nullptr);
    return string((char*)mac, MAC_SIZE);
}

// checks the mac, always same speed
bool check_mac(string token, string data, string mac) {
    if (mac.size() != MAC_SIZE) return false;
    return CRYPTO_memcmp(make_mac(token, data).data(), mac.data(), MAC_SIZE) == 0;
}

// header + payload + hmac
string sign_frame(Header header, string payload, string token) {
    header.flags = FLAG_MAC;
    header.payload_len = payload.size() + MAC_SIZE;
    char bytes[HEADER_SIZE];
    write_header(bytes, header);
    string data = string(bytes, HEADER_SIZE) + payload;
    return data + make_mac(token, data);
}

// checks hmac, gives back the payload
bool check_frame(string frame, string token, Header& header, string& payload) {
    read_header(frame.data(), header);
    if (header.flags != FLAG_MAC || header.payload_len < MAC_SIZE) return false;
    string data = frame.substr(0, frame.size() - MAC_SIZE);
    string mac = frame.substr(frame.size() - MAC_SIZE);
    if (!check_mac(token, data, mac)) return false;
    payload = data.substr(HEADER_SIZE);
    return true;
}

// letters, numbers, _ and - only
bool valid_name(string name) {
	
    if (name.size() < 1 || name.size() > 16) return false;
    for (char c : name) {
        if (c >= 'a' && c <= 'z') continue;
        if (c >= 'A' && c <= 'Z') continue;
        if (c >= '0' && c <= '9') continue;
        if (c == '_' || c == '-') continue;
        return false;
    }
    return true;
}

// reads users.txt (name role hash)
void load_users() {
	
    ifstream file(users_file);
	
    string name, hash;
	
    uint32_t role;
	
    while (file >> name >> role >> hash) {
        users[name].hash = hash;
        users[name].role = role;
    }
}

// adds a user, only owner can read
void save_user(string name) {
	
    ofstream file(users_file, ios::app);
	
    file << name << " " << users[name].role << " " << users[name].hash << "\n";
	
    file.close();
	
    chmod(users_file.c_str(), 0600);
}

// first login makes the account
string login_user(string name, string password, uint32_t& role) {
	
    lock_guard<mutex> lock(users_mutex);
	
    if (users.empty()) load_users();
    if (!valid_name(name)) return "Names are 1-16 letters, numbers, _ or -.";

    User& user = users[name];
	
    if (user.locked_until > time(0)) return "Too many wrong passwords. Try again later.";

    if (user.hash == "") {
        user.hash = hash_password(password);
        user.role = ROLE_USER;
        save_user(name);
    } else if (!check_password(password, user.hash)) {  // 3 wrong tries locks it
        user.fails++;
        if (user.fails < MAX_TRIES) return "Wrong password.";
        user.fails = 0;
        user.locked_until = time(0) + LOCK_SECONDS;
        return "Wrong password. Locked for 30 s.";
    }
    user.fails = 0;
    role = user.role;
    return "";
}

// tls settings for the server
SSL_CTX* tls_server(string cert_file, string key_file) {
    SSL_CTX* settings = SSL_CTX_new(TLS_server_method());
    SSL_CTX_set_num_tickets(settings, 0);
    SSL_CTX_set_mode(settings, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    SSL_CTX_set_options(settings, SSL_OP_IGNORE_UNEXPECTED_EOF);
    if (SSL_CTX_use_certificate_file(settings, cert_file.c_str(), SSL_FILETYPE_PEM) != 1) return nullptr;
    if (SSL_CTX_use_PrivateKey_file(settings, key_file.c_str(), SSL_FILETYPE_PEM) != 1) return nullptr;
    return settings;
}

// tls settings for the client
SSL_CTX* tls_client() {
    SSL_CTX* settings = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_mode(settings, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    return settings;
}
