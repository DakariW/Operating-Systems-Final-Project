#!/bin/bash
BUILD=${1:-build}
PORT=9950
PASSED=0
FAILED=0
mkdir -p results

# prints PASS or FAIL
check() {
    if [ "$1" = "yes" ]; then
        echo "PASS  $2"
        PASSED=$((PASSED + 1))
    else
        echo "FAIL  $2"
        FAILED=$((FAILED + 1))
    fi
}

start_server() {
    env $2 $BUILD/chat_server $PORT 4 --mock-llm > results/fault_$1.log 2>&1 &
    S=$!
    sleep 2
}

stop_server() {
    kill -INT $S
    wait $S
    PORT=$((PORT + 1))
}

# yes if the file has the text
has() {
    if grep -q "$1" "$2"; then echo yes; else echo no; fi
}

start_server stress
$BUILD/bench stress 127.0.0.1 $PORT 30 15 > results/fault_clients.log 2>&1
check $(has "PASS" results/fault_clients.log) "30 clients, random joins and messages, 15 s: every request answered"
$BUILD/bench cut 127.0.0.1 $PORT 5 > results/fault_cut.log 2>&1
check $(has "PASS" results/fault_cut.log) "5 clients cut off mid-message: server still works"
stop_server
check $(has "Server stopped cleanly" results/fault_stress.log) "server shut down cleanly after all that"

bash tests/test_rpc_retry.sh $BUILD > results/fault_retry.log 2>&1
check $(has "PASS" results/fault_retry.log) "dropped replies: retried, posted once"

start_server timeout MOCK_LLM_DELAY=31000
$BUILD/bench bot 127.0.0.1 $PORT 1 > results/fault_bot.log 2>&1 &
B=$!
sleep 1
$BUILD/bench load 127.0.0.1 $PORT 1 20 > results/fault_chat.log 2>&1  # chat while the bot hangs
check $(has "csv,.*,0$" results/fault_chat.log) "chat works while Vertex AI hangs"
wait $B
stop_server
check $(has "timed out" results/fault_timeout.log) "Vertex AI timeout: bot says unavailable"

reports=$(cat results/fault_*.log server_*.log 2>/dev/null | grep -c "WARNING: ThreadSanitizer\|ERROR: AddressSanitizer\|ERROR: LeakSanitizer")
if [ $reports = 0 ]; then check yes "no sanitizer reports"; else check no "sanitizer reports: $reports (see results/fault_*.log)"; fi

echo "$PASSED passed, $FAILED failed"
