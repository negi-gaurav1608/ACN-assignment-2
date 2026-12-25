#!/bin/bash
# Uneven backends: backend 1 (LB index 0) runs with server_threads=1, the other three with 4.
# The same load is driven through the LB once for every selection algorithm.
# Usage: ./run_b13.sh [requests] [sched] [quantum]
cd "$(dirname "$0")"
REQUESTS=${1:-2000}
SCHED=${2:-fcfs}
Q=${3:-0}
mkdir -p results downloads

for ALGO in rr queue conn; do
    echo "=== uneven backends, algo=$ALGO ==="
    SLOW_BACKEND=1 ./start_backends.sh "$SCHED" "$Q"
    ./start_lb.sh "$ALGO" "b13_$ALGO"
    # let the first round of probes land before load starts
    sleep 2

    # run the client from downloads/ so GET output files do not land in the project folder
    START=$(date +%s%3N)
    (cd downloads && ../client load ../workload --requests "$REQUESTS" \
        --config ../cfg/config_client_lb.json > /dev/null 2> ../results/b13_${ALGO}_client_err.log)
    END=$(date +%s%3N)
    echo "load took $((END - START)) ms"

    ./stop_lb.sh
    ./stop_backends.sh

    # keep this run's backend CSVs before the next run overwrites them
    for i in 1 2 3 4; do
        mv results/backend$i.csv results/b13_${ALGO}_backend$i.csv
        mv results/backend$i.log results/b13_${ALGO}_backend$i.log
    done

    echo "--- summary printed by the LB ---"
    tail -6 results/lb_b13_${ALGO}_stdout.log
    echo "client errors: $(grep -o "Error: " results/b13_${ALGO}_client_err.log | wc -l)"
    echo
done
