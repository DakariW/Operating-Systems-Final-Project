# Secure Multi-Group Chat Server — CS375 Final Project

Gerrick Jones, Dakari White

## Build

```bash
sudo apt install g++ cmake          # Step 0 also lists libssl-dev libsodium-dev libcurl4-openssl-dev nlohmann-json3-dev
cmake -S . -B build
cmake --build build
```

Sanitizer builds (Step 4f / Step 8):

```bash
cmake -S . -B build-tsan -DSANITIZE=thread  && cmake --build build-tsan
cmake -S . -B build-asan -DSANITIZE=address && cmake --build build-asan
```

## Run

```bash
./build/chat_server 8080        # optional 2nd arg: number of worker threads (default 4)
./build/chat_client 127.0.0.1 8080
```

On the GCP VM: open TCP 8080 in the firewall (`allow-chat-8080`), find the VM's external IP with `curl -s ifconfig.me`, and connect clients to that IP.

Stop the server with **Ctrl+C**. It finishes in-flight tasks, sends every client a goodbye, closes all sockets and joins all threads.

### Client commands

| Command | What it does |
|---|---|
| `<text>` | send to your current group |
| `/list` | list groups (id, name, online count) |
| `/create <name>` | create a group and join it |
| `/join <id\|name>` | join a group, shows its last 10 messages |
| `/switch <id\|name>` | choose which joined group your messages go to |
| `/leave [id\|name]` | leave a group (default: current) |
| `/nick <name>` | change your display name |
| `/who` | who's online |
| `/mygroups` | groups you're in |
| `/quit` | disconnect |

Everyone starts in `#1 general`. You receive messages from **every** group you've joined. Each line shows the timestamp, group ID, sender and sender ID:

```
[11/22/26 7:05 PM] [#2 games] alice(101): anyone up for a match?
```

## Tests

```bash
tests/run_chat_test.sh build 30
```

This script starts the server and some scripted clients, then checks:
1. Three users chat across two groups. Messages from one group never show up for someone who isn't in it.
2. History buffer: someone sends 12 messages, a late joiner sees exactly the last 10 (design doc test #9).
3. Load: 30 clients send 20 messages each at the same time. A listener gets all 600, and each sender's messages arrive in order.
4. Ctrl+C makes the server shut down cleanly, and connected clients get a goodbye.

These tests pass on the normal build and under ThreadSanitizer and AddressSanitizer with no reports. Oversized length headers (e.g. 4 GB) are rejected before anything is allocated. Truncated frames just drop that connection.

## Design (Step 1)

### Thread model — route (b): epoll I/O thread + worker pool

```
                     ┌─────────────────────── chat_server process ───────────────────────┐
                     │                                                                   │
  clients ──TCP──►   │  I/O thread (1)                     ready queue       Workers (4)  │
  (many sockets)     │  epoll_wait on:                     (sessions with    ┌─────────┐  │
                     │   • listen socket → accept4()        work waiting)    │worker 1 │  │
                     │   • every client  → recv() ─► whole  ───────────────► │worker 2 │  │
                     │                      message → session inbox          │worker 3 │  │
                     │   • eventfd (wake-up) ◄────────────────────────────── │worker 4 │  │
                     │       → flush outboxes with send()    deliver():      └────┬────┘  │
                     │                                       append to outbox     │       │
                     │                                       + write eventfd      ▼       │
                     │                                                   ChatState       │
                     │  main thread: sigwait(SIGINT) → stop workers →    sessions table  │
                     │               stop I/O thread → join all          groups table    │
                     │                                                   Group{shared_mutex,│
                     │                                                   members, history}│
                     └───────────────────────────────────────────────────────────────────┘
```

- **I/O thread** owns every socket. All sockets are non-blocking. It reads bytes, cuts them into whole messages (`take_msg`, which checks the length before storing the body) and pushes them to the session's inbox. It is the only thread that calls `send()`/`recv()`/`close()` on clients, so a socket is never closed while another thread is still using it.
- **Workers** run the chat logic. They never touch the network. Output goes into `Session::outbox`, and the worker then wakes the I/O thread through an `eventfd`. A slow or stuck client therefore can't block a worker; if a client falls 1 MB behind, it gets dropped.
- **Per-session ordering:** a session is in the ready queue (or running on a worker) at most once at a time. One client's messages are handled one at a time, in order, while different clients run in parallel. After each task the session goes to the back of the queue, so a chatty client can't hog a worker.
- **Signals:** SIGINT/SIGTERM are blocked in every thread, and the main thread handles them with `sigwait()`. That way no worker gets interrupted in the middle of a task. SIGPIPE is ignored, and every send uses `MSG_NOSIGNAL`.

### Data structures (`chat_state.h`)

- `Session { fd, userId, name, currentGroup, groups, inbox, outbox }`
- `Group { id, name, ownerId, shared_mutex, members, RingBuffer<10> history }`. The history is a real fixed-size circular buffer that overwrites the oldest message.
- `ChatState` holds the session table and the group table, each with its own `std::shared_mutex`. Its methods (`connect`, `create_group`, `join_group`, `send_message`, `leave_group`, `list_groups`) are the handlers that the RPC dispatch table (Step 3) will call.

### Lock ordering rule (deadlock prevention)

**session table → group table → one group → caches → leaf locks** (per-session outbox, pending-write list, ready queue).

- Most operations hold only one of the big locks at a time. `list_groups()` is the one exception: it takes group table → each group, which follows the order.
- Under a group lock, the only other locks taken are leaf locks (queueing output). That's on purpose: it makes every member see a group's messages in the same order, and it guarantees a new member's history replay arrives before any new messages.
- No thread ever does network or disk I/O while holding a lock.
- Since every thread takes locks in the same order, a circular wait can't happen, so deadlock can't happen.
- `shared_mutex` readers: `/list` and member counts. Writers: posting, joining, leaving.

## Status / next

- [x] Step 1: multi-client, multi-group chat (epoll + worker pool + `shared_mutex`), CMake, tests
- [ ] Step 2: Binary Protocol v2. This replaces `encode_msg`/`take_msg` in `net.h`; nothing else in the I/O thread needs to change.
- [ ] Step 3: RPC layer. The dispatch table calls the `ChatState` methods; `handle_line` is the current text-command stand-in.
- [ ] Steps 4–9: see the design doc

## Secrets

`.gitignore` blocks `*.json` (Vertex AI service-account keys), `.env`, `certs/*.key`/`*.pem` (TLS private keys) and `build/`. Credentials must never be committed: once pushed they stay in git history, and a leaked key can run up charges on the GCP project.
