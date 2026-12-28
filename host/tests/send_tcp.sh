#!/bin/sh
# SPDX-License-Identifier: MIT
# gud-aoa-send against the app's device core, once still and once turning.
set -e
port=$((20000 + $$ % 20000))
"$1" $port &
pid=$!
sleep 0.5
"$2" --tcp $port --test
wait $pid

port=$((port + 1))
"$1" $port 700 &
pid=$!
sleep 0.5
out=$("$2" --tcp $port --watch 5)
echo "$out"
echo "$out" | grep -q "rotation 3 "
wait $pid
