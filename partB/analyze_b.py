#!/usr/bin/env python3
# Reads the logs written by run_b13.sh and run_b14.sh, prints the numbers used
# in the report and saves three plots as PNG files.
# Usage: python3 analyze_b.py
import csv
import math
import os

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

ALGOS = ["rr", "queue", "conn"]
NAMES = {"rr": "Round robin", "queue": "Least queue depth", "conn": "Least in-flight"}

# the client PUTs every workload file once before the real load starts,
# these first requests are not counted
NUM_SEED = len(os.listdir("workload"))


def percentile(values, p):
    # nearest rank percentile
    values = sorted(values)
    idx = math.ceil(p / 100 * len(values)) - 1
    return values[max(idx, 0)]


def read_forwards(path):
    # returns a list of (time_ms, backend) for every "forwarded" line in an LB log
    result = []
    for line in open(path):
        parts = line.split()
        if len(parts) > 2 and parts[1] == "forwarded":
            backend = int(parts[2].split("=")[1])
            result.append((int(parts[0]), backend))
    return result


def count_per_bin(forwards, start, bin_ms, num_bins, backend):
    # how many requests went to one backend in each time bin
    counts = [0] * num_bins
    for t, b in forwards:
        k = (t - start) // bin_ms
        if b == backend and 0 <= k < num_bins:
            counts[k] += 1
    return counts


def read_health(path):
    return list(csv.DictReader(open(path)))


# ---------------- uneven backends ----------------

print("Uneven backends (backend 0 has 1 server thread)")
shares = {}

for algo in ALGOS:
    forwards = read_forwards("results/lb_b13_%s.log" % algo)[NUM_SEED:]
    total = len(forwards)
    counts = [0, 0, 0, 0]
    for t, b in forwards:
        counts[b] += 1
    shares[algo] = [100.0 * c / total for c in counts]

    print("\n%s: %d requests" % (algo, total))
    for b in range(4):
        print("  backend %d: %d (%.1f%%)" % (b, counts[b], shares[algo][b]))

    errors = open("results/b13_%s_client_err.log" % algo).read().count("Error: ")
    print("  client errors: %d" % errors)

    # timings from the four backend CSVs (CLOCK_MONOTONIC, same clock for all)
    rows = []
    for i in range(1, 5):
        for r in csv.DictReader(open("results/b13_%s_backend%d.csv" % (algo, i))):
            rows.append((int(r["arrival_ns"]), int(r["start_ns"]), int(r["finish_ns"]), i - 1))
    rows.sort()
    rows = rows[NUM_SEED:]   # drop the seeding PUTs, they arrive first

    wait = [(s - a) / 1e6 for a, s, f, b in rows]
    resp = [(f - a) / 1e6 for a, s, f, b in rows]
    span_s = (max(f for a, s, f, b in rows) - min(a for a, s, f, b in rows)) / 1e9
    print("  waiting  p50 = %.3f ms, p99 = %.3f ms" % (percentile(wait, 50), percentile(wait, 99)))
    print("  response p50 = %.3f ms, p99 = %.3f ms" % (percentile(resp, 50), percentile(resp, 99)))
    print("  throughput = %.1f req/s" % (len(rows) / span_s))
    for b in range(4):
        rb = [(f - a) / 1e6 for a, s, f, bb in rows if bb == b]
        if rb:
            print("  backend %d response p50 = %.3f ms" % (b, percentile(rb, 50)))

    # probe RTT and reported depth per backend
    health = read_health("results/health_b13_%s.csv" % algo)
    for b in range(4):
        rtt = [float(h["rtt_ms"]) for h in health if h["backend"] == str(b)]
        depth = [int(h["queue_depth"]) for h in health if h["backend"] == str(b)]
        print("  backend %d probes: mean rtt %.3f ms, max depth %d"
              % (b, sum(rtt) / len(rtt), max(depth)))


# plot 1: share of requests per backend, one group of bars per algorithm
plt.figure(figsize=(7, 4))
width = 0.2
for b in range(4):
    x = [i + b * width for i in range(3)]
    y = [shares[algo][b] for algo in ALGOS]
    label = "backend %d" % b
    if b == 0:
        label = "backend 0 (slow)"
    plt.bar(x, y, width, label=label)
