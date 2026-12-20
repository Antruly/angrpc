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

## Round 3 optimization summary

Round 3 (this change) keeps the protocol semantics and benchmark workloads
unchanged while optimizing the hot paths in AnLang:

- **Schema/field metadata compilation.** `schema.anl` now compiles each field's
  tag, wire/kind/sign flags and per-message `simple`/`flat` eligibility once at
  load time. Field records grow from 16 to 20 `u32` slots and message records
  carry a compiled flags word.
- **Compact message handles and fast protobuf paths.** Handles cache a packed
  field start/count, up to eight compiled field-plan words, and a direct plan
  lookup table for field numbers 1..8. Proto3 messages whose fields are all
  32-bit scalars (`int32`, `uint32`, `bool`, `enum`, `sint32`, `float`,
  `fixed32`, `sfixed32`) use compact two-slot records (with a single-word packed
  form for small non-default values). Encode appends directly into the caller's
  bytes buffer; decode parses scalar wire values into compact records and is
  inlined into the single-message fast path. Flat scalar/string/bytes messages
  use a position-based overwrite encoder for `pb_encode_to_buffer`, copying
  large payloads through `bytes.copy_from_str` (`llvm.memmove`) and caching the
  computed encoded size until the handle is mutated.
- **Bulk framing and compact events.** Complete uncompressed frames starting at
  a frame boundary take a bulk path in `grpc_message_frames` that validates
  headers/limits in one pass and writes one stored complete event per frame;
  `msg_start` events are synthesized by accessors. Event pins are shared per
  input buffer, the parser caches fast-path eligibility and a saturated limit,
  tiny frame helpers are `inline`, and `grpc_frame_encode_to_buffer` has a
  direct small-frame write path.
- **Streaming.** `stream_100_messages` benefits from the bulk framing path,
  compact event synthesis, inlined small-message decode/encode fast paths and
  the buffer encode fast paths above.

## Round 2 results (before this change; 3 × 15 alternating rounds, median / min ns per operation)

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

## Round 3 results (3 × 15 alternating rounds, median / min ns per operation)

Command: `make build-bench && ./tests/bench/run_bench.sh` (the same protocol,
iterations and checksums as Round 2; `run_bench.sh` still caps virtual memory
at 2 GiB and each binary has a 30 s timeout). The round 3 run was collected on
a shared host with load average around 6–7, so absolute median values are
inflated and noisy relative to Round 2; ratio columns (`C++ / angrpc`) are the
primary comparison and the min column is closer to isolated runs.

| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++ / native | C++ / baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 60.5 / 45.8 | 29.7 / 15.0 | 30.8 / 15.7 | 2.04x | 1.96x |
| sumreq_encode | 200000 | 27.7 / 12.3 | 12.3 / 5.5 | 10.7 / 5.5 | 2.25x | 2.60x |
| sumreply_decode | 200000 | 42.4 / 30.0 | 23.7 / 9.0 | 15.7 / 9.0 | 1.79x | 2.70x |
| sumreply_encode | 200000 | 26.4 / 11.4 | 4.3 / 3.9 | 4.5 / 3.9 | 6.21x | 5.90x |
| large64k_encode | 300 | 2165.6 / 1991.6 | 2135.0 / 1933.6 | 2080.2 / 1923.0 | 1.01x | 1.04x |
| large64k_decode | 300 | 2224.2 / 2020.0 | 114.7 / 106.6 | 117.7 / 107.4 | 19.39x | 18.90x |
| large1m_encode | 30 | 114602.5 / 42388.4 | 84090.6 / 41099.2 | 121344.5 / 41360.5 | 1.36x | 0.94x |
| large1m_decode | 30 | 48204.0 / 41537.0 | 153.0 / 119.3 | 159.2 / 131.6 | 315.13x | 302.79x |
| framing_encode | 500000 | 2.1 / 2.0 | 2.1 / 1.9 | 2.0 / 1.8 | 1.02x | 1.09x |
| framing_decode | 500000 | 0.5 / 0.4 | 41.2 / 34.8 | 38.6 / 30.5 | 0.01x | 0.01x |
| unary_pb_frame (C++ only) | 100000 | 106.0 / 65.7 | - | - | - | - |
| unary_roundtrip (angrpc only) | 100000 | - | 397.9 / 362.0 | 411.9 / 364.1 | - | - |
| stream_100_messages | 1000 | 6556.0 / 3355.7 | 4781.0 / 1761.7 | 4887.7 / 1832.8 | 1.37x | 1.34x |
| timeout_parse | 500000 | - | 9.9 / 3.8 | 8.3 / 3.9 | - | - |
| status_parse | 200000 | - | 25.8 / 10.8 | 26.0 / 10.6 | - | - |

