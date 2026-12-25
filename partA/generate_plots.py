
import os
import csv
import math
import matplotlib.pyplot as plt
from collections import defaultdict

RESULTS_DIR = "results"
RUNS = {
    "fcfs_ref": "FCFS (4 Worker Threads)",
    "sjf_ref": "SJF (4 Worker Threads)",
    "rr_ref": "RR (4 Worker Threads, Q=4096)",
    "drr_ref": "DRR (4 Worker Threads, Q=4096)",
    "fcfs_1thread": "FCFS (1 Worker Thread)",
    "rr_1thread": "RR (1 Worker Thread, Q=4096)"
}

def load_csv(path):
    rows = []
    if not os.path.exists(path):
        print(f"Warning: File {path} not found.")
        return rows
    with open(path, mode='r') as f:
        reader = csv.DictReader(f)
        for r in reader:
            for col in ['bytes', 'rounds', 'forfeited_bytes', 'arrival_ns', 'start_ns', 'finish_ns']:
                r[col] = int(r[col])
            rows.append(r)
    return rows

def nearest_rank_percentile(sorted_data, p):
    if not sorted_data:
        return 0.0
    idx = math.ceil((p / 100.0) * len(sorted_data)) - 1
    idx = max(0, min(idx, len(sorted_data) - 1))
    return sorted_data[idx]

def compute_metrics():
    metrics = {}
    for run_key in RUNS.keys():
        csv_path = os.path.join(RESULTS_DIR, f"{run_key}.csv")
        rows = load_csv(csv_path)
        if not rows:
            continue
        
        waiting = sorted([r['start_ns'] - r['arrival_ns'] for r in rows])
        response = sorted([r['finish_ns'] - r['arrival_ns'] for r in rows])
        n = len(rows)
        min_arr = min(r['arrival_ns'] for r in rows)
        max_fin = max(r['finish_ns'] for r in rows)
        span_sec = (max_fin - min_arr) / 1e9
        throughput = n / span_sec if span_sec > 0 else 0.0
        
        # Slowdown by size class
        slowdown_by_class = defaultdict(list)
        long_line_slowdown = []
        total_forfeited = sum(r['forfeited_bytes'] for r in rows)
        
        for r in rows:
            b = max(1, r['bytes'])
            resp = r['finish_ns'] - r['arrival_ns']
            sd = resp / b  # ns/byte
            
            if r['bytes'] < 5000:
                cls = 'small'
            elif r['bytes'] < 50000:
                cls = 'medium'
            else:
                cls = 'large'
            slowdown_by_class[cls].append(sd)
            
            if r['filename'] == 'large_longlines.txt' and r['op'] == 'GET':
                long_line_slowdown.append(sd)
                
        metrics[run_key] = {
            'n': n,
            'wait_p50_ms': nearest_rank_percentile(waiting, 50) / 1e6,
            'wait_p99_ms': nearest_rank_percentile(waiting, 99) / 1e6,
            'throughput': throughput,
            'slowdown': slowdown_by_class,
            'total_forfeited': total_forfeited,
            'long_line_slowdown': long_line_slowdown
        }
    return metrics

def plot_waiting_times(metrics):
    keys = ['fcfs_ref', 'sjf_ref', 'rr_ref', 'drr_ref', 'fcfs_1thread', 'rr_1thread']
    labels = ['FCFS\n(4t)', 'SJF\n(4t)', 'RR\n(4t)', 'DRR\n(4t)', 'FCFS\n(1t)', 'RR\n(1t)']
    
    p50s = [metrics[k]['wait_p50_ms'] for k in keys if k in metrics]
    p99s = [metrics[k]['wait_p99_ms'] for k in keys if k in metrics]
    
    x = range(len(p50s))
    width = 0.35
    
    fig, ax = plt.subplots(figsize=(10, 8))
    ax.bar([i - width/2 for i in x], p50s, width, label='p50 Wait (ms)', color='#2b5c8f')
    ax.bar([i + width/2 for i in x], p99s, width, label='p99 Wait (ms)', color='#d95f02')
    
    ax.set_ylabel('Waiting Time (ms)')
    ax.set_title('Waiting Time Percentiles across Scheduling Policies')
    ax.set_xticks(list(x))
    ax.set_xticklabels(labels)
    ax.legend()
    ax.grid(axis='y', linestyle='--', alpha=0.7)
    
    plt.tight_layout()
    plt.savefig('fig1_waiting_time.png', dpi=300)
    plt.close()

