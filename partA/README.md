# COL724/7524 Assignment 2 — Part A: Link Scheduling

Nandan, 2026MCS2723
Gaurav, 2026JCS2692

## Build

Requires g++ with C++17 support and pthread.

    make clean
    make

Produces two binaries: `server` and `client`.

## Files

    server.cpp, client.cpp     Source
    Makefile                   Build script
    nlohmann/json.hpp          Vendored single-header JSON parser
    config.json                Server/client configuration
    make_workload.sh           Generates the workload/ test files (A27)
    run_experiments.sh         Runs all 6 experiments (A28) and writes results/
    analyze.py                 Computes waiting p50/p99, throughput, slowdown (A19-A22)
    generate_plots.py          Produces the PNG plots used in the report
    workload/                  Test files used in the experiments (A27)
    results/                   Per-run metrics CSVs and server logs (A28)

## Running the Server

    ./server --sched <policy> --file <dir> [--quantum Q] [--config path] [--p N] [--metrics-out path]

### Flags

| Flag | Meaning |
|---|---|
| `--sched <policy>` | Required. One of `fcfs`, `sjf`, `rr`, `drr`. |
| `--quantum <Q>` | Byte allowance per round. Required for `rr`/`drr`, rejected for `fcfs`/`sjf`. |
| `--file <path>` | Required. Directory the server serves files from and stores uploads into. |
| `--p <N>` | Optional. Number of whole lines batched per `send()` call on the GET path. Default 1. |
| `--config <path>` | Config file. Default `config.json`. |
| `--metrics-out <path>` | Where the per-request CSV is written on shutdown. Default `metrics.csv`. |

Example:

    ./server --sched rr --file ./data --quantum 4096

Stop with Ctrl+C. The server drains any requests already admitted to the scheduler queue, prints a summary, and writes the metrics CSV before exiting.

## Running the Client

    ./client put <local-path> [--config path]
    ./client get <name> [--config path]
    ./client load <workload-dir> --requests <N> [--config path]
    ./client health [--config path]

- `put` uploads a local file; only its base name is sent on the wire.
- `get` downloads a file by its server-side name, saving it to the current directory.
- `load` is the experiment driver: it seeds the server by PUTting every file in the workload directory once (uncounted), then issues N requests split across `client_threads` (from config.json) concurrent threads. Each request picks a random workload file and does a GET or PUT with equal probability.
- `health` sends a `HEALTH` probe and prints the returned queue depth.

## config.json Fields

    {
        "server": {
            "ip": "127.0.0.1",          // bind / connect address
            "port": 9000,               // bind / connect port
            "server_threads": 4,        // number of worker threads serving the scheduler queue
            "client_threads": 8         // number of concurrent threads used by `client load`
        }
    }

(`load_balancer` section is used only in Part B and is ignored here.)

## Design Choices

- **Queue:** a single mutex+condition-variable protected deque (`SchedQueue`). FCFS/RR/DRR pop from the front (arrival or requeue order); SJF scans for the minimum `bytes` on each pop.
- **GET unit of scheduling:** the file is split into lines once, up front, and held in memory as a `vector<string>` per request; each round sends whole lines only, respecting the byte quantum, per A6/A13/A14.
- **PUT is opaque:** bytes are read and written directly to disk without line scanning, per A9.
- **Preemption:** an unfinished request is pushed back to the tail of the queue with its `offset`, `line_idx`, and (for DRR) `deficit` preserved in the `Request` struct, satisfying A17.
- **HEALTH** is answered directly in the acceptor before any queuing, so a probe never waits behind the backlog it's measuring (A5).
- **Shutdown:** the accept loop uses `select()` with a 500 ms timeout instead of a blocking `accept()`, so the SIGINT/SIGTERM flag is checked promptly; workers keep draining the queue until empty, then join before the CSV is written (A26).

## Reproducing the Experiments

    ./make_workload.sh        # generates workload/ (small, medium, large, long-line files)
    ./run_experiments.sh      # runs all 6 configurations, writes results/*.csv and *.log
    python3 analyze.py results/*.csv
    python3 generate_plots.py

`run_experiments.sh` uses quantum Q = 4096 bytes for `rr`/`drr`, matching the value stated in the report (A27). Each run issues 1000 requests via `client load` at the reference configuration (4 server threads, 8 client threads), except the two single-thread runs (`fcfs_1thread`, `rr_1thread`) which set `server_threads = 1`.
