#!/usr/bin/env python3
"""Run the full-feature C ABI + H2 adapter benchmark (absolute/internal
baselines) in alternating passes/rounds, printing median/min ns/op and
derived ops/s (requests/sec for H2 entries; no independent gRPC reference is
installed on this host)."""
from __future__ import annotations

import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get("BENCH_FULL", os.path.join(ROOT, "build", "bench_full"))


def loadavg() -> str:
    try:
        with open("/proc/loadavg", "r") as f:
            return f.read().strip()
    except OSError:
        return "unknown"


def run_once(pin: bool):
    cmd = (["taskset", "-c", "0"] if pin else []) + [BIN]
    p = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT,
                       timeout=float(os.environ.get("BENCH_TIMEOUT", "60")))
    if p.returncode != 0:
        raise SystemExit(f"bench_full failed ({p.returncode}): {p.stderr[:400]}")
    entries = {}
    order = []
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) == 6 and parts[0] == "entry":
            name, iters, ns = parts[1], int(parts[3]), int(parts[5])
            entries[name] = (iters, ns)
            order.append(name)
    return entries, order


def main():
    if not os.path.exists(BIN):
        raise SystemExit(f"missing {BIN}; run `make build/bench_full`")
    repeats = int(os.environ.get("REPEATS", "3"))
    rounds = int(os.environ.get("ROUNDS", "9"))
    pin = os.environ.get("NO_TASKSET", "") == ""
    samples = {}
    meta = {}
    load_before = loadavg()
    for rep in range(repeats):
        for r in range(rounds):
            entries, order = run_once(pin)
            if (r + rep) % 2 == 1:
                order = list(reversed(order))
            for name in order:
                iters, ns = entries[name]
                meta[name] = iters
                samples.setdefault(name, []).append(ns / iters)
    load_after = loadavg()
    raw_dir = os.environ.get("BENCH_RAW_DIR")
    if raw_dir:
        os.makedirs(raw_dir, exist_ok=True)
        with open(os.path.join(raw_dir, "full_bench_raw.tsv"), "w") as f:
            f.write("entry\titers\tns_per_op_samples\n")
            for name, vals in samples.items():
                f.write(f"{name}\t{meta[name]}\t"
                        + ",".join(f"{v:.6f}" for v in vals) + "\n")
    print(f"Runs: {repeats} x {rounds} alternating passes = "
          f"{repeats * rounds} samples/entry; taskset -c 0; "
          f"host load before {load_before} / after {load_after}")
    print()
    print("| entry | iters | median ns/op | min ns/op | ops/s (median) | notes |")
    print("| --- | ---: | ---: | ---: | ---: | --- |")
    notes = {
        "cabi_call_unary": "C ABI client+server unary call handles, no transport",
        "cabi_stream_100": "bidi call handles, 100 messages each way per op",
        "cabi_large64k": "64 KiB call send_message encode (identity)",
        "cabi_compress_gzip_4k": "zlib gzip compress 4 KiB via C ABI",
        "cabi_decompress_gzip_4k": "zlib gzip decompress 4 KiB via C ABI",
        "cabi_metadata_build_validate": "meta_new/add x7/serialize/request header validate",
        "cabi_cancel": "call new+begin_request+cancel+take_rst+free",
        "cabi_deadline": "call new+begin_request+set_timeout+check_expired+free",
        "cabi_status_details": "parse status/message/details/code from trailers meta",
        "h2_unary_echo": "in-memory libanhttp2 pair unary echo round trip",
        "h2_stream_10": "in-memory H2 server-streaming echo, 10 messages per call",
        "h2_large64k_echo": "in-memory H2 unary echo with 64 KiB message",
        "h2_multiplex_8": "8 concurrent unary calls per batched op on one H2 connection",
        "h2_ping": "H2 keepalive PING -> PING ACK round trip",
    }
    meds = {}
    for name, vals in samples.items():
        med = statistics.median(vals)
        mn = min(vals)
        meds[name] = med
        ops = 1e9 / med if med > 0 else 0
        print(f"| {name} | {meta[name]} | {med:.1f} | {mn:.1f} | {ops:.0f} | {notes.get(name, '')} |")
    print()
    print("Internal same-host baseline ratios (not independent references):")
    pairs = [
        ("h2_unary_echo", "cabi_call_unary", "H2 adapter unary / C ABI call unary"),
        ("h2_large64k_echo", "cabi_large64k", "H2 64 KiB echo / C ABI 64 KiB send"),
        ("h2_stream_10", "cabi_stream_100", "H2 10-msg stream / C ABI 100-msg batch"),
    ]
    for a, b, label in pairs:
        if a in meds and b in meds:
            ratio = meds[a] / meds[b]
            norm = meds[a] / (meds[b] / 10.0) if a == "h2_stream_10" else ratio
            print(f"- {label}: raw {ratio:.2f}x, normalized {norm:.2f}x "
                  f"({a}={meds[a]:.1f} ns/op, {b}={meds[b]:.1f} ns/op)")
    missing = [n for n in notes if n not in samples]
    if missing:
        print("missing entries:", ", ".join(missing), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
