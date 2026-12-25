#!/bin/bash
# Fault injection: kill -9 backend 1 (LB index 0) while load is running, then restart it.
# Usage: ./run_b14.sh [algo] [requests] [kill_after_s] [down_for_s]
cd "$(dirname "$0")"
ALGO=${1:-rr}
REQUESTS=${2:-20000}
KILL_AFTER=${3:-3}
DOWN_FOR=${4:-5}
mkdir -p results downloads

TIMELINE=results/b14_timeline.txt
rm -f "$TIMELINE"

./start_backends.sh fcfs
./start_lb.sh "$ALGO" b14
sleep 2

(cd downloads && ../client load ../workload --requests "$REQUESTS" \
    --config ../cfg/config_client_lb.json > /dev/null 2> ../results/b14_client_err.log) &
CLIENT_PID=$!
echo "load_start $(date +%s%3N)" >> "$TIMELINE"

sleep "$KILL_AFTER"
if ! kill -0 "$CLIENT_PID" 2>/dev/null; then
    echo "WARNING: load already finished before the kill, rerun with more requests"
fi
echo "kill $(date +%s%3N)" >> "$TIMELINE"
kill -9 "$(cat pids/backend1.pid)"
echo "backend 1 killed"

sleep "$DOWN_FOR"
if ! kill -0 "$CLIENT_PID" 2>/dev/null; then
    echo "WARNING: load finished before the restart, rerun with more requests"
fi
echo "restart $(date +%s%3N)" >> "$TIMELINE"
./server --sched fcfs --file ./data/b1 --config cfg/cfg_b1.json \
    --metrics-out results/b14_backend1_restart.csv > results/b14_backend1_restart.log 2>&1 &
echo $! > pids/backend1.pid
echo "backend 1 restarted"

wait $CLIENT_PID
echo "load_end $(date +%s%3N)" >> "$TIMELINE"

./stop_lb.sh
./stop_backends.sh
for i in 2 3 4; do
    mv results/backend$i.csv results/b14_backend$i.csv
done

cat "$TIMELINE"
tail -6 results/lb_b14_stdout.log
echo "client errors: $(grep -o "Error: " results/b14_client_err.log | wc -l)"
