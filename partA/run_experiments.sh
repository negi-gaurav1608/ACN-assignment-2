#!/bin/bash
set -e
mkdir -p results

run_one() {
    local sched=$1 threads=$2 quantum=$3 label=$4
    echo "=== Running $label ==="
    pkill -9 server 2>/dev/null || true; 
    sleep 1

    # Patch server_threads in config for curr run
    python3 -c "
import json
c = json.load(open('config.json'))
c['server']['server_threads'] = $threads
json.dump(c, open('config_tmp.json','w'), indent=2)
"

    QARG=""
    [ "$quantum" != "0" ] && QARG="--quantum $quantum"

    ./server --sched $sched --file ./data $QARG --config config_tmp.json \
        --metrics-out results/${label}.csv > results/${label}.log 2>&1 &
    SPID=$!
    sleep 1

    ./client load ./workload --requests 1000 --config config_tmp.json >> results/${label}.log 2>&1

    kill -INT $SPID || true
    wait $SPID 2>/dev/null || true
    sleep 1
}

Q=4096   

run_one fcfs 4 0 fcfs_ref
run_one sjf  4 0 sjf_ref
run_one rr   4 $Q rr_ref
run_one drr  4 $Q drr_ref
run_one fcfs 1 0 fcfs_1thread
run_one rr   1 $Q rr_1thread

echo "All runs complete. CSVs in results/"