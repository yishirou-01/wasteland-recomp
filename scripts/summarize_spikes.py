#!/usr/bin/env python3
"""Summarize frame-time spikes and command-processor waits from a THAW log.

Usage: summarize_spikes.py LOG [LOG ...]

Reads the [THAW-FPS], [THAW-SPIKE], [CP-WAIT] and [THAW-GPU-SPIKE] lines that
the builds since 11 Nov emit and prints one block per log so runs can be
compared. Missing kinds of lines are skipped, so old logs still work.

The [THAW-SPIKE] breakdown uses the per-frame BFE10 stages (script, task, geom,
cam, render) plus the ba830/p21 counters. That is what tells apart a frame that
simply waited for the next vblank from one that spent time in the guest task
system or in a GPU pass.
"""

from __future__ import annotations

import re
import statistics
import sys
from collections import Counter
from datetime import datetime
from pathlib import Path

STAMP = re.compile(r"^\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\]")
FPS = re.compile(r"\[THAW-FPS\]\s+([\d.]+) fps\s+frame p50=([\d.]+)ms p99=([\d.]+)ms")
SPIKE = re.compile(r"\[THAW-SPIKE\].*?dt=([\d.]+)ms.*?wait=([\d.]+)ms")
SPIKE_STAGES = re.compile(
    r"bfe=\(([^)]*)\).*?ba=([\d.]+)ms/(\d+) p21=([\d.]+)ms"
)
GPU_SPIKE = re.compile(
    r"\[THAW-GPU-SPIKE\].*?exec=([\d.]+)ms wait_reg_mem=([\d.]+)ms cpu_exec=([\d.]+)ms"
)
CP_WAIT = re.compile(
    r"\[CP-WAIT\]\s+([\d.]+)ms mem=(\w+) addr=0x([0-9A-Fa-f]+) cond=(\d+) "
    r"ref=0x([0-9A-Fa-f]+) mask=0x([0-9A-Fa-f]+) wait=0x([0-9A-Fa-f]+) "
    r"iters=(\d+)(?: publishes=(\d+))? first=0x([0-9A-Fa-f]+) last=0x([0-9A-Fa-f]+)"
)


def pct(values: list[float], q: float) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    index = min(len(ordered) - 1, max(0, int(round((len(ordered) - 1) * q))))
    return ordered[index]


def duration(start: str | None, end: str | None) -> str:
    if not start or not end:
        return "?"
    a = datetime.strptime(start, "%Y-%m-%d %H:%M:%S.%f")
    b = datetime.strptime(end, "%Y-%m-%d %H:%M:%S.%f")
    seconds = max(0.0, (b - a).total_seconds())
    return f"{int(seconds // 60)}m{seconds % 60:04.1f}s"


