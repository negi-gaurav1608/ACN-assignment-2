#!/bin/bash
# Starts the load balancer in the background.
# Usage: ./start_lb.sh [algo] [tag]
#   ./start_lb.sh rr
#   ./start_lb.sh queue b13_queue
# Logs go to results/lb_<tag>.log and results/health_<tag>.csv (tag defaults to algo).
cd "$(dirname "$0")"
ALGO=${1:-rr}
TAG=${2:-$ALGO}
mkdir -p results pids

./lb --config config.json --algo "$ALGO" \
    --log results/lb_${TAG}.log \
    --health-log results/health_${TAG}.csv \
    > results/lb_${TAG}_stdout.log 2>&1 &
echo $! > pids/lb.pid

sleep 1
if kill -0 "$(cat pids/lb.pid)" 2>/dev/null; then
    echo "lb up (pid $(cat pids/lb.pid)) algo=$ALGO tag=$TAG"
else
    echo "lb FAILED, see results/lb_${TAG}_stdout.log"
fi
