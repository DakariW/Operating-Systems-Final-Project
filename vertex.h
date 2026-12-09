#pragma once
#include <chrono>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>
using namespace std;

class ChatState;

#define MAX_REPLY   500   // longest bot answer, in characters
#define MAX_HISTORY 2000  // most history sent to summarize
#define MAX_RETRIES 3
#define BOT_TIMEOUT 30  // seconds before giving up
#define MAX_BOT_JOBS 20  // bot line is full past this
#define BUCKET_SIZE 5     // calls allowed in a burst
#define CALLS_PER_SECOND 1

inline bool mock_llm = false;  // set by --mock-llm

// one bot request in the queue
struct BotJob {
    ChatState* chat;
    int gid;
    string prompt;   // the question, or the chat history
    bool summarize;
};

// talks to vertex ai over https
class VertexClient {
public:
    string ask(string prompt, bool summarize);  // "" if it failed
    void refresh_loop();

private:
    string token;
    shared_mutex token_mutex;  // many readers, one writer

    double bucket = BUCKET_SIZE;
    chrono::steady_clock::time_point last_fill = chrono::steady_clock::now();
    mutex bucket_mutex;

    string mock(string prompt, bool summarize);
    long http(string url, string body, vector<string> headers, string& reply);
    bool refresh();
    void wait_turn();
};

bool bot_add(BotJob job);
void bot_stop();
string chat_history(int gid);
string clean_reply(string text);
