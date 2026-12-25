# Assignment 2, Part B: Load Balancer

A load balancer (`lb`) that accepts the Part A wire protocol and forwards each
request to one of four instances of the Part A server.

## Build

```
make            # builds server, client, lb
make clean      # removes the binaries
make cleandata  # removes data/, downloads/, pids/, cfg/
```

Requires g++ with C++17 and pthreads. The only third party code is the
single header `nlohmann/json.hpp`, used for config parsing. The plotting script
needs python3 with matplotlib.

## Files

| File | Purpose |
|---|---|
| `lb.cpp` | load balancer |
| `server.cpp`, `client.cpp` | Part A server and client |
| `config.json` | shared config (server and load_balancer sections) |
| `start_backends.sh`, `stop_backends.sh` | start / stop the four backends |
| `start_lb.sh`, `stop_lb.sh` | start / stop the load balancer |
| `run_b13.sh` | uneven backends experiment, once per algorithm |
| `run_b14.sh` | fault injection experiment |
| `analyze_b.py` | prints the report numbers and writes the PNG plots |
| `workload/` | test files (same workload as Part A) |
| `results/` | logs, health logs and metrics CSVs from the runs |

## Config format

```json
{
  "server": { "ip": "127.0.0.1", "port": 9000, "server_threads": 4, "client_threads": 8 },
  "load_balancer": {
    "ip": "127.0.0.1", "port": 8000, "health_interval_ms": 1000,
    "backends": [
      { "ip": "127.0.0.1", "port": 9001 }, { "ip": "127.0.0.1", "port": 9002 },
      { "ip": "127.0.0.1", "port": 9003 }, { "ip": "127.0.0.1", "port": 9004 }
    ]
  }
}
```

| Field | Meaning |
|---|---|
| `server.ip`, `server.port` | address the server listens on, and the address the client connects to |
| `server.server_threads` | worker threads in a server |
| `server.client_threads` | concurrent threads used by `client load` |
| `load_balancer.ip`, `load_balancer.port` | address the LB listens on |
| `load_balancer.health_interval_ms` | time between two probes of the same backend |
| `load_balancer.backends` | exactly four `{ip, port}` entries |

Every field is required. A missing field, a field of the wrong type, malformed
JSON or a `backends` array without exactly four entries makes `lb` exit with a
non-zero status and a message naming the field, for example
`error: missing required field 'load_balancer.health_interval_ms'`.

The server and client read only the `server` section. `start_backends.sh`
generates from `config.json`:

* `cfg/cfg_b1.json` to `cfg/cfg_b4.json`, one per backend, where `server.port`
  is that backend's port (and `server_threads` is 1 for the slow backend);
* `cfg/config_client_lb.json`, a copy of `config.json` whose `server.ip` and
  `server.port` point at the load balancer. The unmodified client uses it to
  talk to the LB.

## Running

```
./start_backends.sh fcfs            # four backends, all fcfs
SLOW_BACKEND=1 ./start_backends.sh fcfs   # backend 1 gets server_threads=1
./start_lb.sh conn                  # LB with the chosen algorithm
./client put workload/small.txt --config cfg/config_client_lb.json
./client get small.txt --config cfg/config_client_lb.json
./client load workload --requests 1000 --config cfg/config_client_lb.json
./stop_lb.sh                        # SIGINT, LB prints per-backend counts
./stop_backends.sh                  # SIGINT, each backend writes its CSV
```

`lb` flags:

| Flag | Meaning |
|---|---|
| `--config <path>` | config file (default `config.json`) |
| `--algo <rr\|queue\|conn>` | selection algorithm (default `rr`) |
| `--log <path>` | request log (default `lb.log`) |
| `--health-log <path>` | probe log (default `health.csv`) |

Backends are numbered 1 to 4 by the scripts and 0 to 3 inside the LB and its
logs (script backend 1 is LB backend 0).

## Selection algorithms

* `rr`: round robin over healthy backends. Reads no load state. Baseline only.
* `queue`: least queue depth. Picks the healthy backend whose last probe
  reported the smallest scheduler queue depth. This state changes only once per
  health interval (probe cadence). Ties go to the lowest index.
* `conn`: least in-flight. Picks the healthy backend with the fewest exchanges
  currently open through the LB. The counter goes up when an exchange is
  dispatched and down when it ends, so it is real-time state kept at the LB.

## Health check design

* One probe thread per backend, so a slow or hanging backend never delays the
  probes of the others.
* Each probe connects, sends `HEALTH\n` and reads one line. Probes run at a
  fixed cadence of `health_interval_ms`, measured from the start of the
  previous probe.
* A probe fails on a connection error, a reply that is not `OK <digits>`, or
  no complete reply within one health interval (socket timeouts are set to the
  interval and the measured RTT is checked against it).
* A failed probe marks the backend down and removes it from selection. The
  next successful probe returns it to service. Both transitions are written to
  the request log.
* Every probe is appended to the health log with columns
  `timestamp,backend,status,rtt_ms,queue_depth` (timestamp in epoch ms, status
  `healthy` or `down`). A failed probe is logged with the RTT observed before
  it failed and depth 0.
* The server answers `HEALTH` on the acceptor thread without entering the
  scheduler queue. The reported depth is the number of admitted but unserved
  requests, including requeued ones.

## Forwarding and failures

The LB reads the client's request line, validates it, picks a backend, opens a
new connection to it, sends the request line and relays the exchange: for a
GET the `OK <n>` line followed by exactly n bytes, for a PUT the `OK 0`, then
the client's body, then the final `OK 0`. One connection carries one request,
as in Part A.

* Backend unreachable, or it fails before its first response line has been
  passed to the client: the client gets `ERR <reason>`.
* Backend fails after that: the LB closes the client connection, so the client
  sees fewer bytes than declared.
* No healthy backend: `ERR no healthy backend`.
* All socket operations have timeouts, so the client is never left waiting on
  a dead exchange.

On SIGINT or SIGTERM the LB stops accepting, waits for exchanges in flight,
stops the probe threads and prints the number of requests forwarded to each
backend.

## Design choices

* All four backends run `fcfs` in the experiments, so their queue depths are
  comparable.
* Each backend has its own data directory `data/b<i>`, filled with a copy of
  the workload at startup, so the four servers are independent and a GET
  succeeds whichever backend it is sent to.
* The server writes a PUT body to a temporary file and renames it over the
  target when the upload completes, so a concurrent GET of the same name always
  reads a complete file.
* A request is not retried on another backend after a failure (see the report
  for what reaching zero failures would require).
* The client is run from `downloads/` in the experiment scripts so GET outputs
  do not overwrite project files.

## Reproducing the experiments

```
make
./run_b13.sh 2000        # uneven backends, rr then queue then conn
./run_b14.sh rr 20000    # kill backend 1 after 3 s, restart it 5 s later
python3 analyze_b.py     # numbers to stdout, writes the PNG plots
```

`run_b14.sh` takes `[algo] [requests] [kill_after_s] [down_for_s]`. If it
prints a warning that the load finished early, rerun it with more requests.

Outputs in `results/`:

* `lb_b13_<algo>.log`, `health_b13_<algo>.csv`, `lb_b13_<algo>_stdout.log`
  (per-backend summary), `b13_<algo>_backend<i>.csv`, `b13_<algo>_client_err.log` (client errors only)
* `lb_b14.log`, `health_b14.csv`, `b14_timeline.txt`, `b14_client_err.log`,
  `lb_b14_stdout.log`

Plots in the top-level directory: `b13_distribution.png`, `b13_timeline.png`,
`b14_timeline.png`.
