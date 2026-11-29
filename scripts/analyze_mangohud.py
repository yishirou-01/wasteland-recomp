#!/usr/bin/env python3
import sys
import glob
import os
import math

def analyze_csv(csv_path):
    print(f"Reading MangoHud CSV: {csv_path}")
    with open(csv_path, "r") as f:
        lines = f.readlines()

    if len(lines) < 3:
        print("CSV file is too short.")
        return None

    # Find header row containing fps and frametime
    header = None
    data_start_idx = 0
    for idx, line in enumerate(lines[:10]):
        cols = [c.strip() for c in line.split(",")]
        if "fps" in cols and "frametime" in cols:
            header = cols
            data_start_idx = idx + 1
            break

    if not header:
        print("Could not find valid MangoHud header line (fps,frametime)")
        return None

    try:
        fps_idx = header.index("fps")
        ft_idx = header.index("frametime")
    except ValueError as e:
        print(f"Missing required columns in header: {e}")
        return None

    cpu_idx = header.index("cpu_load") if "cpu_load" in header else -1
    gpu_idx = header.index("gpu_load") if "gpu_load" in header else -1

    fps_list = []
    ft_list = []
    cpu_list = []
    gpu_list = []

    for line in lines[data_start_idx:]:
        parts = [p.strip() for p in line.split(",")]
        if len(parts) <= max(fps_idx, ft_idx):
            continue
        try:
            fps_val = float(parts[fps_idx])
            ft_val = float(parts[ft_idx]) # usually in ms
            if fps_val > 0 and ft_val > 0:
                fps_list.append(fps_val)
                ft_list.append(ft_val)
            if cpu_idx >= 0 and len(parts) > cpu_idx:
                cpu_list.append(float(parts[cpu_idx]))
            if gpu_idx >= 0 and len(parts) > gpu_idx:
                gpu_list.append(float(parts[gpu_idx]))
        except ValueError:
            continue

    if not fps_list:
        print("No valid frame samples found.")
        return None

    fps_list.sort()
    ft_list.sort()

    count = len(fps_list)
    avg_fps = sum(fps_list) / count
    avg_ft = sum(ft_list) / count

    # Percentiles:
    # 1% low FPS: 1st percentile of FPS
    p1_fps_idx = max(0, int(count * 0.01))
    fps_1_low = fps_list[p1_fps_idx]

    # p99 frame time: 99th percentile of frame time
    p99_ft_idx = min(count - 1, int(count * 0.99))
    p99_ft = ft_list[p99_ft_idx]

    # p99.9 frame time
    p999_ft_idx = min(count - 1, int(count * 0.999))
    p999_ft = ft_list[p999_ft_idx]

    # Standard deviation of frame times (jitter)
    variance = sum((x - avg_ft) ** 2 for x in ft_list) / count
    std_dev_ft = math.sqrt(variance)

    avg_cpu = sum(cpu_list) / len(cpu_list) if cpu_list else 0.0
    avg_gpu = sum(gpu_list) / len(gpu_list) if gpu_list else 0.0

    results = {
        "sample_count": count,
        "avg_fps": avg_fps,
        "fps_1_low": fps_1_low,
        "avg_frametime_ms": avg_ft,
        "p99_frametime_ms": p99_ft,
        "p999_frametime_ms": p999_ft,
        "std_dev_ms": std_dev_ft,
        "avg_cpu_percent": avg_cpu,
        "avg_gpu_percent": avg_gpu
    }

    print("\n================== BENCHMARK RESULTS ==================")
    print(f"Total Frames Analyzed:  {count}")
    print(f"FPS Medio:              {avg_fps:.2f} FPS")
    print(f"1% Low FPS:             {fps_1_low:.2f} FPS")
    print(f"Frame Time Medio:       {avg_ft:.2f} ms")
    print(f"p99 Frame Time:         {p99_ft:.2f} ms")
    print(f"p99.9 Frame Time:       {p999_ft:.2f} ms")
    print(f"Desviación Estándar:    {std_dev_ft:.2f} ms")
    print(f"CPU Load (Global):      {avg_cpu:.1f} %")
    print(f"GPU Load:               {avg_gpu:.1f} %")
    print("=======================================================\n")

    return results

if __name__ == "__main__":
    if len(sys.argv) > 1:
        path = sys.argv[1]
    else:
        # Find latest detailed CSV in /mnt/Almacenamiento/juegos/THAW/docs/perf/
        files = [f for f in glob.glob("/mnt/Almacenamiento/juegos/THAW/docs/perf/*.csv") if not f.endswith("_summary.csv")]
        if not files:
            print("No CSV files found in /mnt/Almacenamiento/juegos/THAW/docs/perf/")
            sys.exit(1)
        path = max(files, key=os.path.getmtime)
    
    analyze_csv(path)
