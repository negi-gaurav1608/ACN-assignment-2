# COL724/7524 Assignment 2 — Link Scheduling and Load Balancing

A C++17 (POSIX sockets + `pthread`) multithreaded TCP file server with selectable request scheduling policies (**Part A**), fronted by a concurrent health-aware load balancer managing four independent backend instances (**Part B**).

**Team:**
- Nandan (`2026MCS2723`)
- Gaurav (`2026JCS2692`)

---

## Repository Structure

```text
.
├── partA/                       # Part A — Link Scheduling
│   ├── server.cpp               # Multithreaded file server (fcfs, sjf, rr, drr + HEALTH)
│   ├── client.cpp               # TCP client (put, get, load, health)
│   ├── config.json              # Server & client configuration
│   ├── Makefile                 # Builds server and client
│   ├── nlohmann/json.hpp        # Vendored single-header JSON parser
│   ├── make_workload.sh         # Generates workload/ test files
│   ├── run_experiments.sh       # Runs the 6 scheduling experiments
│   ├── analyze.py               # Computes waiting p50/p99, throughput, slowdown
│   ├── generate_plots.py        # Generates Part A plots
│   ├── workload/                # small, medium, large, and long-line text files
│   ├── results/                 # Metrics CSVs and server logs from all 6 runs
│   ├── fig1_waiting_time.png    # Waiting time comparison plot
│   ├── fig2_throughput.png      # Throughput comparison plot
│   ├── fig3_slowdown.png        # Normalized slowdown plot
│   ├── report.pdf               # Part A report
│   └── README.md                # Part A detailed documentation
│
└── partB/                       # Part B — Load Balancer
    ├── lb.cpp                   # Concurrent load balancer (rr, queue, conn)
    ├── server.cpp               # Part A server (updated with atomic PUT via temp file + rename)
    ├── client.cpp               # Part A client (works transparently with LB via config)
    ├── config.json              # Shared config (server + load_balancer sections)
    ├── Makefile                 # Builds server, client, and lb
    ├── nlohmann/json.hpp        # Vendored single-header JSON parser
    ├── start_backends.sh        # Starts 4 backend servers with generated per-backend configs
    ├── stop_backends.sh         # Gracefully stops all 4 backends
    ├── start_lb.sh              # Starts the load balancer
    ├── stop_lb.sh               # Gracefully stops the load balancer
    ├── make_workload.sh         # Generates workload/ test files
    ├── run_b13.sh               # Uneven-backend experiment (rr, queue, conn)
    ├── run_b14.sh               # Fault-injection experiment (kill -9 & restart backend)
    ├── analyze_b.py             # Computes Part B metrics and generates plots
    ├── workload/                # Test files (same mix as Part A)
    ├── results/                 # Request logs, health probe CSVs, and backend CSVs
    ├── b13_distribution.png     # Per-backend request distribution plot
    ├── b13_timeline.png         # Queue depth / load-balancing timeline plot
    ├── b14_timeline.png         # Fault detection & recovery timeline plot
    ├── report.pdf               # Part B report
    └── README.md                # Part B detailed documentation
```

---

## Requirements

- Linux environment with `g++` (C++17) and `pthread`
- Python 3 (with `matplotlib` for plot generation)
- No external networking or concurrency libraries (only the vendored single-header `nlohmann/json.hpp` for config parsing)

---

## Wire Protocol

Each TCP connection carries a single request. Headers are newline-delimited (`\n`) and bodies are length-prefixed:

| Request | Exchange |
|---|---|
| `GET <name>\n` | Server replies `OK <bytes>\n` followed by `<bytes>` raw bytes (or `ERR <reason>\n`). |
| `PUT <name> <bytes>\n` | Server replies `OK 0\n`, client sends `<bytes>` raw bytes, server confirms `OK 0\n` (or `ERR <reason>\n`). |
| `HEALTH\n` | Server replies immediately (out-of-band, bypassing the scheduler queue) with `OK <queue_depth>\n`. |

---

## Configuration (`config.json`)

```json
{
  "server": {
    "ip": "127.0.0.1",
    "port": 9000,
    "server_threads": 4,
    "client_threads": 8
  },
  "load_balancer": {
    "ip": "127.0.0.1",
    "port": 8000,
    "health_interval_ms": 1000,
    "backends": [
      { "ip": "127.0.0.1", "port": 9001 },
      { "ip": "127.0.0.1", "port": 9002 },
      { "ip": "127.0.0.1", "port": 9003 },
      { "ip": "127.0.0.1", "port": 9004 }
    ]
  }
}
```

- Part A uses the `server` section.
- Part B requires both `server` and `load_balancer` (with exactly 4 backend entries). Missing, malformed, or wrong-typed fields exit non-zero naming the offending field.

---

## Part A — Link Scheduling

Implements an explicit shared scheduler queue (`SchedQueue`) with four scheduling policies:

- **`fcfs`** — First-Come, First-Served (arrival order).
- **`sjf`** — Shortest Job First (smallest declared byte count across both GET and PUT).
- **`rr`** — Round Robin with byte quantum `--quantum <Q>`. GET sends whole lines and forfeits unused allowance when the next line exceeds the remaining allowance (with the single-line overrun escape hatch when a line is longer than `Q`). PUT transfers up to `Q` opaque bytes per round.
- **`drr`** — Deficit Round Robin with byte quantum `--quantum <Q>`. Carries unused allowance forward in a per-request deficit counter; handles lines longer than `Q` without forfeiting bytes.

On `SIGINT` or `SIGTERM`, the server stops accepting, drains queued requests, joins workers, prints a summary, and writes per-request CSV metrics (`request_id,op,filename,bytes,rounds,forfeited_bytes,arrival_ns,start_ns,finish_ns`).

### Build & Run (Part A)

```bash
cd partA
make

# Start server (example: DRR with 4 KB quantum)
./server --sched drr --quantum 4096 --file ./workload --metrics-out metrics.csv

# Client operations (in another terminal)
./client put workload/small.txt
./client get small.txt
./client health
./client load ./workload --requests 1000
```

### Reproduce Part A Experiments

```bash
cd partA
./make_workload.sh
./run_experiments.sh
python3 analyze.py results/*.csv
python3 generate_plots.py
```

### Key Part A Results (`Q = 4096` bytes, `N = 1004` requests)

| Run | Waiting p50 (ms) | Waiting p99 (ms) | Throughput (req/s) | Forfeited (bytes) |
|---|---:|---:|---:|---:|
| `fcfs_ref` (4 threads) | 3.528 | 37.175 | 538.78 | 0 |
| `sjf_ref` (4 threads) | 1.658 | 51.775 | 500.01 | 0 |
| `rr_ref` (4 threads) | 0.189 | 17.471 | 576.95 | 1,240,968 |
| `drr_ref` (4 threads) | 0.197 | 13.504 | 528.64 | 0 |
| `fcfs_1thread` (1 thread) | 43.862 | 68.347 | 207.75 | 0 |
| `rr_1thread` (1 thread) | 0.524 | 45.324 | 160.50 | 1,458,125 |

See [partA/report.pdf](partA/report.pdf) and [partA/README.md](partA/README.md) for full details, slowdown tables, and plots.

---

## Part B — Load Balancer

Places a concurrent load balancer (`lb`) in front of four independent Part A backend servers. The unmodified Part A client communicates with the load balancer using a generated config (`cfg/config_client_lb.json`) whose `server.ip`/`server.port` point to the load balancer.

### Selection Algorithms (`--algo`)

- **`rr`** *(baseline)* — Round robin over healthy backends (reads no load state).
- **`queue`** *(probe-cadence state)* — Selects the healthy backend with the lowest queue depth reported by the most recent `HEALTH` probe.
- **`conn`** *(real-time state)* — Selects the healthy backend with the fewest in-flight requests tracked directly at the load balancer on every dispatch and completion.

### Health Checking & Fault Handling

- One dedicated probe thread per backend sends `HEALTH\n` every `health_interval_ms` (default 1000 ms), logging every probe to CSV (`timestamp,backend,status,rtt_ms,queue_depth`).
- Failed or timed-out probes immediately mark the backend `down` and remove it from rotation; a subsequent healthy reply restores it to service.
- If a backend fails before sending its response header, the LB replies `ERR <reason>`. If it fails mid-body, the LB closes the client connection so the client observes a short read rather than hanging.

### Build & Run (Part B)

```bash
cd partB
make

# Start 4 backends (optionally make backend 1 slow with server_threads=1)
SLOW_BACKEND=1 ./start_backends.sh fcfs

# Start load balancer (algo: rr | queue | conn)
./start_lb.sh conn

# Run client against the LB
./client put workload/small.txt --config cfg/config_client_lb.json
./client get small.txt --config cfg/config_client_lb.json
./client load workload --requests 1000 --config cfg/config_client_lb.json

# Graceful shutdown (prints per-backend counts & writes backend CSVs)
./stop_lb.sh
./stop_backends.sh
```

### Reproduce Part B Experiments

```bash
cd partB
make
./run_b13.sh 2000        # Uneven backends (backend 1 has 1 thread, others have 4)
./run_b14.sh rr 20000    # Fault injection: kill -9 backend 1, then restart after 5s
python3 analyze_b.py     # Print summary numbers and generate PNG plots
```

### Key Part B Results

- **Uneven backends (`run_b13.sh`, 2004 requests, backend 0 has `server_threads = 1`):**
  - `rr`: **25.0% / 25.0% / 25.0% / 25.0%** (501 / 501 / 501 / 501)
  - `queue`: **37.8% / 62.1% / 0.05% / 0.0%** (758 / 1245 / 1 / 0) — probe-cadence herd effect between 1 s probes
  - `conn`: **18.4% / 29.8% / 25.7% / 26.1%** (368 / 597 / 515 / 524) — reacts in real time to backend slowdown
- **Fault injection (`run_b14.sh`, `kill -9` on backend 0 under load):**
  - Detected `down` in **999 ms** after kill (1 s health interval).
  - Recovered `healthy` in **983 ms** after restart.
  - 171 client errors observed during the failure window (no cross-backend retries).

See [partB/report.pdf](partB/report.pdf) and [partB/README.md](partB/README.md) for full details, logs, and plots.
