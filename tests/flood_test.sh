#!/bin/bash
BUILD=${1:-build}

$BUILD/chat_server 9400 > server_flood.log 2>&1 &
S=$!
sleep 0.5

# 8 clients spam as fast as they can
FLOODERS=""
for n in 1 2 3 4 5 6 7 8; do
    ( echo "/login flood$n pass1234"; for i in $(seq 1 500); do echo "spam $i"; done ) | $BUILD/chat_client 127.0.0.1 9400 > /dev/null 2>&1 &
    FLOODERS="$FLOODERS $!"
done
sleep 1

# a normal client during the flood
start=$(date +%s%N)
printf "/login normal pass1234\n/list\n" | $BUILD/chat_client 127.0.0.1 9400 > normal_flood.out 2>&1
end=$(date +%s%N)

wait $FLOODERS
kill -INT $S
wait $S

echo "normal client took $(( (end - start) / 1000000 )) ms during the flood"
echo "flooders were moved to the low queue $(grep -c 'SCHEDULER' server_flood.log) times (once per second each one kept flooding)"
if grep -q "Logged in" normal_flood.out && grep -q "general" normal_flood.out; then
    echo "PASS: normal client was served during the flood"
else
    echo "FAIL: normal client wasn't served"
fi
