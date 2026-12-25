#!/bin/bash
# Stops the load balancer with SIGINT so it prints the per-backend summary.
cd "$(dirname "$0")"
if [ -f pids/lb.pid ]; then
    PID=$(cat pids/lb.pid)
    kill -INT "$PID" 2>/dev/null
    for t in $(seq 1 100); do
        if ! kill -0 "$PID" 2>/dev/null; then
            break
        fi
        sleep 0.1
    done
    rm -f pids/lb.pid
fi
echo "lb stopped"