def plot_throughput(metrics):
    keys = ['fcfs_ref', 'sjf_ref', 'rr_ref', 'drr_ref', 'fcfs_1thread', 'rr_1thread']
    labels = ['FCFS (4t)', 'SJF (4t)', 'RR (4t)', 'DRR (4t)', 'FCFS (1t)', 'RR (1t)']
    tps = [metrics[k]['throughput'] for k in keys if k in metrics]
    
    fig, ax = plt.subplots(figsize=(7, 4))
    bars = ax.bar(labels, tps, color='#1b9e77', width=0.5)
    
    for bar in bars:
        yval = bar.get_height()
        ax.text(bar.get_x() + bar.get_width()/2.0, yval + 10, f'{yval:.1f}', ha='center', va='bottom', fontsize=9)
        
    ax.set_ylabel('Throughput (req/sec)')
    ax.set_title('System Throughput Comparison')
    ax.grid(axis='y', linestyle='--', alpha=0.7)
    
    plt.tight_layout()
    plt.savefig('fig2_throughput.png', dpi=300)
    plt.close()

def plot_slowdown(metrics):
    ref_keys = ['fcfs_ref', 'sjf_ref', 'rr_ref', 'drr_ref']
    classes = ['small', 'medium', 'large']
    
    fig, axes = plt.subplots(1, 3, figsize=(15, 5), sharey=True)
    
    for idx, cls in enumerate(classes):
        p50_vals = []
        p99_vals = []
        for k in ref_keys:
            vals = sorted(metrics[k]['slowdown'][cls])
            p50_vals.append(nearest_rank_percentile(vals, 50))
            p99_vals.append(nearest_rank_percentile(vals, 99))
            
        x = range(len(ref_keys))
        width = 0.35
        axes[idx].bar([i - width/2 for i in x], p50_vals, width, label='p50', color='#7570b3')
        axes[idx].bar([i + width/2 for i in x], p99_vals, width, label='p99', color='#e7298a')
        axes[idx].set_title(f'Class: {cls.capitalize()}')
        axes[idx].set_xticks(list(x))
        axes[idx].set_xticklabels(['FCFS', 'SJF', 'RR', 'DRR'])
        axes[idx].grid(axis='y', linestyle='--', alpha=0.7)
        if idx == 0:
            axes[idx].set_ylabel('Normalized Slowdown (ns/byte)')
            axes[idx].legend()
            
    plt.suptitle('Normalized Slowdown by Size Class (Reference 4-Worker Config)', y=1.02)
    plt.tight_layout()
    plt.savefig('fig3_slowdown.png', dpi=300)
    plt.close()

def plot_rr_vs_drr(metrics):
    rr_forfeited = metrics['rr_ref']['total_forfeited'] / 1e6 # MB
    drr_forfeited = metrics['drr_ref']['total_forfeited'] / 1e6
    
    rr_long = sorted(metrics['rr_ref']['long_line_slowdown'])
    drr_long = sorted(metrics['drr_ref']['long_line_slowdown'])
    
    print(f"=== RR vs DRR Summary ===")
    print(f"RR Total Forfeited Bytes: {metrics['rr_ref']['total_forfeited']} bytes")
    print(f"DRR Total Forfeited Bytes: {metrics['drr_ref']['total_forfeited']} bytes")
    if rr_long and drr_long:
        print(f"RR Long Line Slowdown p50: {nearest_rank_percentile(rr_long, 50):.2f} ns/byte")
        print(f"DRR Long Line Slowdown p50: {nearest_rank_percentile(drr_long, 50):.2f} ns/byte")

if __name__ == "__main__":
    m = compute_metrics()
    plot_waiting_times(m)
    plot_throughput(m)
    plot_slowdown(m)
    plot_rr_vs_drr(m)
    print("Plots successfully generated and saved to top-level directory.")