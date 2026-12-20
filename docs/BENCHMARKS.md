# angrpc Benchmark Report

## Environment and compiler flags

- Machine: Intel(R) Core(TM) Ultra 5 125H (Linux 6.14.0-37-generic, x86_64)
- clang / clang++: Ubuntu clang 18.1.3 (1ubuntu1)
- libprotobuf reference: 3.21.12 (`protoc --version` → `libprotoc 3.21.12`,
  C++ headers/libraries under `/home/zwy/projects/wsrpc-refs/protobuf`)
- Python oracle/harness: `/usr/bin/python3.12` with protobuf 4.21.12 from the
  same reference tree
- AnLang toolchain snapshot: `/home/zwy/projects/wsrpc-refs/toolchain/anlangc`
  (0.1.0) with stdlib `/home/zwy/projects/wsrpc-refs/toolchain/std`

Compilation (`make build-bench`):

| Binary | Source | Compiler flags |
| --- | --- | --- |
| `build/bench_pb` | `tests/bench/bench_pb.cpp` + generated `benchmark.pb.cc`, `complex.pb.cc` | `clang++ -O3 -march=native -std=c++17 -lprotobuf -lz -lpthread` |
| `build/bench_angrpc` | `tests/bench/bench_angrpc.anl` | `anlangc build --cpu native` with `ANLANG_CLANG=scripts/clang_o3.sh` (replaces `-O2` with `-O3`, keeps `--cpu`'s `-march=`) |
| `build/bench_angrpc_baseline` | same | `anlangc build --cpu baseline` with the same wrapper |

## Workloads

All programs load the same schemas (`build/schemas/benchmark.pb` and
`complex.pb`) generated from `tests/proto/`. Message bytes are identical
across the C++ and AnLang programs.

| Entry | What is measured |
| --- | --- |
| `sumreq_decode` | `benchmark.SumRequest` (`a=1,b=2`, 4 bytes): parse from bytes (C++ `ParseFromArray` / angrpc `pb_decode`) |
| `sumreq_encode` | encode `SumRequest` to bytes (C++ `SerializeToArray` / angrpc `pb_encode_to_buffer`) |
| `sumreply_decode` | `benchmark.SumReply` (`result=3`, 2 bytes): parse |
| `sumreply_encode` | encode `SumReply` |
| `large64k_encode` | `test.Inner` with `id=7`, `label="bench"`, 64 KiB `bytes` blob: encode |
| `large64k_decode` | same message: decode |
| `large1m_encode` | same with 1 MiB blob: encode |
| `large1m_decode` | same with 1 MiB blob: decode |
| `framing_encode` | 5-byte gRPC frame for a 2-byte `SumReply` payload: build frame (angrpc `grpc_frame_encode_to_buffer`; C++ minimal header+memcpy reference) |
| `framing_decode` | parse one frame into an event/span (angrpc `grpc_message_frames` + event access; C++ minimal 5-byte header read) |
| `unary_pb_frame` (C++ only) | 5-byte frame parse + protobuf `SumRequest` decode + `SumReply` encode + frame build (no headers/trailers) |
| `unary_roundtrip` (angrpc only) | request metadata validation + frame parse to event + `pb_decode` + set/encode response + frame encode + status trailer parse |
| `stream_100_messages` | 100 `SumReply` frames in one buffer: reset parser + frame-all + decode + encode each message |
| `timeout_parse` (angrpc only) | `grpc_timeout_parse("100m")` (input loaded from `tests/bench/timeout_100m.txt` at runtime to prevent constant folding) |
| `status_parse` (angrpc only) | `grpc_status_parse` on a `grpc-status: 0` trailers metadata list |

## Measurement protocol

- CPU pinning: `taskset -c 0`.
- Per binary invocation: built-in warmup (2000 iterations for small entries,
  50/20 for large/stream, 5000 for timeout/status) then one
  `entry <name> iters <n> ns <elapsed>` line per entry; the C++ and AnLang
  programs also print a checksum line and use memory/loop barriers so the
  optimizer cannot hoist or delete the timed work.
- Outer driver (`tests/bench/run_bench.sh` → `tests/bench/run_bench.py`):
  runs the three binaries in alternating forward/reverse order for `ROUNDS=15`
  rounds across `REPEATS=3` passes (**45 samples per tool/entry**). Each sample
  is converted to ns per operation; reported values are **median / min** over
  the 45 samples.
- Memory/process safety: `run_bench.sh` sets `ulimit -S -v 2097152`, and each
  subprocess run has a 30 s timeout (`BENCH_TIMEOUT`).
- Ratio columns are `libprotobuf C++ / angrpc` (larger than 1 means angrpc is
  faster for that entry).

Command:

```sh
make build-bench
./tests/bench/run_bench.sh
```

## Final results (3 × 15 alternating rounds, median / min ns per operation)

| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++ / native | C++ / baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 25.4 / 23.5 | 26.1 / 25.2 | 26.7 / 25.4 | 0.98x | 0.95x |
| sumreq_encode | 200000 | 10.5 / 9.9 | 20.8 / 19.8 | 21.0 / 19.9 | 0.51x | 0.50x |
| sumreply_decode | 200000 | 19.7 / 17.6 | 17.0 / 16.0 | 17.0 / 16.2 | 1.16x | 1.16x |
| sumreply_encode | 200000 | 10.2 / 9.1 | 12.4 / 11.9 | 12.5 / 11.8 | 0.82x | 0.81x |
| large64k_encode | 300 | 1733.6 / 1657.0 | 2614.5 / 2496.5 | 2609.3 / 2482.5 | 0.66x | 0.66x |
| large64k_decode | 300 | 1813.1 / 1692.0 | 88.9 / 80.6 | 86.7 / 77.5 | 20.40x | 20.91x |
| large1m_encode | 30 | 38852.5 / 35031.4 | 48261.9 / 44371.8 | 48295.3 / 44753.2 | 0.81x | 0.80x |
| large1m_decode | 30 | 36947.3 / 34923.0 | 101.0 / 89.7 | 99.3 / 86.6 | 365.94x | 372.08x |
| framing_encode | 500000 | 1.7 / 1.6 | 4.6 / 4.1 | 4.5 / 4.0 | 0.37x | 0.37x |
| framing_decode | 500000 | 0.4 / 0.4 | 48.3 / 46.0 | 46.4 / 44.4 | 0.01x | 0.01x |
| unary_pb_frame (C++ only) | 100000 | 39.7 / 37.3 | - | - | - | - |
| unary_roundtrip (angrpc only) | 100000 | - | 232.7 / 222.6 | 229.2 / 219.3 | - | - |
| stream_100_messages | 1000 | 2818.1 / 2695.2 | 7266.6 / 6799.3 | 7156.0 / 6719.8 | 0.39x | 0.39x |
| timeout_parse | 500000 | - | 3.3 / 3.1 | 3.4 / 3.3 | - | - |
| status_parse | 200000 | - | 9.5 / 8.7 | 9.7 / 8.9 | - | - |

Derived throughput for the large entries (payload bytes / median ns × 1000;
paths are not directly equivalent, see notes):

| entry | libprotobuf C++ MB/s | angrpc native MB/s | Note |
| --- | ---: | ---: | --- |
| large64k_encode | 37,802 | 25,067 | both copy/encode 64 KiB payload |
| large64k_decode | 36,153 | 737,187 | angrpc returns a zero-copy span; C++ copies blob into `std::string` |
| large1m_encode | 26,985 | 21,727 | both copy/encode 1 MiB payload |
| large1m_decode | 28,382 | 10,381,931 | angrpc is O(1) span view (no blob copy); C++ copies 1 MiB |

## Goal assessment

The user-requested targets were:

1. **Phase 1:** functional alignment with official protobuf + gRPC semantics
   and a large performance lead over libprotobuf C++ (target ≥1.5–2× or as
   high as possible).
2. **Phase 2:** 30% faster than the HttpArena gRPC leaderboard top
   (ntex / Proa / araara etc.).

**Functional alignment: met.** See [`COMPLIANCE.md`](COMPLIANCE.md)
(5223 protobuf differential cases with 0 mismatches; 962 gRPC checks with 0
failures; logic suites pass).

**Phase 1 performance: partially met / not met overall.**

- `sumreply_decode` is 1.16× faster than libprotobuf C++; `sumreq_decode` is
  within 2% (0.98×). Small/message encode is slower (0.51–0.82×), large encode
  is 0.66–0.81×, framing and 100-message stream are 0.37–0.39× (or 0.01× for
  framing decode against the trivial C++ header reference).
- Large-payload decode is much faster (20× / 366×) **because angrpc is
  zero-copy**: it validates field framing and returns a span into the input,
  whereas libprotobuf copies the `bytes` payload into a `std::string`. This is
  a real API advantage for callers that can consume spans, but it is not a
  like-for-like copy-throughput comparison.
- The C++ `unary_pb_frame` (39.7 ns) and angrpc `unary_roundtrip` (232.7 ns)
  rows are not directly comparable: the angrpc row includes request header
  validation, event extraction, and status trailer parsing.

**Phase 2: not measured / not met.** This repository is a sans-IO protocol
layer without HTTP/2 framing, TLS, sockets, or a server event loop, so the
leaderboard implementations (full gRPC servers) cannot be run against these
entries directly. No end-to-end HTTP/2/HPACK benchmark (optional `anhttp2`
integration) was performed. The `unary_roundtrip` entry gives a protocol-layer
lower-bound proxy only.

## Bottleneck analysis

- **Small-message encode/decode.**
  - libprotobuf generates thin C++ classes whose fields live in struct slots;
    parsing two varints is a few branches and stores. angrpc handles are a
    generic `std::vec<u32>` record table; each field appends 12 `u32` words via
    `pb_append_record` (12 `vec.push_u32` calls with capacity checks) and decode
    resets the vector length each message. The scalar fast path avoids most
    dispatch but still materialises records.
  - Encode walks schema fields and scans records for each field (O(fields ×
    records)); for `SumRequest` this is still a small constant but costs
    branches and indexing compared with direct field stores.
- **Large encode (0.66–0.81×).** `pb_encode_to_buffer` copies the 64 KiB / 1 MiB
  payload through AnLang `bytes.append_range`/slice operations and resets the
  buffer each iteration; C++ `SerializeToArray` is a tuned `memcpy` path.
  Throughput is cache-bandwidth-bound (21–25 GB/s vs 27–38 GB/s).
- **Framing decode (48 ns vs 0.4 ns).** The C++ "reference" is just reading a
  5-byte header from memory; angrpc parses through `grpc_message_frames`,
  clears/creates an event record in a `u32` vec, and accesses payload via a
  pinned string span. Most helpers in `grpc_frame.anl` (e.g. `gf_get`/`gf_set`)
  are not yet marked `inline`, and the event table layout costs several vec
  accesses per frame.
- **Stream of 100 messages (0.39×).** Dominated by per-message frame/event
  handling and the same small-message decode/encode overhead repeated 100
  times (the C++ loop parses/serializes concrete classes directly).
- **`unary_roundtrip` (232.7 ns).** Sum of metadata parsing/validation, frame
  parse to event, protobuf decode/encode, frame encode, and status trailer
  parse; no single operation dominates, and metadata validation scans
  flattened metadata strings byte-by-byte.
- **`timeout_parse` 3.3 ns and `status_parse` 9.5 ns** show that small
  standalone protocol helpers are fast; the gap is concentrated in the
  generic record/event container paths and in the fact that the baseline is
  generated C++ struct code.

## Known limitations and unverified items

- No `anhttp2` HPACK/HTTP2 end-to-end unary benchmark; no HTTP/2 frame
  multiplexing or TLS.
- No direct runner against HttpArena leaderboard servers; Phase 2 is unmeasured.
- No callgrind/perf instruction counts were collected for this round; the
  bottleneck notes are based on harness structure and measured timings.
- Benchmark noise on this machine is significant across runs (small-message
  medians can move by ~10%); the table is the median/min of 45 alternating
  samples from one reference run.
- `libprotobuf` timings use `-O3 -march=native` with clang++ 18; angrpc uses the
  AnLang toolchain's `-O3` wrapper. Different compilers/backends mean the
  comparison is compiler-to-compiler as well as implementation-to-implementation.
