#include "cache.h"
#include <iostream>
#include <unistd.h>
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
    HistoryCache cache(2, 1);  // 2 groups, 1 second

    cache.add(1, "a");
    cache.add(1, "b");
    vector<string> h = cache.get(1);
    check(h.size() == 2 && h[0] == "a" && h[1] == "b", "history comes back oldest first");

    for (int i = 0; i < 12; i++) cache.add(1, "m" + to_string(i));
    h = cache.get(1);
    check(h.size() == 10 && h[0] == "m2" && h[9] == "m11", "circular buffer keeps only the last 10");

    cache.add(2, "two");
    cache.get(1);          // group 1 now most recent
    cache.add(3, "three"); // group 2 gets dropped (lru)
    check(cache.get(2).empty(), "LRU: least recently used group is dropped");
    check(!cache.get(1).empty() && !cache.get(3).empty(), "LRU: the other groups stay");

    sleep(2);
    check(cache.get(1).empty() && cache.get(3).empty(), "TTL: history unused for too long is dropped");

    cout << passed << " passed, " << failed << " failed" << endl;
    return 0;
}
