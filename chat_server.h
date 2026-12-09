#pragma once
#include <iostream>
#include <map>
#include <set>
#include <mutex>
#include <atomic>
#include <ctime>
#include <cstdlib>
#include "rpc.h"
#include "chat_state.h"
#include "security.h"
#include "logger.h"
#include "vertex.h"
#include "bench.h"

using namespace std;

// a logged in user's token and seq
struct Login {
    string token;
    uint32_t role = 0;
    uint32_t last_seq = 0;
    time_t expires = 0;  // when the token stops working
};
inline mutex logins_mutex;
inline map<int, Login> logins;

// saved replies for retries
inline mutex dedup_mtx;
inline map<int, map<uint32_t, pair<time_t, string>>> done;
inline atomic<uint32_t> next_msg{1};
inline mutex rpc_log_mtx;

typedef string (*Handler)(ChatState&, const SessionPtr&, Reader&);

inline void rpc_log(const string& s) {
    lock_guard<mutex> lk(rpc_log_mtx);
    cout << s << endl;
    send_log(s);  // also send to the log service
}

// group id -> name -> role
inline mutex roles_mutex;
inline map<int, map<string, uint32_t>> group_roles;

// a user's role, member if not set
inline uint32_t role_in(int gid, const string& name) {
    lock_guard<mutex> lk(roles_mutex);
    auto g = group_roles.find(gid);
    if (g == group_roles.end() || !g->second.count(name)) return MEMBER;
    return g->second[name];
}

// every group handler calls this
inline bool authorize(const SessionPtr& s, int gid, uint32_t perm) {
    if ((role_in(gid, s->name) & perm) == perm) return true;
    rpc_log("SECURITY: " + s->name + " lacks permission " + to_string(perm) + " in #" + to_string(gid));
    return false;
}

// his functions return "" or an error
inline void check(const string& err) {
    if (!err.empty()) throw runtime_error(err);
}

inline string now_text() {
    char buf[32];
    time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(buf, sizeof(buf), "%m/%d/%y %-I:%M %p", &tmv);
    return buf;
}

// proc 1, checks the password
inline string do_login(ChatState& chat, const SessionPtr& s, Reader& r) {
    string name = r.getString();
    string password = r.getString();
    if (name == "bot") throw runtime_error("The name bot is taken.");  // saved for the bot
    Login login;
    string err = login_user(name, password, login.role);
    if (err != "") {
        rpc_log("SECURITY: failed login for " + name + ": " + err);
        throw runtime_error(err);
    }
    if (name != s->name) check(chat.set_name(s, name));
    login.token = new_token();
    login.expires = time(0) + TOKEN_SECONDS;
    {
        lock_guard<mutex> lk(logins_mutex);
        logins[s->userId] = login;
    }
    Writer w;
    w.putU32(s->userId);
    w.putString(login.token);
    w.putU32(login.role);
    return w.buf;
}

// proc 2
inline string do_list(ChatState& chat, const SessionPtr&, Reader&) {
    vector<GroupInfo> v = chat.list_groups();
    Writer w;
    w.putU32(v.size());
    for (auto& g : v) {
        w.putU32(g.id);
        w.putString(g.name);
        w.putU32(g.members);
    }
    return w.buf;
}

// proc 3, his create also joins it
inline string do_create(ChatState& chat, const SessionPtr& s, Reader& r) {
    string name = r.getString();
    check(chat.create_group(s, name));
    int gid = chat.find_group(name);
    {
        lock_guard<mutex> lk(roles_mutex);
        group_roles[gid][s->name] = OWNER;  // maker owns it
    }
    Writer w;
    w.putU32(gid);
    return w.buf;
}

// proc 4, history comes as pushes
inline string do_join(ChatState& chat, const SessionPtr& s, Reader& r) {
    int gid = r.getU32();
    if (!authorize(s, gid, PERM_READ)) throw runtime_error("You're banned from #" + to_string(gid) + ".");
    check(chat.join_group(s, gid));
    Writer w;
    w.putVector({});
    return w.buf;
}

