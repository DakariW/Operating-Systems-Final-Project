#include "scheduler.h"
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

// fake client, next message is proc
SessionPtr make_session(int id, int proc) {
    SessionPtr s = make_shared<Session>();
    s->userId = id;
    Header header;
    header.proc_id = proc;
    s->inbox.push_back({Incoming::MESSAGE, encode_frame(header, "")});
    return s;
}

int main() {
    Scheduler scheduler;

    scheduler.add(make_session(1, LOGIN));
    scheduler.add(make_session(2, SEND_MESSAGE));
    scheduler.add(make_session(3, JOIN_GROUP));
    int a = scheduler.next()->userId;
    int b = scheduler.next()->userId;
    int c = scheduler.next()->userId;
    check(a == 3 && b == 2 && c == 1, "SJF: join, then send, then login");

    scheduler.add(make_session(4, ASK_BOT));
    scheduler.add(make_session(5, LIST_GROUPS));
    check(scheduler.next()->userId == 5, "high queue goes before the low queue");
    check(scheduler.next()->userId == 4, "low queue runs when high is empty");

    scheduler.add(make_session(6, ASK_BOT));
    scheduler.add(make_session(7, ASK_BOT));
    scheduler.add(make_session(8, LIST_GROUPS));
    a = scheduler.next()->userId;
    b = scheduler.next()->userId;
    c = scheduler.next()->userId;
    check(a == 8 && b == 6 && c == 7, "low queue is first come first served");

    scheduler.add(make_session(9, ASK_BOT));
    for (int i = 0; i < 10; i++) scheduler.add(make_session(100 + i, LIST_GROUPS));
    int ran_before_bot = 0;
    while (scheduler.next()->userId != 9) ran_before_bot++;
    check(ran_before_bot == AGE_LIMIT, "aging: bot job goes after 5 high jobs, not after all 10");
    while (!scheduler.empty()) scheduler.next();

    Scheduler fresh;
    SessionPtr flooder = make_session(10, LIST_GROUPS);
    for (int i = 0; i < RATE_LIMIT; i++) {
        fresh.add(flooder);
        fresh.next();
    }
    fresh.add(flooder);  // 11th request this second
    fresh.add(make_session(11, LIST_GROUPS));
    a = fresh.next()->userId;
    b = fresh.next()->userId;
    check(a == 11 && b == 10, "rate limit: 11th request in a second waits in the low queue");

    cout << passed << " passed, " << failed << " failed" << endl;
    return 0;
}
