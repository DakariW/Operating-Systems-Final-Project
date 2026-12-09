#pragma once
#include <ctime>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "chat_state.h"
#include "bench.h"
using std::string;

// one group's history (circular buffer)
struct CacheEntry {
    RingBuffer<string, HISTORY_SIZE> history;
    time_t last_used = 0;
};

// lru + ttl cache of group histories
class HistoryCache {
public:
    HistoryCache(int groups, int seconds) {
        max_groups = groups;
        max_seconds = seconds;
    }

    // saves a message
    void add(int gid, string line) {
        std::lock_guard<std::mutex> lock(cache_mutex);
        drop_expired();
        entries[gid].history.push(line);
        use(gid);
        if ((int)entries.size() > max_groups) {  // too many, drop least used
            int oldest = order.back();
            order.pop_back();
            entries.erase(oldest);
            counters.history_evictions++;
        }
    }

    // gets a group's history
    std::vector<string> get(int gid) {
        std::lock_guard<std::mutex> lock(cache_mutex);
        drop_expired();
        if (entries.count(gid) == 0) {
            counters.history_misses++;
            return {};
        }
        counters.history_hits++;
        use(gid);
        return entries[gid].history.items();
    }

private:
    int max_groups;
    int max_seconds;
    std::mutex cache_mutex;
    std::map<int, CacheEntry> entries;
    std::list<int> order;  // front = most recently used

    // moves group to the front
    void use(int gid) {
        order.remove(gid);
        order.push_front(gid);
        entries[gid].last_used = time(0);
    }

    // drops histories that got too old
    void drop_expired() {
        while (!order.empty() && time(0) - entries[order.back()].last_used > max_seconds) {
            entries.erase(order.back());
            order.pop_back();
            counters.history_evictions++;
        }
    }
};

// 8 groups, 10 minutes
inline HistoryCache history_cache(8, 600);

// one saved bot answer
struct BotAnswer {
    string text;
    int ms = 0;       // how long it took to make
    time_t made = 0;
};

// lru + ttl cache of bot answers
class BotCache {
public:
    BotCache(int answers, int seconds) {
        max_answers = answers;
        max_seconds = seconds;
    }

    // finds a saved answer
    bool get(size_t key, BotAnswer& answer) {
        std::lock_guard<std::mutex> lock(cache_mutex);
        if (entries.count(key) == 0 || time(0) - entries[key].made > max_seconds) {
            counters.bot_misses++;
            return false;
        }
        counters.bot_hits++;
        order.remove(key);
        order.push_front(key);
        answer = entries[key];
        return true;
    }

    // saves an answer
    void add(size_t key, BotAnswer answer) {
        std::lock_guard<std::mutex> lock(cache_mutex);
        answer.made = time(0);
        entries[key] = answer;
        order.remove(key);
        order.push_front(key);
        if ((int)entries.size() > max_answers) {  // too many, drop least used
            entries.erase(order.back());
            order.pop_back();
            counters.bot_evictions++;
        }
    }

private:
    int max_answers;
    int max_seconds;
    std::mutex cache_mutex;
    std::map<size_t, BotAnswer> entries;
    std::list<size_t> order;  // front = most recently used
};

// 100 answers, 10 minutes
inline BotCache bot_cache(100, 600);