// proc 5
inline string do_send(ChatState& chat, const SessionPtr& s, Reader& r) {
    int gid = r.getU32();
    string text = r.getString();
    if (!authorize(s, gid, PERM_WRITE)) throw runtime_error("You can't post in #" + to_string(gid) + ".");
    if (!s->groups.count(gid)) throw runtime_error("You're not in #" + to_string(gid) + ". Use /join first.");
    s->currentGroup = gid;  // his send uses the current group
    check(chat.send_message(s, text));
    rpc_log("Message from user " + to_string(s->userId) + " in #" + to_string(gid) + ": " + text);
    Writer w;
    w.putU32(next_msg++);
    w.putString(now_text());
    return w.buf;
}

// proc 6
inline string do_leave(ChatState& chat, const SessionPtr& s, Reader& r) {
    int gid = r.getU32();
    check(chat.leave_group(s, gid));
    Writer w;
    w.putString("left");
    return w.buf;
}

// proc 7, queues a bot job
inline string do_askbot(ChatState& chat, const SessionPtr& s, Reader& r) {
    int gid = r.getU32();
    string mode = r.getString();
    string text = r.getString();
    if (!authorize(s, gid, PERM_WRITE)) throw runtime_error("You can't use the bot in #" + to_string(gid) + ".");
    if (!s->groups.count(gid)) throw runtime_error("You're not in #" + to_string(gid) + ".");  // only your groups
    BotJob job = {&chat, gid, text, mode == "summarize"};
    if (job.summarize) job.prompt = chat_history(gid);
    if (job.prompt == "") throw runtime_error(job.summarize ? "No messages to summarize yet." : "Usage: @bot <question>");
    if (!bot_add(job)) {  // bot line is full
        rpc_log("BOT: queue full, sent BUSY to user " + to_string(s->userId));
        throw runtime_error("BUSY: the bot has too many questions. Try again soon.");
    }
    rpc_log("BOT: user " + to_string(s->userId) + " used " + mode + " in #" + to_string(gid));
    Writer w;
    w.putU32(next_msg++);
    return w.buf;
}

// proc 8, counters for the benchmarks
inline string do_stats(ChatState&, const SessionPtr&, Reader&) {
    Writer w;
    w.putString(counters_text());
    return w.buf;
}

// proc 9, owner or moderator sets a role
inline string do_setrole(ChatState& chat, const SessionPtr& s, Reader& r) {
    int gid = r.getU32();
    string name = r.getString();
    string word = r.getString();
    uint32_t role;
    if (word == "moderator") role = MODERATOR;
    else if (word == "member") role = MEMBER;
    else if (word == "muted") role = MUTED;
    else if (word == "banned") role = BANNED;
    else throw runtime_error("Roles: moderator, member, muted, banned");

    if (chat.find_group(to_string(gid)) == 0) throw runtime_error("No group #" + to_string(gid) + ".");
    uint32_t need = role == MODERATOR ? PERM_ADMIN : PERM_KICK;  // only the owner makes moderators
    if (!authorize(s, gid, need)) throw runtime_error("You can't change roles in #" + to_string(gid) + ".");
    uint32_t old = role_in(gid, name);
    if (old & PERM_ADMIN) throw runtime_error("The owner can't be changed.");
    if ((old & PERM_KICK) && !authorize(s, gid, PERM_ADMIN)) throw runtime_error("Only the owner can change a moderator.");
    {
        lock_guard<mutex> lk(roles_mutex);
        group_roles[gid][name] = role;
    }
    rpc_log("ROLE: " + s->name + " made " + name + " " + word + " in #" + to_string(gid));
    Writer w;
    w.putString(name + " is now " + word + " in #" + to_string(gid) + ".");
    return w.buf;
}

// proc_id -> handler + needed permission
struct Proc {
    Handler run;
    uint32_t need;
};
inline map<int, Proc> table = {
    {LOGIN, {do_login, 0}},
    {LIST_GROUPS, {do_list, CAN_CHAT}},
    {CREATE_GROUP, {do_create, CAN_CREATE}},
    {JOIN_GROUP, {do_join, CAN_CHAT}},
    {SEND_MESSAGE, {do_send, CAN_CHAT}},
    {LEAVE_GROUP, {do_leave, CAN_CHAT}},
    {ASK_BOT, {do_askbot, CAN_BOT}},
    {STATS, {do_stats, 0}},
    {SET_ROLE, {do_setrole, CAN_CHAT}},
};

// not safe to run twice
inline bool run_once(int proc) {
    return proc == LOGIN || proc == CREATE_GROUP || proc == SEND_MESSAGE || proc == ASK_BOT;
}

