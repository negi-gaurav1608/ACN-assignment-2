#!/bin/bash
# Stops all four backends with SIGINT so each one drains and writes its metrics CSV.
cd "$(dirname "$0")"
for i in 1 2 3 4; do
    if [ -f pids/backend$i.pid ]; then
        PID=$(cat pids/backend$i.pid)
        kill -INT "$PID" 2>/dev/null
        # wait until the process has really exited (CSV written)
        for t in $(seq 1 100); do
            if ! kill -0 "$PID" 2>/dev/null; then
                break
            fi
            sleep 0.1
        done
        rm -f pids/backend$i.pid
    fi
done
echo "backends stopped"
