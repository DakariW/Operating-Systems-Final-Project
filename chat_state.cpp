#include "chat_state.h"
#include "cache.h"

#include <cctype>
#include <ctime>

// like 11/22/26 7:05 PM. localtime_r because plain localtime() shares one static
// buffer between threads and isn't safe with a worker pool.
static std::string timestamp() {
    char buf[32];
    time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(buf, sizeof(buf), "%m/%d/%y %-I:%M %p", &tmv);
    return buf;
}

// names: 1-16 chars, start with a letter, then letters/digits/_/-
static bool valid_name(const std::string& n) {
    if (n.empty() || n.size() > 16) return false;
    if (!isalpha((unsigned char)n[0])) return false;
    for (char c : n)
        if (!isalnum((unsigned char)c) && c != '_' && c != '-') return false;
    return true;
}

// "user" followed only by digits is reserved for default names
static bool looks_like_default(const std::string& n) {
    if (n.size() <= 4 || n.compare(0, 4, "user") != 0) return false;
    for (size_t i = 4; i < n.size(); i++)
        if (!isdigit((unsigned char)n[i])) return false;
    return true;
}

// turns control characters (newlines, escape codes) into spaces and trims
static std::string clean_text(const std::string& in) {
    std::string out = in;
    for (char& c : out)
        if ((unsigned char)c < 0x20 || c == 0x7f) c = ' ';
    size_t a = out.find_first_not_of(' ');
    if (a == std::string::npos) return "";
    size_t b = out.find_last_not_of(' ');
    return out.substr(a, b - a + 1);
}

static std::string group_label(const Group& g) {
    return "#" + std::to_string(g.id) + " " + g.name;
}

ChatState::ChatState(Deliver deliver) : deliver_(std::move(deliver)) {
    auto g = std::make_shared<Group>();
    g->id = next_group_id_++;
    g->name = "general";
    groups_[g->id] = g;
}

std::shared_ptr<Group> ChatState::get_group(int gid) const {
    std::shared_lock<std::shared_mutex> lk(groups_mtx_);
    auto it = groups_.find(gid);
    return it == groups_.end() ? nullptr : it->second;
}

// caller must hold g.mtx (shared or unique)
std::vector<SessionPtr> ChatState::live_members(const Group& g, int exceptUser) {
    std::vector<SessionPtr> out;
    for (auto& m : g.members) {
        if (m.first == exceptUser) continue;
        if (auto s = m.second.lock())
            if (!s->closed) out.push_back(s);
    }
    return out;
}

std::string ChatState::label(int gid) const {
    auto g = get_group(gid);
    return g ? group_label(*g) : "(none)";
}

void ChatState::connect(const SessionPtr& s) {
    {
        std::unique_lock<std::shared_mutex> lk(sessions_mtx_);
        s->name = "user" + std::to_string(s->userId);
        sessions_[s->userId] = s;
    }
    deliver_(s, "* Welcome! You are " + s->name + " (id " + std::to_string(s->userId) +
                "). Type /help for commands.");
    join_group(s, GENERAL_GROUP);
}

void ChatState::disconnect(const SessionPtr& s) {
    for (int gid : s->groups) {
        auto g = get_group(gid);
        if (!g) continue;
        std::unique_lock<std::shared_mutex> lk(g->mtx);
        g->members.erase(s->userId);
        for (auto& m : live_members(*g, s->userId))
            deliver_(m, "* " + s->name + " left " + group_label(*g) + " (disconnected)");
    }
    s->groups.clear();
    s->currentGroup = 0;

    std::unique_lock<std::shared_mutex> lk(sessions_mtx_);
    sessions_.erase(s->userId);
}

std::string ChatState::set_name(const SessionPtr& s, const std::string& name) {
    if (!valid_name(name))
        return "Names are 1-16 characters, start with a letter, and use only letters, digits, _ or -.";
    if (looks_like_default(name)) return "Names like user123 are reserved.";
    std::string old;
    {
        std::unique_lock<std::shared_mutex> lk(sessions_mtx_);
        for (auto& e : sessions_)
            if (e.second != s && e.second->name == name) return "The name " + name + " is taken.";
        old = s->name;
        s->name = name;
    }
    deliver_(s, "* You are now " + name + ".");
    // tell the groups this user is in
    for (int gid : s->groups) {
        auto g = get_group(gid);
        if (!g) continue;
        std::shared_lock<std::shared_mutex> lk(g->mtx);
        for (auto& m : live_members(*g, s->userId))
            deliver_(m, "* " + old + " is now " + name + " in " + group_label(*g));
    }
    return "";
}

std::string ChatState::create_group(const SessionPtr& s, const std::string& name) {
    if (!valid_name(name))
        return "Group names are 1-16 characters, start with a letter, and use only letters, digits, _ or -.";
    int gid;
    {
        std::unique_lock<std::shared_mutex> lk(groups_mtx_);
        for (auto& e : groups_)
            if (e.second->name == name)
                return "A group named " + name + " already exists (#" + std::to_string(e.first) + "). Use /join.";
        auto g = std::make_shared<Group>();
        g->id = gid = next_group_id_++;
        g->name = name;
        g->ownerId = s->userId;
        groups_[gid] = g;
    }
    deliver_(s, "* Created #" + std::to_string(gid) + " " + name + ".");
    return join_group(s, gid);
}