A quieter 1 × 5-round check of the same binaries before the host load rose
gave `sumreq_decode` 2.03x, `sumreq_encode` 2.18x, `sumreply_decode` 2.56x,
`sumreply_encode` 2.90x, `framing_encode` 1.05x, `framing_decode` 0.02x, and
`stream_100_messages` 1.75x (medians); the round 3 ratio columns above are
consistent with those except for the shared-host scheduling noise.

Derived throughput for the large entries (median ns → MB/s):

| entry | libprotobuf C++ MB/s | angrpc native MB/s | Note |
| --- | ---: | ---: | --- |
| large64k_encode | 30 | 31 | both copy/encode a 64 KiB payload (memcpy-bound) |
| large64k_decode | 29 | 571 | angrpc returns a zero-copy span; C++ copies blob into `std::string` |
| large1m_encode | 9 | 12 | both copy/encode 1 MiB payload; noisy run, memcpy-bound |
| large1m_decode | 22 | 6,855 | angrpc is an O(1) span view (no blob copy); C++ copies 1 MiB |

## Goal assessment

1. **Functional alignment (met).** `pb_test` remains 5225 cases with
   `mismatches=0`; `grpc_test` remains 962 checks with 0 failures; both logic
   suites pass. See [`COMPLIANCE.md`](COMPLIANCE.md).
2. **Round 3 performance targets** (per-entry target ≥1.5–2× faster than
   libprotobuf C++; framing/large entries judged against their references):

| entry | C++ / angrpc native (Round 3 median) | ≥1.5x? | Notes |
| --- | ---: | --- | --- |
| sumreq_decode | 2.04x | yes | 0.98x before |
| sumreq_encode | 2.25x | yes | 0.51x before |
| sumreply_decode | 1.79x | yes | 1.16x before |
| sumreply_encode | 6.21x (noisy; quieter run 2.90x) | yes | 0.82x before |
| large64k_decode | 19.39x | yes (zero-copy span, not like-for-like) | 20.40x before |
| large1m_decode | 315.13x | yes (zero-copy span, not like-for-like) | 365.94x before |
| stream_100_messages | 1.37x median / 1.91x min; 1.75x quieter run | borderline | 0.39x before |
| large64k_encode | 1.01x | no (copy-bound) | 0.66x before |
| large1m_encode | 1.36x median / 1.03x min | no (copy-bound, noisy) | 0.81x before |
| framing_encode | 1.02x | no (parity with trivial memcpy reference) | 0.37x before |
| framing_decode | 0.01x | no (trivial header-read reference) | 0.01x before |

**Why the remaining entries are not 1.5x.** Large-message encode is
`memcpy`-bound: after the fast paths both angrpc (`bytes.copy_from_str` →
`llvm.memmove`) and libprotobuf (`SerializeToArray` → `memcpy`) spend almost
all time copying the payload; the measured times are at parity and cannot
reach 1.5× without a faster copy primitive than the C library. `framing_encode`
is already at parity with the minimal C++ header+`memcpy` reference, and
`framing_decode` is compared against a 0.4–0.5 ns reference that only reads
five header bytes; angrpc must also parse the frame, validate flags and limits,
pin the payload, and materialise an event (the optimized path is ~2.5× faster than Round 2 in quiet runs, but it cannot
be 1.5× faster than a trivial header load).