// keeps a reply for retries, 60 s, 256 per user
inline void save_reply(int user, uint32_t id, const string& reply) {
    lock_guard<mutex> lk(dedup_mtx);
    time_t now = time(nullptr);
    done[user][id] = {now, reply};
    for (auto u = done.begin(); u != done.end();) {
        for (auto it = u->second.begin(); it != u->second.end();) {
            if (now - it->second.first > 60) it = u->second.erase(it);
            else ++it;
        }
        if (u->second.empty()) u = done.erase(u);
        else ++u;
    }
    while (done[user].size() > 256) done[user].erase(done[user].begin());
}

// logs it and sends an error
inline string deny(const SessionPtr& s, const Header& h, const string& why) {
    rpc_log("SECURITY: refused proc " + to_string(h.proc_id) + " from user " + to_string(s->userId) + ": " + why);
    Header out;
    out.msg_type = ERROR_MSG;
    out.request_id = h.request_id;
    out.proc_id = h.proc_id;
    Writer w;
    w.putString(why);
    return encode_frame(out, w.buf);
}

// runs one request, returns the reply bytes
inline string rpc_dispatch(ChatState& chat, const SessionPtr& s, const string& frame) {
    static int drop_proc = getenv("RPC_DROP_PROC") ? atoi(getenv("RPC_DROP_PROC")) : 0;  // test only
    static bool use_dedup = getenv("RPC_NODEDUP") == nullptr;
    static atomic<bool> dropped{false};

    Header h;
    read_header(frame.data(), h);
    if (h.msg_type != REQUEST) return "";
    rpc_log("RPC proc " + to_string(h.proc_id) + ", request " + to_string(h.request_id) + ", user " + to_string(s->userId));

    // logged in: needs good hmac and seq
    Login login;
    bool logged_in;
    {
        lock_guard<mutex> lk(logins_mutex);
        logged_in = logins.count(s->userId);
        if (logged_in) login = logins[s->userId];
    }
    string payload;
    if (logged_in && time(0) > login.expires) {  // token ran out
        {
            lock_guard<mutex> lk(logins_mutex);
            logins.erase(s->userId);
        }
        return deny(s, h, "Session expired. Log in again.");
    }
    if (logged_in) {
        if (!check_frame(frame, login.token, h, payload)) return deny(s, h, "Bad or missing HMAC.");
        if (h.seq_num <= login.last_seq) return deny(s, h, "Replayed message.");
        lock_guard<mutex> lk(logins_mutex);
        logins[s->userId].last_seq = h.seq_num;
    } else {
        if (h.proc_id != LOGIN) return deny(s, h, "Log in first: /login <name> <password>");
        payload = frame.substr(HEADER_SIZE);
    }
    set<int> groups = s->groups;
    for (int gid : groups)
        if (!authorize(s, gid, PERM_READ)) chat.leave_group(s, gid);  // banned while online

    // a retry we already answered
    if (use_dedup && run_once(h.proc_id)) {
        lock_guard<mutex> lk(dedup_mtx);
        auto u = done.find(s->userId);
        if (u != done.end() && u->second.count(h.request_id)) {
            rpc_log("  dedup hit, sending saved reply");
            return u->second[h.request_id].second;
        }
    }

    Header out;
    out.request_id = h.request_id;
    out.proc_id = h.proc_id;
    string reply;
    out.msg_type = RESPONSE;

    auto it = table.find(h.proc_id);
    if (it == table.end()) {
        out.msg_type = ERROR_MSG;
        Writer w;
        w.putString("unknown proc_id " + to_string(h.proc_id));
        reply = w.buf;
    } else if ((login.role & it->second.need) != it->second.need) {  // missing permission
        return deny(s, h, "Permission denied.");
    } else {
        try {
            Reader rd(payload);
            reply = it->second.run(chat, s, rd);
        } catch (exception& e) {
            out.msg_type = ERROR_MSG;
            Writer w;
            w.putString(e.what());
            reply = w.buf;
        }
    }

    string bytes = encode_frame(out, reply);
    if (use_dedup && run_once(h.proc_id) && out.msg_type == RESPONSE) save_reply(s->userId, h.request_id, bytes);

    if (h.proc_id == drop_proc && !dropped.exchange(true)) {
        rpc_log("  dropping this reply on purpose");
        return "";
    }
    return bytes;
}
