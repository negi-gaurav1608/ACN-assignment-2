import csv, sys, math
from collections import defaultdict

def load(path):
    rows = []
    with open(path) as f:
        for r in csv.DictReader(f):
            for k in ['bytes', 'rounds', 'forfeited_bytes', 'arrival_ns', 'start_ns', 'finish_ns']:
                r[k] = int(r[k])
            rows.append(r)
    return rows

def percentile(sorted_vals, p):
    """Linear interpolation percentile matching numpy.percentile"""
    if not sorted_vals:
        return 0.0
    n = len(sorted_vals)
    if n == 1:
        return float(sorted_vals[0])
    idx = (n - 1) * p / 100.0
    i = int(idx)
    f = idx - i
    if i >= n - 1:
        return float(sorted_vals[-1])
    return sorted_vals[i] + f * (sorted_vals[i + 1] - sorted_vals[i])

def analyze(path):
    rows = load(path)
    
    # Waiting times converted to milliseconds (ms)
    waiting_ms = sorted((r['start_ns'] - r['arrival_ns']) / 1e6 for r in rows)
    n = len(rows)
    span = max(r['finish_ns'] for r in rows) - min(r['arrival_ns'] for r in rows)
    throughput = n / (span / 1e9)  # requests/sec

    total_forfeited = sum(r['forfeited_bytes'] for r in rows)
    total_rounds = sum(r['rounds'] for r in rows)

    print(f"--- {path} ---")
    print(f"N={n}  waiting p50={percentile(waiting_ms, 50):.3f} ms  p99={percentile(waiting_ms, 99):.3f} ms")
    print(f"throughput={throughput:.2f} req/s")
    print(f"total rounds={total_rounds}  forfeited={total_forfeited / 1024.0:.1f} KB ({total_forfeited:,} bytes)")

    # Slowdown by size class (filtering bytes > 0 to eliminate zero-byte artifacts)
    classes = defaultdict(list)
    for r in rows:
        b = r['bytes']
        if b <= 0:
            continue  # Ignore 0-byte entries for per-byte slowdown calculations
        
        cls = 'small' if b < 5000 else 'medium' if b < 50000 else 'large'
        resp = r['finish_ns'] - r['arrival_ns']
        classes[cls].append(resp / b)  # ns/byte

    for cls in ['small', 'medium', 'large']:
        if cls in classes:
            vals = sorted(classes[cls])
            print(f"  {cls}: slowdown p50={percentile(vals, 50):.1f} ns/byte  p99={percentile(vals, 99):.1f} ns/byte")
    print()

if __name__ == "__main__":
    for path in sys.argv[1:]:
        analyze(path)