#!/bin/bash
# Starts the four backend servers, each with its own config and data directory.
# Usage: ./start_backends.sh [sched] [quantum]
#   ./start_backends.sh fcfs
#   ./start_backends.sh rr 4096
# Set SLOW_BACKEND=<1..4> to run that backend with server_threads=1.
cd "$(dirname "$0")"
SCHED=${1:-fcfs}
Q=${2:-0}

mkdir -p results pids cfg

# Per-backend configs, plus the client config that points at the load balancer.
python3 - <<'PY'
import json, os
c = json.load(open('config.json'))
lb = c['load_balancer']
slow = int(os.environ.get('SLOW_BACKEND', '0'))

# client config: same file, but server.ip/port are the load balancer's
cc = json.loads(json.dumps(c))
cc['server']['ip'] = lb['ip']
cc['server']['port'] = lb['port']
json.dump(cc, open('cfg/config_client_lb.json', 'w'), indent=2)

# one config per backend, server.port set to that backend's port
for i, be in enumerate(lb['backends'], 1):
    b = json.loads(json.dumps(c))
    b['server']['ip'] = be['ip']
    b['server']['port'] = be['port']
    if i == slow:
        b['server']['server_threads'] = 1
    json.dump(b, open('cfg/cfg_b%d.json' % i, 'w'), indent=2)
PY

QARG=""
if [ "$Q" != "0" ]; then
    QARG="--quantum $Q"
fi

for i in 1 2 3 4; do
    # each backend serves its own copy of the workload
    mkdir -p data/b$i
    cp workload/* data/b$i/

    ./server --sched "$SCHED" $QARG --file ./data/b$i \
        --config cfg/cfg_b$i.json --metrics-out results/backend$i.csv \
        > results/backend$i.log 2>&1 &
    echo $! > pids/backend$i.pid
done

sleep 1
for i in 1 2 3 4; do
    if kill -0 "$(cat pids/backend$i.pid)" 2>/dev/null; then
        echo "backend $i up (pid $(cat pids/backend$i.pid))"
    else
        echo "backend $i FAILED, see results/backend$i.log"
    fi
done
echo "sched=$SCHED quantum=$Q slow_backend=${SLOW_BACKEND:-none}"
