#pragma once
#include <algorithm>
#include <chrono>
#include <ctime>
#include <deque>
#include <map>
#include <vector>
#include "chat_server.h"
#include "bench.h"
using std::string;

#define RATE_LIMIT 10  // requests per second before demotion
#define AGE_LIMIT  5   // high jobs a low job waits

// a session waiting for a worker
struct Job {
    SessionPtr session;
    int burst;  // guessed length, for sjf
    int age;    // high jobs that ran while waiting
    std::chrono::steady_clock::time_point added;
};

// requests a client sent this second
struct Rate {
    time_t second = 0;
    int count = 0;
};

// shortest job first
inline bool compareBurst(const Job& a, const Job& b) {
    return a.burst < b.burst;
}

// guessed length of each request
inline int burst_for(int proc) {
    if (proc == LOGIN) return 5;         // password hashing is slowest
    if (proc == CREATE_GROUP) return 3;
    if (proc == SEND_MESSAGE) return 2;  // goes to the whole group
    return 1;                            // list, join, leave, connect, disconnect
}

// which rpc the session sends next
inline int next_proc(SessionPtr s) {
    std::lock_guard<std::mutex> lock(s->in_mtx);
    if (s->inbox.empty() || s->inbox.front().kind != Incoming::MESSAGE) return 0;
    Header header;
    read_header(s->inbox.front().text.data(), header);
    return header.proc_id;
}

// high queue sjf, low queue fcfs
class Scheduler {
public:
    // puts the session in a queue
    void add(SessionPtr s) {
        int proc = next_proc(s);
        Job job = {s, burst_for(proc), 0, std::chrono::steady_clock::now()};

        Rate& rate = rates[s.get()];
        if (rate.second != time(0)) {
            rate.second = time(0);
            rate.count = 0;
        }
        rate.count++;
        if (rate.count == RATE_LIMIT + 1)
            rpc_log("SCHEDULER: user " + std::to_string(s->userId) + " is sending too fast, moved to the low queue");

        if (proc == ASK_BOT || rate.count > RATE_LIMIT) {  // bot or too fast goes low
            low.push_back(job);
        } else {
            high.push_back(job);
            std::stable_sort(high.begin(), high.end(), compareBurst);
        }
    }

    bool empty() {
        return high.empty() && low.empty();
    }

    // high first, unless a low job aged
    SessionPtr next() {
        Job job;
        bool in_low = !low.empty() && (high.empty() || low.front().age >= AGE_LIMIT);
        if (in_low) {
            job = low.front();
            low.pop_front();
        } else {
            job = high.front();
            high.erase(high.begin());
            for (Job& waiting : low) waiting.age++;  // low jobs get older
        }
        long waited = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - job.added).count();
        if (in_low) {
            counters.low_jobs++;
            counters.low_wait_us += waited;
        } else {
            counters.high_jobs++;
            counters.high_wait_us += waited;
        }
        return job.session;
    }

private:
    std::vector<Job> high;
    std::deque<Job> low;
    std::map<Session*, Rate> rates;
};
