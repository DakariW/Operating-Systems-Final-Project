#!/bin/bash
BUILD=${1:-build}

run() {
    mode=$1
    if [ "$mode" = "nodedup" ]; then
        RPC_DROP_PROC=5 RPC_NODEDUP=1 $BUILD/chat_server 9300 > server_$mode.log 2>&1 &
    else
        RPC_DROP_PROC=5 $BUILD/chat_server 9300 > server_$mode.log 2>&1 &
    fi
    S=$!
    sleep 0.5
    ( sleep 0.2; echo "/login watcher pass1234"; sleep 6 ) | $BUILD/chat_client localhost 9300 > watcher_$mode.out 2>&1 &
    W=$!
    ( sleep 0.2; echo "/login sender pass1234"; sleep 1.2; echo "dup-check"; sleep 5 ) | $BUILD/chat_client localhost 9300 > sender_$mode.out 2>&1
    wait $W
    kill -INT $S
    wait $S 2>/dev/null
    count=$(grep -c "dup-check" watcher_$mode.out)
    echo "$mode: watcher saw the message $count time(s)"
}

run dedup
run nodedup

if [ "$(grep -c dup-check watcher_dedup.out)" = "1" ] && grep -q "retrying" sender_dedup.out && grep -q "dedup hit" server_dedup.log; then
    echo "PASS: retry happened and the message was posted once"
else
    echo "FAIL"
fi
