#include "security.h"
#include <cstdio>
#include <iostream>
using namespace std;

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

int main() {
    string hash = hash_password("secret1");
    check(hash.find("$argon2id$") == 0, "hash is Argon2id");
    check(hash != hash_password("secret1"), "same password gives a different hash (salt)");
    check(check_password("secret1", hash), "right password passes");
    check(!check_password("secret2", hash), "wrong password fails");

    string token = new_token();
    check(token.size() == TOKEN_SIZE && token != new_token(), "token is 32 random bytes");

    string mac = make_mac(token, "hello");
    check(check_mac(token, "hello", mac), "HMAC matches");
    check(!check_mac(token, "hellO", mac), "changed message is caught");
    check(!check_mac(new_token(), "hello", mac), "wrong token is caught");

    Permissions p = to_permissions(CAN_CHAT | CAN_BOT);
    check(p.chat && !p.create && p.bot && !p.admin, "bitmask to Permissions");

    users_file = "test_users.txt";
    remove("test_users.txt");
    uint32_t role = 0;
    check(login_user("dakari", "pass1234", role) == "" && role == ROLE_USER, "first login makes the account");
    check(login_user("dakari", "pass1234", role) == "", "right password logs in");
    check(login_user("dakari", "wrong", role) == "Wrong password.", "wrong password is refused");
    check(login_user("bad name", "pass1234", role) != "", "name with a space is refused");
    login_user("dakari", "wrong", role);
    check(login_user("dakari", "wrong", role) == "Wrong password. Locked for 30 s.", "3rd wrong password locks it");
    check(login_user("dakari", "pass1234", role) != "", "locked even with the right password");
    remove("test_users.txt");

    cout << passed << " passed, " << failed << " failed" << endl;
    return 0;
}