plt.xticks([i + 1.5 * width for i in range(3)], [NAMES[a] for a in ALGOS])
plt.ylabel("share of requests (%)")
plt.title("Share of requests per backend")
plt.legend()
plt.tight_layout()
plt.savefig("b13_distribution.png", dpi=150)
plt.close()


# plot 2: least queue depth run only, requests sent to each backend every 250 ms
forwards = read_forwards("results/lb_b13_queue.log")[NUM_SEED:]
start = forwards[0][0]
bin_ms = 250
num_bins = 8000 // bin_ms          # first 8 seconds
times = [k * bin_ms / 1000 for k in range(num_bins)]

plt.figure(figsize=(7, 4))
for b in range(4):
    label = "backend %d" % b
    if b == 0:
        label = "backend 0 (slow)"
    plt.plot(times, count_per_bin(forwards, start, bin_ms, num_bins, b), label=label)
plt.xlabel("time (s)")
plt.ylabel("requests per 250 ms")
plt.title("Least queue depth: requests sent to each backend")
plt.legend()
plt.tight_layout()
plt.savefig("b13_timeline.png", dpi=150)
plt.close()


# ---------------- fault injection ----------------

print("\nFault injection")
timeline = {}
for line in open("results/b14_timeline.txt"):
    key, value = line.split()
    timeline[key] = int(value)
kill = timeline["kill"]
restart = timeline["restart"]

# probes of backend 0, in time order
probes = [h for h in read_health("results/health_b14.csv") if h["backend"] == "0"]
first_down = None
first_up = None
last_ok = None
for h in probes:
    t = int(h["timestamp"])
    if t <= kill and h["status"] == "healthy":
        last_ok = t
    if first_down is None and t >= kill and h["status"] == "down":
        first_down = t
    if first_up is None and t >= restart and h["status"] == "healthy":
        first_up = t

times_before_kill = [int(h["timestamp"]) for h in probes if int(h["timestamp"]) < kill]
gaps = [times_before_kill[i + 1] - times_before_kill[i] for i in range(len(times_before_kill) - 1)]
interval = sorted(gaps)[len(gaps) // 2]

print("probe interval: %d ms" % interval)
print("last healthy probe %d ms before the kill" % (kill - last_ok))
print("detection: %d ms after the kill (%.2f of the interval)"
      % (first_down - kill, (first_down - kill) / interval))
print("re-entry: %d ms after the restart" % (first_up - restart))

forwards = read_forwards("results/lb_b14.log")
for t, b in forwards:
    if b == 0 and t >= restart:
        print("first request to backend 0: %d ms after the restart" % (t - restart))
        break

# failures counted by the LB and by the client
unreachable = 0
closed = 0
err_before_reply = 0
for line in open("results/lb_b14.log"):
    if " unreachable " in line:
        unreachable += 1
    if "outcome=closed_mid_body" in line:
        closed += 1
    if "outcome=err_before_reply" in line:
        err_before_reply += 1
print("LB: %d unreachable, %d err before reply, %d closed mid body"
      % (unreachable, err_before_reply, closed))

text = open("results/b14_client_err.log").read()
err_replies = text.count("Error: ERR")
short_reads = text.count("Error: failed")
print("client: %d ERR replies, %d short reads, total %d"
      % (err_replies, short_reads, err_replies + short_reads))


# plot 3: requests sent to backend 0 every second, with the kill and restart marked
start = timeline["load_start"]
num_bins = (restart - start) // 1000 + 10       # up to 10 s after the restart
times = list(range(num_bins))
plt.figure(figsize=(7, 4))
plt.plot(times, count_per_bin(forwards, start, 1000, num_bins, 0), marker="o", label="requests to backend 0")
plt.axvline((kill - start) / 1000, color="red", linestyle="--", label="kill -9")
plt.axvline((restart - start) / 1000, color="green", linestyle="--", label="restart")
plt.xlabel("time since load start (s)")
plt.ylabel("requests per second")
plt.title("Backend 0 during fault injection")
plt.legend()
plt.tight_layout()
plt.savefig("b14_timeline.png", dpi=150)
plt.close()

print("\nsaved b13_distribution.png, b13_timeline.png, b14_timeline.png")