def summarize(path: Path) -> None:
    fps_values: list[float] = []
    fps_p99: list[float] = []
    spikes: list[dict] = []
    gpu_spikes: list[tuple[float, float, float]] = []
    waits: list[dict] = []
    first_stamp = last_stamp = None
    errors = 0

    with path.open("r", errors="replace") as handle:
        for line in handle:
            stamp = STAMP.match(line)
            if stamp:
                if first_stamp is None:
                    first_stamp = stamp.group(1)
                last_stamp = stamp.group(1)
            if "[error]" in line:
                errors += 1

            match = FPS.search(line)
            if match:
                fps_values.append(float(match.group(1)))
                fps_p99.append(float(match.group(3)))
                continue

            match = SPIKE.search(line)
            if match:
                spike = {"dt": float(match.group(1)), "wait": float(match.group(2))}
                stages = SPIKE_STAGES.search(line)
                if stages:
                    spike["stages"] = [float(x) for x in stages.group(1).split(",")]
                    spike["ba"] = float(stages.group(2))
                    spike["p21"] = float(stages.group(4))
                spikes.append(spike)
                continue

            match = GPU_SPIKE.search(line)
            if match:
                gpu_spikes.append(
                    (float(match.group(1)), float(match.group(2)), float(match.group(3)))
                )
                continue

            match = CP_WAIT.search(line)
            if match:
                waits.append(
                    {
                        "ms": float(match.group(1)),
                        "mem": match.group(2),
                        "addr": int(match.group(3), 16),
                        "cond": int(match.group(4)),
                        "ref": int(match.group(5), 16),
                        "mask": int(match.group(6), 16),
                        "wait": int(match.group(7), 16),
                        "iters": int(match.group(8)),
                        "publishes": int(match.group(9)) if match.group(9) else None,
                        "first": int(match.group(10), 16),
                        "last": int(match.group(11), 16),
                    }
                )

    print(f"log: {path}  (duration {duration(first_stamp, last_stamp)})")

    if fps_values:
        print(
            "fps windows: "
            f"{len(fps_values)}  min {min(fps_values):.1f}  "
            f"p50 {statistics.median(fps_values):.1f}  "
            f"p95 {pct(fps_values, 0.95):.1f}  max {max(fps_values):.1f}  "
            f"p99 frame max {max(fps_p99):.1f}ms"
        )
    else:
        print("fps windows: none")

    if spikes:
        dts = [spike["dt"] for spike in spikes]
        print(
            f"guest spikes: {len(spikes)}  "
            f"dt p50 {statistics.median(dts):.1f}ms  p95 {pct(dts, 0.95):.1f}ms  "
            f"max {max(dts):.1f}ms  |  fence wait p95 "
            f"{pct([spike['wait'] for spike in spikes], 0.95):.1f}ms"
        )
        staged = [spike for spike in spikes if "stages" in spike]
        if staged:
            cats = Counter()
            for spike in staged:
                task = spike["stages"][1]
                geom = spike["stages"][2]
                gpu_pass = max(spike["ba"], spike["p21"])
                dominant = max(task, geom, gpu_pass)
                if dominant < 1.0:
                    cats["pure vblank wait"] += 1
                elif dominant == task:
                    cats["task stage"] += 1
                elif dominant == geom:
                    cats["geometry"] += 1
                else:
                    cats["GPU pass (ba830/p21)"] += 1
            ordered = ", ".join(f"{name} {count}" for name, count in cats.most_common())
            print(f"  spike breakdown: {ordered}")
            for key in ("task", "geom"):
                values = [spike["stages"][1 if key == "task" else 2] for spike in staged]
                print(
                    f"  {key:4s} in spikes: p50 {statistics.median(values):.2f}ms  "
                    f"p95 {pct(values, 0.95):.2f}ms"
                )
            ba = [spike["ba"] for spike in staged]
            p21 = [spike["p21"] for spike in staged]
            print(
                f"  ba830/p21 in spikes: p95 {pct(ba, 0.95):.2f}ms / {pct(p21, 0.95):.2f}ms"
            )
    else:
        print("guest spikes: none logged")

    if waits:
        durations = [wait["ms"] for wait in waits]
        addrs = Counter(f"0x{wait['addr']:08X}" for wait in waits)
        conds = Counter(
            f"cond={wait['cond']} ref=0x{wait['ref']:X}" for wait in waits
        )
        print(
            f"cp waits: {len(waits)} logged  "
            f"p50 {statistics.median(durations):.1f}ms  p95 {pct(durations, 0.95):.1f}ms  "
            f"max {max(durations):.1f}ms"
        )
        print("  addresses: " + ", ".join(f"{addr} x{count}" for addr, count in addrs.most_common(3)))
        print("  conditions: " + ", ".join(f"{cond} x{count}" for cond, count in conds.most_common(3)))
        print(
            "  iters/wait p50 "
            f"{statistics.median([wait['iters'] for wait in waits]):.0f}  "
            f"(one vblank at 60 Hz is ~16 iterations of the 1 ms wait)"
        )
        if any(wait["publishes"] is not None for wait in waits):
            print(
                "  publishes/wait p50 "
                f"{statistics.median([w['publishes'] for w in waits if w['publishes'] is not None]):.0f}"
            )
    else:
        print("cp waits: none logged above the trace threshold")

    if gpu_spikes:
        execs = [value for value, _, _ in gpu_spikes]
        wrm = [value for _, value, _ in gpu_spikes]
        print(
            f"gpu batches logged as spikes: {len(gpu_spikes)}  "
            f"exec p50 {statistics.median(execs):.1f}ms  max {max(execs):.1f}ms  "
            f"wait_reg_mem p50 {statistics.median(wrm):.1f}ms"
        )
        print("  (one batch can span several frames and several 16 ms waits)")
    print(f"errors: {errors}")
    print()


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    for name in argv[1:]:
        path = Path(name)
        if not path.is_file():
            print(f"missing: {path}", file=sys.stderr)
            continue
        summarize(path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
