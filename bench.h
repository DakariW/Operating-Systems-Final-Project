#pragma once
#include <atomic>
#include <string>
using std::string;

// numbers the benchmarks read
struct Counters {
    std::atomic<long> history_hits{0};
    std::atomic<long> history_misses{0};
    std::atomic<long> history_evictions{0};
    std::atomic<long> bot_hits{0};
    std::atomic<long> bot_misses{0};
    std::atomic<long> bot_evictions{0};
    std::atomic<long> high_jobs{0};
    std::atomic<long> high_wait_us{0};  // total wait in the high queue
    std::atomic<long> low_jobs{0};
    std::atomic<long> low_wait_us{0};   // total wait in the low queue
    std::atomic<long> bot_calls{0};
    std::atomic<long> bot_ms{0};        // total time making answers
    std::atomic<long> bot_tokens{0};
    std::atomic<long> bot_retries{0};
    std::atomic<long> bot_errors{0};
};
inline Counters counters;

// all counters as name=value
inline string counters_text() {
    Counters& c = counters;
    return "history_hits=" + std::to_string(c.history_hits) +
           " history_misses=" + std::to_string(c.history_misses) +
           " history_evictions=" + std::to_string(c.history_evictions) +
           " bot_hits=" + std::to_string(c.bot_hits) +
           " bot_misses=" + std::to_string(c.bot_misses) +
           " bot_evictions=" + std::to_string(c.bot_evictions) +
           " high_jobs=" + std::to_string(c.high_jobs) +
           " high_wait_us=" + std::to_string(c.high_wait_us) +
           " low_jobs=" + std::to_string(c.low_jobs) +
           " low_wait_us=" + std::to_string(c.low_wait_us) +
           " bot_calls=" + std::to_string(c.bot_calls) +
           " bot_ms=" + std::to_string(c.bot_ms) +
           " bot_tokens=" + std::to_string(c.bot_tokens) +
           " bot_retries=" + std::to_string(c.bot_retries) +
           " bot_errors=" + std::to_string(c.bot_errors);
}
