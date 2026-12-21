#!/usr/bin/env python3
"""Run build/bench_capi and print median/min ns/op for the angrpc C ABI
against the minimal C reference. Local microbenchmark, not HttpArena."""
from __future__ import annotations

import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.path.join(ROOT, "build", "bench_capi")


def run_once(pin: bool):
    cmd = (["taskset", "-c", "0"] if pin else []) + [BIN]
    p = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT, timeout=60)
    if p.returncode != 0:
        raise SystemExit(f"bench_capi failed ({p.returncode}): {p.stderr[:400]}")
    entries = {}
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) == 6 and parts[0] == "entry":
            name, iters, ns = parts[1], int(parts[3]), int(parts[5])
            entries[name] = (iters, ns / iters)
    return entries


def main():
    if not os.path.exists(BIN):
        raise SystemExit(f"missing {BIN}; run `make bench-capi`")
    repeats = int(os.environ.get("REPEATS", "3"))
    rounds = int(os.environ.get("ROUNDS", "9"))
    pin = os.environ.get("NO_TASKSET", "") == ""
    samples = {}
    iters = {}
    try:
        load_before = open("/proc/loadavg").read().strip()
    except OSError:
        load_before = "unknown"
    for rep in range(repeats):
        for r in range(rounds):
            res = run_once(pin)
            if (r + rep) % 2 == 1:
                names = list(res.keys())
                res = {k: res[k] for k in reversed(names)}
            for name, (it, ns) in res.items():
                iters[name] = it
                samples.setdefault(name, []).append(ns)
    try:
        load_after = open("/proc/loadavg").read().strip()
    except OSError:
        load_after = "unknown"
    raw_dir = os.environ.get("BENCH_RAW_DIR")
    if raw_dir:
        os.makedirs(raw_dir, exist_ok=True)
        with open(os.path.join(raw_dir, "capi_bench_raw.tsv"), "w") as f:
            f.write("entry\titers\tns_per_op_samples\n")
            for name, vals in samples.items():
                f.write(f"{name}\t{iters[name]}\t"
                        + ",".join(f"{v:.6f}" for v in vals) + "\n")
    print(f"Runs: {repeats} x {rounds} = {repeats * rounds} samples/entry, median / min ns per op "
          f"({'taskset -c 0' if pin else 'unpinned'}); host load before {load_before} / after {load_after}; "
          f"angrpc C ABI vs minimal C reference")
    print()
    print("| entry | iters | median ns/op | min ns/op | ref/angrpc |")
    print("| --- | ---: | ---: | ---: | ---: |")
    order = [
        ("capi_sum_encode", "ref_sum_encode"),
        ("capi_sum_roundtrip", "ref_sum_roundtrip"),
        ("capi_frame_encode_large_64k", "ref_frame_encode_large_64k"),
        ("capi_frame_decode_large_64k", "ref_frame_decode_large_64k"),
        ("capi_frame_encode_large_1m", "ref_frame_encode_large_1m"),
        ("capi_frame_decode_large_1m", "ref_frame_decode_large_1m"),
        ("capi_varint_roundtrip", "ref_varint_roundtrip"),
    ]
    for name, ref in order:
        vals = samples.get(name)
        if not vals:
            continue
        med = statistics.median(vals)
        mn = min(vals)
        ratio = "-"
        if ref in samples:
            ratio = f"{statistics.median(samples[ref]) / med:.2f}x"
        print(f"| {name} | {iters[name]} | {med:.2f} | {mn:.2f} | {ratio} |")
    diag = [
        ("raw_memcpy_large_64k", "copy floor 64 KiB memcpy"),
        ("raw_memcpy_large_1m", "copy floor 1 MiB memcpy"),
        ("floor_sum_encode", "3 empty exported calls (put,put,frame)"),
        ("floor_sum_roundtrip", "5 empty exported calls (parse,get,get,put,frame)"),
        ("floor_varint_roundtrip", "2 empty exported calls (put,get)"),
    ]
    print()
    print("Diagnostic floor lanes (no reference ratio):")
    print()
    print("| lane | iters | median ns/op | min ns/op | meaning |")
    print("| --- | ---: | ---: | ---: | --- |")
    for name, meaning in diag:
        vals = samples.get(name)
        if not vals:
            continue
        print(f"| {name} | {iters[name]} | {statistics.median(vals):.2f} | "
              f"{min(vals):.2f} | {meaning} |")
    missing = [n for pair in order for n in pair if n not in samples]
    if missing:
        print(f"missing entries: {', '.join(missing)}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
