#pragma once
#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <vector>

constexpr size_t HISTORY_SIZE = 10;  
constexpr int GENERAL_GROUP = 1;      // everyone starts in #1 general


template <typename T, size_t N>
class RingBuffer {
public:
    void push(T v) {
        data_[(start_ + count_) % N] = std::move(v);
        if (count_ < N) count_++;
        else start_ = (start_ + 1) % N;   // we just overwrote the oldest
    }
    std::vector<T> items() const {        // oldest -> newest
        std::vector<T> out;
        for (size_t i = 0; i < count_; i++) out.push_back(data_[(start_ + i) % N]);
        return out;
    }
    size_t size() const { return count_; }
private:
    std::array<T, N> data_;
    size_t start_ = 0, count_ = 0;
};

// One unit of work the I/O thread hands to the worker pool.
struct Incoming {
    enum Kind { CONNECT, MESSAGE, DISCONNECT } kind;
    std::string text;
};

struct Session {
    // set by the I/O thread before anyone else can see the session, then read-only
    int fd = -1;
    int userId = 0;
    std::string ip;

    // Owned by whichever worker is running this session's task. The pool never runs
    // two tasks for the same session at once, so these need no lock.
    // (name is also read by /who under the session-table lock; it is only
    //  written by its owner while holding that lock exclusively.)
    std::string name;
    int currentGroup = 0;
    std::set<int> groups;

    // I/O thread -> workers. scheduled == true means the session is already in the
    // ready queue or a worker is running it, so messages stay in order.
    std::mutex in_mtx;
    std::deque<Incoming> inbox;
    bool scheduled = false;

    // workers -> I/O thread (leaf lock)
    std::mutex out_mtx;
    std::string outbuf;

    // I/O thread only
    std::string inbuf;      // bytes read but not yet a whole message
    std::string sendbuf;    // bytes taken from outbuf but not yet sent
    bool want_write = false;
    std::atomic<bool> closed{false};
};

struct Group {
    int id = 0;
    std::string name;
    int ownerId = 0;                      // 0 = server. Used by the ACLs in Step 4.
    // readers: list/member count. writers: post, join, leave.
    mutable std::shared_mutex mtx;
    std::map<int, std::weak_ptr<Session>> members;   // userId -> session
    RingBuffer<std::string, HISTORY_SIZE> history;
};

struct GroupInfo {
    int id;
    std::string name;
    size_t members;
};

using SessionPtr = std::shared_ptr<Session>;

class ChatState {
public:
    // How the state sends text to a client. The server queues it for the I/O thread.
    using Deliver = std::function<void(const SessionPtr&, const std::string&)>;
    explicit ChatState(Deliver deliver);

    int new_user_id() { return next_user_id_++; }

    // Each of these returns "" on success, or an error message for the user.
    void connect(const SessionPtr& s);
    void disconnect(const SessionPtr& s);
    std::string set_name(const SessionPtr& s, const std::string& name);
    std::string create_group(const SessionPtr& s, const std::string& name);
    std::string join_group(const SessionPtr& s, int gid);
    std::string switch_group(const SessionPtr& s, int gid);
    std::string leave_group(const SessionPtr& s, int gid);
    std::string send_message(const SessionPtr& s, const std::string& text);

    std::vector<GroupInfo> list_groups() const;
    std::vector<std::string> list_users() const;
    int find_group(const std::string& idOrName) const;   // 0 if not found
    std::string label(int gid) const;                    // "#2 games"

private:
    std::shared_ptr<Group> get_group(int gid) const;
    static std::vector<SessionPtr> live_members(const Group& g, int exceptUser);

    Deliver deliver_;

    mutable std::shared_mutex sessions_mtx_;            // session table
    std::map<int, SessionPtr> sessions_;
    std::atomic<int> next_user_id_{101};

    mutable std::shared_mutex groups_mtx_;              // group table
    std::map<int, std::shared_ptr<Group>> groups_;      // groups are never deleted (for now)
    int next_group_id_ = GENERAL_GROUP;
};
