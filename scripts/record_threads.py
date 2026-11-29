#!/usr/bin/env python3
import os
import sys
import time
import subprocess
import glob

def get_thaw_pid():
    try:
        out = subprocess.check_output(["pgrep", "-x", "thaw"]).decode().strip()
        lines = out.splitlines()
        if lines:
            return int(lines[0])
    except Exception:
        pass
    try:
        out = subprocess.check_output(["pgrep", "-f", "build/thaw"]).decode().strip()
        lines = [l for l in out.splitlines() if int(l) != os.getpid()]
        if lines:
            return int(lines[0])
    except Exception:
        pass
    return None

def monitor_threads(pid, duration=60, interval=1.0, output_file=None):
    print(f"Monitoring threads for PID {pid} for {duration} seconds...")
    start_time = time.time()
    samples = []
    
    while time.time() - start_time < duration:
        try:
            # Run top for thread CPU sampling
            top_out = subprocess.check_output(["top", "-H", "-b", "-n", "1", "-p", str(pid)]).decode()
            lines = top_out.splitlines()
            sample = []
            parsing = False
            for line in lines:
                parts = line.split()
                if not parts:
                    continue
                if parts[0] == "PID" and "COMMAND" in parts:
                    parsing = True
                    continue
                if parsing:
                    # PID USER PR NI VIRT RES SHR S %CPU %MEM TIME+ COMMAND
                    try:
                        tid = parts[0]
                        cpu = float(parts[8].replace(",", "."))
                        comm = parts[11] if len(parts) > 11 else "unknown"
                        sample.append((tid, comm, cpu))
                    except (IndexError, ValueError):
                        continue
            if sample:
                samples.append(sample)
        except Exception as e:
            print(f"Sampling error: {e}")
            break
        time.sleep(interval)

    if not samples:
        print("No thread samples captured.")
        return

    # Aggregate averages per thread
    thread_stats = {}
    for s in samples:
        for tid, comm, cpu in s:
            if tid not in thread_stats:
                thread_stats[tid] = {"comm": comm, "cpus": []}
            thread_stats[tid]["cpus"].append(cpu)

    report_lines = [
        "# Thread CPU Utilization Summary",
        f"Sample count: {len(samples)} over ~{duration}s",
        "| Thread ID (TID) | Thread Name | Avg %CPU | Max %CPU |",
        "| :--- | :--- | :--- | :--- |"
    ]
    for tid, data in sorted(thread_stats.items(), key=lambda x: sum(x[1]["cpus"]), reverse=True):
        avg_cpu = sum(data["cpus"]) / len(data["cpus"])
        max_cpu = max(data["cpus"])
        report_lines.append(f"| {tid} | {data['comm']} | {avg_cpu:.1f}% | {max_cpu:.1f}% |")

    report_str = "\n".join(report_lines)
    print(report_str)
    if output_file:
        with open(output_file, "w") as f:
            f.write(report_str + "\n")
        print(f"Saved thread report to {output_file}")

if __name__ == "__main__":
    dur = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    out_path = sys.argv[2] if len(sys.argv) > 2 else "/mnt/Almacenamiento/juegos/THAW/docs/perf/threads_summary.md"
    
    print("Waiting for 'thaw' process...")
    pid = None
    for _ in range(60):
        pid = get_thaw_pid()
        if pid:
            break
        time.sleep(1)
        
    if not pid:
        print("Could not find running 'thaw' process.")
        sys.exit(1)
        
    monitor_threads(pid, duration=dur, output_file=out_path)
