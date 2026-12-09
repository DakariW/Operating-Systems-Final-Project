#!/bin/bash
BUILD=${1:-build}
REMOTE_IP=$2
REMOTE_PORT=${3:-8080}
PORT=9800
mkdir -p results

start_server() {
    $BUILD/chat_server $PORT $1 --mock-llm > results/server.log 2>&1 &
    S=$!
    sleep 1
}

stop_server() {
    kill -INT $S
    wait $S 2>/dev/null
    PORT=$((PORT + 1))
}

# one value from the stats line
stat() {
    echo "$STATS" | tr ' ' '\n' | grep "^$1=" | cut -d= -f2
}

# average wait in ms
avg_ms() {
    awk -v total="$1" -v jobs="$2" 'BEGIN { if (jobs + 0 == 0) print 0; else print total / jobs / 1000 }'
}

echo "workers,messages_per_sec,p50_ms,p95_ms,p99_ms,errors" > results/workers.csv
for W in 1 2 4 8; do
    start_server $W
    echo "$W,$($BUILD/bench load 127.0.0.1 $PORT 8 200 | grep csv | cut -d, -f2-)" >> results/workers.csv
    stop_server
done

echo "case,messages_per_sec,p50_ms,p95_ms,p99_ms,errors,high_wait_ms,low_wait_ms" > results/flood.csv
for F in 0 4; do
    start_server 4
    line=$($BUILD/bench load 127.0.0.1 $PORT 8 25 $F 200 | grep csv | cut -d, -f2-)
    STATS=$($BUILD/bench stats 127.0.0.1 $PORT)
    high=$(avg_ms $(stat high_wait_us) $(stat high_jobs))
    low=$(avg_ms $(stat low_wait_us) $(stat low_jobs))
    if [ $F = 0 ]; then name="no flood"; else name="bot flood"; fi
    echo "$name,$line,$high,$low" >> results/flood.csv
    stop_server
done

start_server 4
$BUILD/bench groups 127.0.0.1 $PORT 12 > /dev/null
echo "kind,question,ms" > results/bot.csv
$BUILD/bench bot 127.0.0.1 $PORT 5 | grep csv | cut -d, -f2- >> results/bot.csv
STATS=$($BUILD/bench stats 127.0.0.1 $PORT)
echo "cache,hits,misses,evictions" > results/cache.csv
echo "history,$(stat history_hits),$(stat history_misses),$(stat history_evictions)" >> results/cache.csv
echo "bot,$(stat bot_hits),$(stat bot_misses),$(stat bot_evictions)" >> results/cache.csv
stop_server

echo "way,messages_per_sec" > results/tls.csv
$BUILD/bench tls 50000 | grep csv | cut -d, -f2- >> results/tls.csv

L=""
if [ ! -S /tmp/chat_log.sock ]; then  # start the log service if needed
    $BUILD/log_service > /dev/null 2>&1 &
    L=$!
    sleep 0.5
fi
echo "path,ms" > results/latency.csv
echo "log service (local socket),$($BUILD/bench log 100000 | grep csv | cut -d, -f2 | awk '{print $1 / 1000}')" >> results/latency.csv
if [ "$L" != "" ]; then kill $L 2>/dev/null; fi
start_server 4
echo "chat rpc (same machine),$($BUILD/bench load 127.0.0.1 $PORT 1 200 | grep csv | cut -d, -f3)" >> results/latency.csv
stop_server

if [ "$REMOTE_IP" != "" ]; then
    echo "chat rpc (over the internet),$($BUILD/bench load $REMOTE_IP $REMOTE_PORT 1 100 | grep csv | cut -d, -f3)" >> results/latency.csv
    echo "kind,question,ms" > results/live_bot.csv
    $BUILD/bench bot $REMOTE_IP $REMOTE_PORT 5 | grep csv | cut -d, -f2- >> results/live_bot.csv
    $BUILD/bench stats $REMOTE_IP $REMOTE_PORT > results/live_stats.txt
fi

echo "done"