std::string ChatState::join_group(const SessionPtr& s, int gid) {
    auto g = get_group(gid);
    if (!g) return "No group #" + std::to_string(gid) + ". Try /list.";

    // JoinGroup is idempotent: joining again just makes it the current group.
    if (s->groups.count(gid)) {
        s->currentGroup = gid;
        deliver_(s, "* You're already in " + group_label(*g) + "; it's now your current group.");
        return "";
    }

    s->groups.insert(gid);
    s->currentGroup = gid;

    // Everything below happens under the group lock so a message posted at the same
    // moment can't arrive before the history replay. deliver_ only appends to an
    // outbox (a leaf lock), it never touches the network.
    std::unique_lock<std::shared_mutex> lk(g->mtx);
    g->members[s->userId] = s;
    auto hist = history_cache.get(gid);  // history from the cache
    deliver_(s, "* Joined " + group_label(*g) + " (" + std::to_string(g->members.size()) +
                " online). Messages you type now go here.");
    if (hist.empty()) {
        deliver_(s, "* No messages in " + group_label(*g) + " yet.");
    } else {
        deliver_(s, "* Last " + std::to_string(hist.size()) + " message(s) in " + group_label(*g) + ":");
        for (auto& h : hist) deliver_(s, h);
    }
    for (auto& m : live_members(*g, s->userId))
        deliver_(m, "* " + s->name + " joined " + group_label(*g));
    return "";
}

std::string ChatState::switch_group(const SessionPtr& s, int gid) {
    if (!s->groups.count(gid))
        return "You're not in #" + std::to_string(gid) + ". Use /join first.";
    s->currentGroup = gid;
    deliver_(s, "* Now talking in " + label(gid) + ".");
    return "";
}

std::string ChatState::leave_group(const SessionPtr& s, int gid) {
    if (!s->groups.count(gid))
        return "You're not in #" + std::to_string(gid) + ".";
    auto g = get_group(gid);
    {
        std::unique_lock<std::shared_mutex> lk(g->mtx);
        g->members.erase(s->userId);
        for (auto& m : live_members(*g, s->userId))
            deliver_(m, "* " + s->name + " left " + group_label(*g));
    }
    s->groups.erase(gid);
    std::string msg = "* You left " + group_label(*g) + ".";
    if (s->currentGroup == gid) {
        s->currentGroup = s->groups.empty() ? 0 : *s->groups.begin();
        msg += s->currentGroup ? " Now talking in " + label(s->currentGroup) + "."
                               : " You're not in any group now; /join one to chat.";
    }
    deliver_(s, msg);
    return "";
}

std::string ChatState::send_message(const SessionPtr& s, const std::string& text) {
    if (!s->currentGroup) return "You're not in any group. /join one first (see /list).";
    std::string body = clean_text(text);
    if (body.empty()) return "";
    auto g = get_group(s->currentGroup);
    if (!g) return "That group no longer exists.";

    std::string line = "[" + timestamp() + "] [" + group_label(*g) + "] " +
                       s->name + "(" + std::to_string(s->userId) + "): " + body;

    // writer lock: save to history and queue for every member (sender included,
    // so they see the echo). Same lock for both = everyone sees the same order.
    std::unique_lock<std::shared_mutex> lk(g->mtx);
    history_cache.add(g->id, line);  // save to the cache
    for (auto& m : live_members(*g, 0)) deliver_(m, line);
    return "";
}

std::vector<GroupInfo> ChatState::list_groups() const {
    std::vector<GroupInfo> out;
    std::shared_lock<std::shared_mutex> tl(groups_mtx_);         // group table first
    for (auto& e : groups_) {
        std::shared_lock<std::shared_mutex> gl(e.second->mtx);   // then one group
        out.push_back({e.first, e.second->name, live_members(*e.second, 0).size()});
    }
    return out;
}

std::vector<std::string> ChatState::list_users() const {
    std::vector<std::string> out;
    std::shared_lock<std::shared_mutex> lk(sessions_mtx_);
    for (auto& e : sessions_) out.push_back(e.second->name + "(" + std::to_string(e.first) + ")");
    return out;
}

int ChatState::find_group(const std::string& idOrName) const {
    if (idOrName.empty()) return 0;
    std::string key = idOrName[0] == '#' ? idOrName.substr(1) : idOrName;
    if (key.empty()) return 0;
    bool digits = true;
    for (char c : key) if (!isdigit((unsigned char)c)) digits = false;
    std::shared_lock<std::shared_mutex> lk(groups_mtx_);
    if (digits) {
        if (key.size() > 9) return 0;
        int id = std::stoi(key);
        return groups_.count(id) ? id : 0;
    }
    for (auto& e : groups_) if (e.second->name == key) return e.first;
    return 0;
}