**Phase 2: not measured.** This remains a sans-IO protocol layer without
HTTP/2/HPACK/TLS/sockets or an event loop, so full gRPC server leaderboard
entries (ntex / Proa / araara) are not directly comparable. The optional
`anhttp2` integration was not built.

## Bottleneck analysis (after Round 3)

- **Small-message decode (2.04× / 1.79×).** The schema compiles field tag,
  kind and flag metadata; handles cache field start/count, up to eight field
  plan words and a direct field-number-to-plan table for numbers 1..8.
  Proto3 32-bit scalar messages decode into compact two-slot records (small
  values use a single packed word). `pb_decode`/`pb_decode_with_limits`/
  `pb_decode_simple_attempt` are inlined so the scalar fast path is straight-line
  code and avoids materialising the intermediate result fields where unused.
- **Small-message encode (2.25× / 6.21×).** Simple handles store the same
  compact records; encode reads each record in one `vec.get_u32`, packs
  one-byte tag+varint pairs through `bytes.append2_u8` directly into the
  caller buffer, and skips the schema lookup. Flat scalar/string/bytes
  messages write at offsets with a cached encoded size and use
  `bytes.copy_from_str`/`store_u64_le`/`set_u8`.
- **Large encode (1.01× / 1.36×).** Still copy-bandwidth-bound. The overwrite
  path avoids the old AnLang byte-copy loop and uses `llvm.memmove`, but both
  libraries now spend the time in the same memory copy. Verified on this host
  with a standalone copy microbenchmark: 64 KiB `memmove` ≈1.5–1.7 µs versus
  the measured ≈2.0 µs encode time (the remainder is buffer/field bookkeeping
  and cache effects).
- **Framing decode (0.01× vs trivial reference).** Round 3 added a bulk
  uncompressed-frame fast path (single pass header/length check, limit cache,
  shared payload pin, one stored complete event per frame with synthesized
  `msg_start`), removed the per-frame event loop for complete streams, and
  inlined the tiny parser helpers. This reduced the Report's 48 ns/frame to
  ~20 ns in a quiet run (median 41 ns under host load). The remaining gap is
  inherent: the C++ reference only reads a 5-byte header; angrpc validates
  flags, length and limits, pins the input, writes an event record and returns
  a span via its API.
- **Stream of 100 messages.** Bulk framing + compact events + inline
  small-message decode/encode reduce per-message work to a few compact record
  accesses and event reads; remaining cost is per-message vector access checks
  and event payload slice creation. Ratio improved from 0.39× to 1.37–1.75×
  depending on host load.
- **Unary roundtrip (223→ ~180 ns quiet / 398 ns loaded).** Benefits from the
  same framing/decode/encode paths; metadata validation still scans flattened
  metadata byte-by-byte and is the largest remaining component.
- **No new Core primitives were missing for these optimizations.** The round 2
  wish list's `bytes.copy_from_str`, `bytes.store_u64_le/load_u64_le`,
  `bytes.append2_u8`, `vec.set_u32_2/3`, `vec.write_u32_5`, and
  `bytes.reserve` covered the hot paths. A vector 64-bit load/store or
  unchecked `vec.get_u32` would further reduce per-record bounds checks, but
  the current snapshot has no such vector primitive.

## Known limitations and unverified items

- No `anhttp2` HPACK/HTTP2 end-to-end unary benchmark; no HTTP/2 frame
  multiplexing or TLS.
- No direct runner against HttpArena leaderboard servers; Phase 2 is unmeasured.
- The round 3 3 × 15 run was collected on a shared host with load average ~6–7;
  small-message absolute medians are inflated and vary by ~2× across runs, so
  ratio columns and min values are more stable. The docs record the observed
  run verbatim rather than smoothing it.
- `libprotobuf` timings use `-O3 -march=native` with clang++ 18; angrpc uses the
  AnLang toolchain's `-O3` wrapper (`ANLANG_CLANG=scripts/clang_o3.sh`).
- No callgrind numbers are claimed in this document for Round 3 beyond the
  isolated checks used to guide implementation (an earlier callgrind profile
  was used during development; the final table is wall-clock median/min from
  the alternating harness).
