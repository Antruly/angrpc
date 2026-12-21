#!/usr/bin/env python3
"""Alternating benchmark driver: libprotobuf C++ vs angrpc native/baseline.

Runs build/bench_pb, build/bench_angrpc and build/bench_angrpc_baseline in
alternating order for ROUNDS rounds across REPEATS passes, pinned with
`taskset -c 0` when available, and reports median/min ns per entry.
"""
import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOLS = [
    ("libprotobuf", os.environ.get("BENCH_PB", os.path.join(ROOT, "build", "bench_pb"))),
    ("angrpc_native", os.environ.get("BENCH_ANGRPC", os.path.join(ROOT, "build", "bench_angrpc"))),
    ("angrpc_baseline", os.environ.get("BENCH_ANGRPC_BASELINE",
                                       os.path.join(ROOT, "build", "bench_angrpc_baseline"))),
]
ENV = dict(os.environ)
env_ld = ENV.get("LD_LIBRARY_PATH", "")
proto_lib = os.environ.get("PROTOBUF_LIB",
                           "/home/zwy/projects/wsrpc-refs/protobuf/usr/lib/x86_64-linux-gnu")
if proto_lib not in env_ld:
    ENV["LD_LIBRARY_PATH"] = proto_lib + ((":" + env_ld) if env_ld else "")


def run_one(path, pin):
    cmd = (["taskset", "-c", "0"] if pin else []) + [path]
    timeout = float(os.environ.get("BENCH_TIMEOUT", "30"))
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT, env=ENV,
                           timeout=timeout)
    except subprocess.TimeoutExpired:
        raise SystemExit("bench timed out after %.0fs: %s" % (timeout, path))
    if p.returncode != 0:
        raise SystemExit("bench failed %s: %s" % (path, p.stderr[:400]))
    res = {}
    order = []
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) == 6 and parts[0] == "entry":
            name, iters, ns = parts[1], int(parts[3]), int(parts[5])
            res[name] = ns * 1.0 / iters
            order.append((name, iters))
    return res, order


def main():
    rounds = int(os.environ.get("ROUNDS", "15"))
    repeats = int(os.environ.get("REPEATS", "3"))
    pin = os.environ.get("NO_TASKSET", "") == ""
    for name, path in TOOLS:
        if not os.path.exists(path):
            raise SystemExit("missing benchmark binary %s (%s); run `make build-bench`" % (name, path))
    names = [t[0] for t in TOOLS]
    samples = {}
    meta = {}
    try:
        load_before = open("/proc/loadavg").read().strip()
    except OSError:
        load_before = "unknown"
    for rep in range(repeats):
        for r in range(rounds):
            seq = names if (r + rep) % 2 == 0 else list(reversed(names))
            for name in seq:
                path = dict(TOOLS)[name]
                res, order = run_one(path, pin)
                for n, iters in order:
                    meta[n] = iters
                    samples.setdefault(n, {}).setdefault(name, []).append(res[n])
    try:
        load_after = open("/proc/loadavg").read().strip()
    except OSError:
        load_after = "unknown"
    raw_dir = os.environ.get("BENCH_RAW_DIR")
    if raw_dir:
        os.makedirs(raw_dir, exist_ok=True)
        with open(os.path.join(raw_dir, "main_bench_raw.tsv"), "w") as f:
            f.write("entry\ttool\titers\tns_per_op_samples\n")
            for n in meta:
                for tool in names:
                    vals = samples.get(n, {}).get(tool, [])
                    if vals:
                        f.write("%s\t%s\t%d\t%s\n" % (
                            n, tool, meta[n], ",".join("%.6f" % v for v in vals)))
    print("Runs: %d x %d alternating rounds = %d samples per tool/entry "
          "(median / min ns per entry, taskset -c 0); host load before %s / after %s"
          % (repeats, rounds, repeats * rounds, load_before, load_after))
    print()
    print("| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/angrpc native | C++/angrpc baseline |")
    print("| --- | ---: | ---: | ---: | ---: | ---: | ---: |")
    for n in meta:
        cells = []
        med = {}
        for tool in names:
            vals = samples[n].get(tool)
            if not vals:
                cells.append("-")
                med[tool] = None
                continue
            m = statistics.median(vals)
            med[tool] = m
            cells.append("%.1f / %.1f" % (m, min(vals)))
        cpp = med.get("libprotobuf")
        an = med.get("angrpc_native")
        ab = med.get("angrpc_baseline")
        rn = ("%.2fx" % (cpp / an)) if (cpp and an) else "-"
        rb = ("%.2fx" % (cpp / ab)) if (cpp and ab) else "-"
        print("| %s | %d | %s | %s | %s | %s | %s |" % (
            n, meta[n], cells[0], cells[1], cells[2], rn, rb))
    return 0


if __name__ == "__main__":
    sys.exit(main())
