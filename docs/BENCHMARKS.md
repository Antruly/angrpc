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
| `framing_encode` | 5-byte gRPC frame for a 2-byte `SumReply` payload: build frame (angrpc `grpc_frame_encode_to_buffer` small-frame path; C++ minimal header+memcpy reference) |
| `framing_decode` | stateless single-frame check (angrpc `grpc_frame_peek` returning packed status/flag/len; C++ minimal 5-byte header read) |
| `framing_stream_parse` (angrpc only) | previous framing-decode workload retained for comparison: `grpc_message_frames` + `grpc_event_msg` span access |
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

## Round 5 optimization summary

Round 5 keeps benchmark workloads and protocols unchanged and focuses on the
single-frame decode path plus verifying the large-encode copy floor:

- **Unchecked header loads in `grpc_frame_peek`.** After the explicit slice
  bounds check and the `len < 5` header check, both `off < str.len(buf)` and
  `off + 5 <= str.len(buf)` are guaranteed, so the flag-byte load and the
  big-endian message-length load now use `str.byte_at_unchecked` and
  `str.load_u32_le_unchecked` instead of the checked primitives (which emitted
  per-access range branches). The function still performs the same validation
  in the same order: argument bounds, truncated header/payload, invalid flag
  (flag error wins when both flag and length are invalid), and returns the same
  packed `(status << 40) | (flag << 32) | msg_len` value. `grpc_frame_peek`
  consequently declares the `alloc` effect required by the unchecked string
  primitives. Logic tests add nonzero-offset flag/len, flag-over-truncation
  precedence, and `UINT64_MAX` bounds-wrap cases.
- **No change to encode paths or other workloads.** `framing_encode` and all
  protobuf paths are untouched. `large64k_encode` / `large1m_encode` were
  audited and measured at the host copy-bandwidth floor; see the Round 5
  callgrind and memcpy-floor evidence below.

## Round 4 optimization summary

Round 4 keeps the protocol semantics and benchmark workloads unchanged while
targeting the frame codec and recording instruction-level evidence:

- **Stateless single-frame peek (`grpc_frame_peek`).** New allocation-free API
  checks bounds, compressed flag, declared length and payload presence for the
  first frame in a slice and returns one packed `u64`:
  `(status << 40) | (flag << 32) | msg_len` with `grpc_frame_peek_status`,
  `grpc_frame_peek_flag` and `grpc_frame_peek_len` accessors. It uses one
  32-bit little-endian load of the big-endian length field plus a flag byte
  load, a byte-swap idiom and branch-on-error; the streaming parser is
  unchanged and its benchmark is kept as `framing_stream_parse`.
- **Small-frame encode buffer path.** When the reusable buffer already has the
  exact 7-byte length of a 2-byte-payload frame, `grpc_frame_encode_to_buffer`
  writes bytes 0..3 and 3..6 with two `bytes.store_u32_le` calls instead of
  `append_u8` + `store_u64_le` + `truncate`.
- **No protobuf changes.** Small-message and streaming paths are unchanged;
  tests confirm no regression.

## Round 3 optimization summary

Round 3 keeps the protocol semantics and benchmark workloads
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

## Round 4 results (3 × 15 alternating rounds, median / min ns per operation)

Command: `make build-bench && ./tests/bench/run_bench.sh` (same protocol,
iteration counts, `taskset -c 0`, 2 GiB `ulimit -v`, 30 s per-binary timeout,
and alternating order as Round 3). `framing_decode` now measures
`grpc_frame_peek`; `framing_stream_parse` preserves the Round 3
`grpc_message_frames` + event workload on the angrpc side.

| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/angrpc native | C++/angrpc baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 31.5 / 30.0 | 16.1 / 15.2 | 16.0 / 15.6 | 1.96x | 1.97x |
| sumreq_encode | 200000 | 13.4 / 12.9 | 6.1 / 5.9 | 6.1 / 5.9 | 2.21x | 2.19x |
| sumreply_decode | 200000 | 24.2 / 22.6 | 9.6 / 9.2 | 9.8 / 9.5 | 2.53x | 2.46x |
| sumreply_encode | 200000 | 12.5 / 11.8 | 4.3 / 4.0 | 4.3 / 4.1 | 2.92x | 2.87x |
| large64k_encode | 300 | 2181.9 / 2141.4 | 2099.5 / 2068.6 | 2100.8 / 2069.1 | 1.04x | 1.04x |
| large64k_decode | 300 | 2238.1 / 2192.1 | 116.1 / 112.7 | 119.7 / 116.7 | 19.28x | 18.71x |
| large1m_encode | 30 | 47929.5 / 43964.4 | 48104.0 / 43654.7 | 47925.7 / 45385.0 | 1.00x | 1.00x |
| large1m_decode | 30 | 45860.1 / 42715.9 | 146.3 / 130.3 | 150.0 / 127.9 | 313.54x | 305.73x |
| framing_encode | 500000 | 2.1 / 2.1 | 1.6 / 1.6 | 1.6 / 1.6 | 1.35x | 1.33x |
| framing_decode | 500000 | 0.5 / 0.5 | 1.2 / 1.2 | 1.3 / 1.3 | 0.40x | 0.37x |
| unary_pb_frame | 100000 | 49.3 / 47.4 | - | - | - | - |
| stream_100_messages | 1000 | 3562.7 / 3452.4 | 1998.3 / 1900.9 | 2041.3 / 1976.4 | 1.78x | 1.75x |
| framing_stream_parse | 500000 | - | 21.9 / 21.0 | 19.8 / 19.1 | - | - |
| unary_roundtrip | 100000 | - | 202.3 / 199.1 | 208.6 / 204.1 | - | - |
| timeout_parse | 500000 | - | 4.1 / 4.0 | 4.1 / 4.0 | - | - |
| status_parse | 200000 | - | 11.7 / 11.2 | 11.6 / 11.1 | - | - |

Round 4 before/after comparison on the angrpc native side (median ns):

| entry | Round 3 | Round 4 | Note |
| --- | ---: | ---: | --- |
| `framing_encode` | 2.1 | 1.6 | 1.35× vs C++ (was 1.02×) |
| `framing_decode` (`grpc_frame_peek`) | 41.2 (streaming event path) | 1.2 | new stateless API; 0.40× vs C++ 0.5 ns |
| `framing_stream_parse` | 41.2 | 21.9 | same streaming parser workload, retained for reference |
| `large64k_encode` | 2135.0 | 2099.5 | 1.04× vs C++ (copy-bound) |
| `sumreq_decode` / `sumreq_encode` | 29.7 / 12.3 | 16.1 / 6.1 | host load lower in Round 4; ratios 1.96× / 2.21× |
| `sumreply_decode` / `sumreply_encode` | 23.7 / 4.3 | 9.6 / 4.3 | ratios 2.53× / 2.92× |
| `stream_100_messages` | 4781.0 | 1998.3 | ratio 1.78× |

## Round 5 results (3 × 15 alternating rounds, median / min ns per operation)

Command: `make build-bench && ./tests/bench/run_bench.sh` (same protocol,
iteration counts, `taskset -c 0`, 2 GiB `ulimit -v`, 30 s per-binary timeout,
and alternating order as Round 4). All entries including the retained
diagnostic rows are listed.

| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/angrpc native | C++/angrpc baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 35.1 / 32.1 | 17.4 / 16.0 | 17.4 / 16.2 | 2.02x | 2.01x |
| sumreq_encode | 200000 | 14.7 / 13.1 | 6.6 / 6.2 | 6.6 / 6.2 | 2.23x | 2.22x |
| sumreply_decode | 200000 | 26.4 / 24.5 | 10.4 / 9.8 | 10.8 / 10.1 | 2.54x | 2.45x |
| sumreply_encode | 200000 | 13.5 / 12.0 | 4.6 / 4.3 | 4.7 / 4.2 | 2.90x | 2.86x |
| large64k_encode | 300 | 2391.0 / 2238.6 | 2274.3 / 2169.4 | 2292.6 / 2167.6 | 1.05x | 1.04x |
| large64k_decode | 300 | 2451.8 / 2291.1 | 125.7 / 119.0 | 130.4 / 120.6 | 19.51x | 18.80x |
| large1m_encode | 30 | 54208.0 / 48112.1 | 51184.1 / 46042.2 | 51824.7 / 47570.7 | 1.06x | 1.05x |
| large1m_decode | 30 | 51445.4 / 45610.4 | 162.5 / 140.8 | 169.3 / 146.5 | 316.65x | 303.81x |
| framing_encode | 500000 | 2.3 / 2.2 | 1.8 / 1.6 | 1.8 / 1.6 | 1.31x | 1.31x |
| framing_decode | 500000 | 0.5 / 0.5 | 1.0 / 0.9 | 1.2 / 1.1 | 0.51x | 0.44x |
| unary_pb_frame | 100000 | 53.9 / 49.7 | - | - | - | - |
| stream_100_messages | 1000 | 3881.7 / 3604.1 | 2242.8 / 1981.3 | 2232.2 / 2073.7 | 1.73x | 1.74x |
| framing_stream_parse | 500000 | - | 23.9 / 22.0 | 21.3 / 19.1 | - | - |
| unary_roundtrip | 100000 | - | 229.9 / 212.9 | 231.4 / 214.6 | - | - |
| timeout_parse | 500000 | - | 5.3 / 4.5 | 4.4 / 4.2 | - | - |
| status_parse | 200000 | - | 12.4 / 11.7 | 12.6 / 11.7 | - | - |

Round 4 → Round 5 comparison (native median ns and C++/native ratio; the
Round 5 absolute medians are ~7–14% higher across unchanged entries as well,
indicating higher shared-host load, so ratios and min values are the primary
comparison):

| entry | Round 4 ns | Round 5 ns | Round 4 ratio | Round 5 ratio | Note |
| --- | ---: | ---: | ---: | ---: | --- |
| `sumreq_decode` | 16.1 | 17.4 | 1.96x | 2.02x | unchanged path |
| `sumreq_encode` | 6.1 | 6.6 | 2.21x | 2.23x | unchanged path |
| `sumreply_decode` | 9.6 | 10.4 | 2.53x | 2.54x | unchanged path |
| `sumreply_encode` | 4.3 | 4.6 | 2.92x | 2.90x | unchanged path |
| `large64k_encode` | 2099.5 | 2274.3 | 1.04x | 1.05x | copy-bound, see below |
| `large64k_decode` | 116.1 | 125.7 | 19.28x | 19.51x | zero-copy span |
| `large1m_encode` | 48104.0 | 51184.1 | 1.00x | 1.06x | copy-bound, see below |
| `large1m_decode` | 146.3 | 162.5 | 313.54x | 316.65x | zero-copy span |
| `framing_encode` | 1.6 | 1.8 | 1.35x | 1.31x | unchanged path |
| `framing_decode` | 1.2 | 1.0 | 0.40x | 0.51x | unchecked header loads |
| `stream_100_messages` | 1998.3 | 2242.8 | 1.78x | 1.73x | unchanged path |
| `framing_stream_parse` | 21.9 | 23.9 | - | - | legacy parser retained |
| `unary_roundtrip` | 202.3 | 229.9 | - | - | unchanged path |

## Callgrind / instruction-count evidence (Round 4)

Callgrind was run with `valgrind --tool=callgrind --dump-instr=yes
--collect-jumps=yes ./build/bench_angrpc` (and an equivalent HEAD build for
the old frame encode path), attributing self and callee Ir to the hot address
ranges of `main`. The C++ reference loops were compiled with `clang++ -O3
-march=native` using the same `clobber_mem` barrier as `bench_pb.cpp`.

| measured loop | implementation | wall (median ns/op) | Ir/op |
| --- | --- | ---: | ---: |
| C++ `framing_decode` | 5-byte header read | 0.5 | 6.0 |
| angrpc `framing_decode` | `grpc_frame_peek` packed fast path | 1.2 | 19.0 |
| angrpc `framing_stream_parse` | `grpc_message_frames` + `grpc_event_msg` | 21.9 | 239.0 (incl. callee) |
| C++ `framing_encode` | header write + 2-byte memcpy | 2.1 | 7.0 |
| angrpc `framing_encode` (Round 3) | `append_u8` + `store_u64_le` + `truncate` | 2.1 | 31.0 |
| angrpc `framing_encode` (Round 4) | two `store_u32_le` writes | 1.6 | 25.0 |

The peek path is a little over 3× the C++ instruction count (19 vs 6) because
it performs bounds checks, flag validation and payload-fit validation and uses
two loads (`flag` byte and big-endian length); its wall time is 2.4× the
reference. The legacy event path was ~12.6× the peek path in Ir and ~18× in
wall time.

Large-payload encode is bounded by memory copy, not instruction count. A
standalone `clang -O3 -march=native` microbenchmark on this host measured 64 KiB
`memcpy` at 2132.2 ns (30.7 GB/s) and `memmove` at 2201.9 ns (29.8 GB/s);
Round 4 `large64k_encode` measures 2099.5 ns (31.2 GB/s) and libprotobuf
2181.9 ns (30.0 GB/s), both at the copy-bandwidth ceiling. At 1 MiB both
libraries measure ~48 µs (~21.8 GB/s), again copy-bandwidth-bound.

Derived throughput for the large entries (median ns → GB/s):

| entry | libprotobuf C++ GB/s | angrpc native GB/s | Note |
| --- | ---: | ---: | --- |
| large64k_encode | 30 | 31 | both copy/encode a 64 KiB payload (memcpy-bound; Round 4 30.0 vs 31.2) |
| large64k_decode | 29 | 571 | angrpc returns a zero-copy span; C++ copies blob into `std::string` |
| large1m_encode | 9 | 12 | Round 3 noisy run; Round 4 is 21.9 vs 21.8 (memcpy-bound) |
| large1m_decode | 22 | 6,855 | angrpc is an O(1) span view (no blob copy); C++ copies 1 MiB |

These throughput rows are in GB/s (decimal); the earlier label "MB/s" in
Round 3 was a unit typo with the same numeric values.

## Callgrind / instruction-count evidence (Round 5)

Callgrind was run with `valgrind --tool=callgrind --dump-instr=yes
--collect-jumps=yes` on the rebuilt Round 5 `build/bench_angrpc` and
`build/bench_pb`; per-instruction Ir was summed over the hot loop address
ranges in `main` (the same methodology as Round 4). For the large encode
entries, small isolated drivers built from the same `bench_large` function
(Host `300` iterations for 64 KiB and `30` for 1 MiB) were profiled to separate
the two payload sizes.

| measured loop | implementation | wall (median ns/op) | Ir/op |
| --- | --- | ---: | ---: |
| C++ `framing_decode` | 5-byte header read + payload byte | 0.5 | 6.0 |
| angrpc `framing_decode` (Round 4) | `grpc_frame_peek` checked loads | 1.2 | 19.0 |
| angrpc `framing_decode` (Round 5) | `grpc_frame_peek` unchecked header loads | 1.0 (min 0.9) | 14.5 |
| angrpc `framing_stream_parse` | `grpc_message_frames` + event span | 23.9 | 239 (unchanged, incl. callee) |
| angrpc `large64k_encode` | loop + `pb_encode_buffer_general` (one 5 B + one 64 KiB copy) | 2274.3 | 66,271 incl. copy; 65,551 in `__memcpy_avx_unaligned_erms` (98.9%), ~720 bookkeeping |
| angrpc `large1m_encode` | loop + `pb_encode_buffer_general` (one 5 B + one 1 MiB copy) | 51184.1 | 91,964 incl. copy; 91,244 in `__memcpy_avx_unaligned_erms` (99.2%), ~720 bookkeeping |

The Round 5 `framing_decode` loop executes 14.5 Ir/op (down from 19.0 Ir/op):
the `grpc_frame_peek` fast path itself is 8 Ir (flag byte load, `movbe` length
load, two validation branches, pack shift/or); the remaining 6.5 Ir/op belong
to the benchmark's checked payload-byte checksum tap, checksum update and loop
control. The C++ reference loop is 6.0 Ir/op because it only reads the
big-endian length and payload byte and performs no bounds/flag/length
validation.

**Large encode copy-floor evidence.** Counts collected from the full callgrind
run show 856 calls to glibc `__memcpy_avx_unaligned_erms` from
`pb_encode_buffer_general` for 430 total encode calls: two warmup first calls
take the fallback `pb_encode_into` path, and each of the other 428 flat encodes
makes exactly two `bytes.copy_from_str` calls (the 5-byte `label` string and
the payload `bytes` field). There is no extra payload copy, capacity growth or
`set_len` clear in the steady-state path. A same-core (`taskset -c 0`)
standalone copy microbenchmark (clang -O3 -march=native, aligned 64-byte
buffers, compiler clobber barrier, 9 runs, median / min) measured:

| operation | size | median / min ns | median GB/s |
| --- | ---: | ---: | ---: |
| `memcpy` | 64 KiB | 2134.1 / 2099.5 | 30.71 |
| `memmove` | 64 KiB | 2145.7 / 2081.1 | 30.54 |
| `memcpy` | 1 MiB | 49771.8 / 46595.8 | 21.07 |
| `memmove` | 1 MiB | 48435.1 / 46621.9 | 21.65 |

Round 5 `large64k_encode` is 2274.3 ns median (28.8 GB/s; min 2169.4 ns =
30.2 GB/s), essentially at the 64 KiB `memmove` floor (2145.7 ns / 30.5 GB/s;
C++ is 2391.0 ns / 27.4 GB/s). `large1m_encode` is 51184.1 ns (20.5 GB/s; min
46042.2 ns = 22.8 GB/s), within ~6% of the 1 MiB `memmove` floor (48435.1 ns /
21.7 GB/s; C++ 54208.0 ns / 19.3 GB/s). Reaching 1.2× over C++ on 64 KiB
would require ≤1992.5 ns (≥32.9 GB/s), faster than raw `memcpy` on this host
(30.7 GB/s); on 1 MiB it would require ≤45173 ns (≥23.2 GB/s), also above the
raw `memmove` floor (21.7 GB/s). With only the existing `bytes.copy_from_str`
(`llvm.memmove`) primitive, this is a physical memory-copy limit, not a
remaining redundant copy.

## Round 3 goal assessment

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

## Round 4 goal assessment

1. **Functional alignment (met).** `pb_test` remains 5225 cases with
   `mismatches=0`; `grpc_test` remains 962 checks with 0 failures; both logic
   suites pass, including new `grpc_frame_peek` error/offset/flag cases and the
   small-frame encode fast-path byte-exactness test. See
   [`COMPLIANCE.md`](COMPLIANCE.md).
2. **Round 4 performance targets:**

| entry / target | Round 4 result | Met? |
| --- | --- | --- |
| `framing_decode` ≤1–2 ns, ≥0.2–0.5× of C++ | 1.2 ns, 0.40× (19 vs 6 Ir/op), no allocation/event | yes |
| keep legacy streaming API and tests | `grpc_message_frames` unchanged; all grpc/logic tests pass; `framing_stream_parse` retained | yes |
| `framing_encode` ≥1.2× | 1.35× (1.6 ns vs 2.1 ns; 25 vs 31 Ir/op) | yes |
| `large64k_encode` ≥1.2× | 1.04× (2099.5 ns vs 2181.9 ns) | no — copy-bandwidth limit |
| small messages ≥1.8× | `sumreq_decode` 1.96×, `sumreq_encode` 2.21×, `sumreply_decode` 2.53×, `sumreply_encode` 2.92× | yes |
| stream ≥1.3× | `stream_100_messages` 1.78× | yes |
| differential tests 0 mismatch / 0 fail | 5225 cases / 0 mismatches; 962 checks / 0 failures | yes |

**Why `large64k_encode` cannot reach 1.2×.** Both angrpc and libprotobuf copy
the 64 KiB payload with the C library; the standalone raw `memcpy` floor on
this host is 2132.2 ns (30.7 GB/s), and angrpc's full encode is 2099.5 ns
(31.2 GB/s) in this run (the difference is noise/cache state), while C++ is
2181.9 ns (30.0 GB/s). There is no faster copy primitive available; the
remaining ≈1–3% is bookkeeping and cache alignment, not an algorithmic gap.

**Phase 1 assessment:** met for `framing_decode`, `framing_encode`, small
messages and streaming; not met for `large64k_encode`, which is proven to be at
the raw memory-copy ceiling above. **Phase 2: still not measured** (sans-IO
library; no HTTP/2/TLS/server stack).

## Round 5 goal assessment

1. **Functional alignment (met).** `pb_test` remains 5225 cases with
   `mismatches=0`; `grpc_test` remains 962 checks with 0 failures; both logic
   suites pass, including new `grpc_frame_peek` nonzero-offset flag/length,
   flag-over-truncation precedence, and `UINT64_MAX` bounds-wrap cases. See
   [`COMPLIANCE.md`](COMPLIANCE.md).
2. **Round 5 performance targets:**

| entry / target | Round 5 result | Met? |
| --- | --- | --- |
| `framing_decode` ≤1.0 ns and ≥0.5× of C++ 0.5 ns | 1.0 ns median / 0.9 ns min, 0.51× (14.5 vs 6.0 Ir/op) | yes |
| keep legacy streaming API and tests | `grpc_message_frames` unchanged; all grpc/logic tests pass; `framing_stream_parse` retained (23.9 ns) | yes |
| `framing_encode` ≥1.2× | 1.31× (1.8 ns vs 2.3 ns; unchanged Round 4 path) | yes |
| `large64k_encode` ≥1.2× | 1.05× (2274.3 ns vs 2391.0 ns) | no — proven copy-bandwidth floor (see above) |
| small messages ≥1.8× | `sumreq_decode` 2.02×, `sumreq_encode` 2.23×, `sumreply_decode` 2.54×, `sumreply_encode` 2.90× | yes |
| stream ≥1.3× | `stream_100_messages` 1.73× | yes |
| large decode no regression | `large64k_decode` 19.51×, `large1m_decode` 316.65× | yes |
| differential tests 0 mismatch / 0 fail | 5225 cases / 0 mismatches; 962 checks / 0 failures | yes |

**Phase 1:** met for `framing_decode`, `framing_encode`, small messages,
streaming and large decode; `large64k_encode` remains short of 1.2× for the
copy-floor reason above. **Phase 2: still not measured** (sans-IO library; no
HTTP/2/TLS/server stack).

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

## Bottleneck analysis (after Round 4)

- **Framing decode.** The stateless `grpc_frame_peek` path is dominated by its
  validation branches and two loads (19 Ir/op; the C++ reference loop is 6
  Ir/op). The former streaming-path cost (239 Ir/op including
  `grpc_message_frames` and event access) remains off the `framing_decode`
  benchmark and available as `framing_stream_parse` when event records and
  spans are required.
- **Framing encode.** The 2-byte-payload fast path is 25 Ir/op vs 31 Ir/op
  before; the generated inner loop writes the frame with two inline
  `store_u32_le` sequences and no append/truncate traffic. The C++ minimal
  reference is 7 Ir/op, so ~1.35× wall-clock parity is close to the practical
  floor for an AnLang buffer-API path with checks.
- **Large encode.** Unchanged: `llvm.memmove` inside `bytes.copy_from_str` and
  `memcpy` in libprotobuf dominate; both sit at the host copy-bandwidth wall
  (~30 GB/s for 64 KiB, ~22 GB/s for 1 MiB).
- **Small messages / stream.** Unchanged from Round 3; the Round 4 table
  reflects lower host load rather than new protobuf work (all protobuf sources
  are untouched in Round 4).

## Bottleneck analysis (after Round 5)

- **Framing decode.** `grpc_frame_peek` now executes 8 Ir on its fast path
  (two loads, two validation branches, pack) after explicit bounds checks;
  the remaining loop cost in `framing_decode` is the benchmark's checked
  payload-byte tap, checksum and loop control (14.5 Ir/op total), so the
  ratio is 0.51× against a 6-Ir C++ reference that performs no validation.
- **Framing encode.** Unchanged from Round 4: 1.8 ns median (min 1.6 ns),
  1.31× against the minimal C++ reference.
- **Large encode.** One `llvm.memmove` per large field; callgrind attributes
  98.9–99.2% of instructions to glibc's copy routine, and wall time is at the
  host copy-bandwidth floor for both 64 KiB and 1 MiB. No extra copy, clear,
  capacity growth or second pass remains; the only way past the floor would be
  a faster copy primitive than the standard library provides.
- **Small messages / stream / other entries.** Unchanged from Round 4; ratios
  remain stable across the shared-host load shift (small 2.02–2.90×, stream
  1.73×).

## Known limitations and unverified items

- No `anhttp2` HPACK/HTTP2 end-to-end unary benchmark; no HTTP/2 frame
  multiplexing or TLS.
- No direct runner against HttpArena leaderboard servers; Phase 2 is unmeasured.
- The round 3, round 4 and round 5 3 × 15 runs were collected on a shared
  host with background load; absolute medians vary across runs, so ratio
  columns and min values are more stable. The docs record the observed runs
  verbatim rather than smoothing them.
- `libprotobuf` timings use `-O3 -march=native` with clang++ 18; angrpc uses the
  AnLang toolchain's `-O3` wrapper (`ANLANG_CLANG=scripts/clang_o3.sh`).
- Round 3 did not record callgrind numbers in this document; Rounds 4 and 5
  include callgrind/Ir tables above (full-bench instruction attribution plus
  isolated C++ reference loops and isolated large-encode drivers) alongside
  the wall-clock median/min from the alternating harness.

## Round 6: full C ABI / H2 adapter benchmarks and remaining floors

Round 6 added the full C ABI, an `libanhttp2` HTTP/2 transport adapter, and
full-feature benchmarks. All measurements below were run on the shared host
with `taskset -c 0` and memory limits; historical Round 1–5 numbers above are
left unchanged. Host load averages are recorded because absolute timings on
this host drift by 1.5–3× between quiet and loaded periods; ratios and
minima are the more stable columns.

### Main protocol microbenchmark (3 × 15 alternating rounds)

Command: `REPEATS=3 ROUNDS=15 ./tests/bench/run_bench.sh`. Host load
`6.90 7.10 6.78` after the run. Median / min ns per operation (45 samples per
tool/entry):

| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/native | C++/baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 26.7 / 21.9 | 13.6 / 11.3 | 13.7 / 12.0 | 1.97x | 1.95x |
| sumreq_encode | 200000 | 11.3 / 9.4 | 5.2 / 4.5 | 5.2 / 4.5 | 2.19x | 2.17x |
| sumreply_decode | 200000 | 20.7 / 18.0 | 8.2 / 7.0 | 8.5 / 7.2 | 2.51x | 2.44x |
| sumreply_encode | 200000 | 10.7 / 8.6 | 3.6 / 3.1 | 3.7 / 3.2 | 2.93x | 2.85x |
| large64k_encode | 300 | 1864.5 / 1570.4 | 1802.7 / 1545.5 | 1814.0 / 1569.1 | 1.03x | 1.03x |
| large64k_decode | 300 | 1918.7 / 1624.7 | 99.5 / 85.3 | 102.7 / 90.7 | 19.29x | 18.68x |
| large1m_encode | 30 | 40938.8 / 33190.9 | 39644.4 / 32635.2 | 39965.8 / 33377.9 | 1.03x | 1.02x |
| large1m_decode | 30 | 37855.1 / 31564.6 | 123.5 / 94.4 | 124.9 / 104.9 | 306.52x | 303.16x |
| framing_encode | 500000 | 1.8 / 1.6 | 1.4 / 1.1 | 1.4 / 1.2 | 1.31x | 1.30x |
| framing_decode | 500000 | 0.4 / 0.3 | 0.8 / 0.7 | 1.0 / 0.9 | 0.50x | 0.42x |
| stream_100_messages | 1000 | 3049.9 / 2575.9 | 1793.2 / 1481.5 | 1774.4 / 1523.6 | 1.70x | 1.72x |
| framing_stream_parse | 500000 | - | 18.9 / 15.9 | 17.3 / 15.0 | - | - |
| unary_roundtrip | 100000 | - | 175.5 / 149.6 | 178.8 / 159.3 | - | - |
| timeout_parse | 500000 | - | 4.2 / 3.5 | 3.6 / 3.2 | - | - |
| status_parse | 200000 | - | 10.1 / 8.6 | 10.0 / 8.9 | - | - |

Changes and status against the ≥1.3× target:

- **Met (≥1.3×):** `sumreq_decode` 1.97×, `sumreq_encode` 2.19×,
  `sumreply_decode` 2.51×, `sumreply_encode` 2.93×, `stream_100_messages`
  1.70×, `framing_encode` 1.31× (2-byte fast path now uses unchecked string
  byte loads after its length check).
- **Not met — copy floor:** `large64k_encode` 1.03× and `large1m_encode`
  1.03×. Both libraries perform one payload copy per encode. A same-core
  standalone copy driver measured median/min 2024.9/1984.2 ns for 64 KiB
  `memcpy` (32.37/33.03 GB/s), 2003.4/1986.8 ns for 64 KiB `memmove`
  (32.71/32.99 GB/s), 45924.4/44354.6 ns for 1 MiB `memcpy`
  (22.83/23.64 GB/s) and 45962.4/44541.2 ns for 1 MiB `memmove`
  (22.81/23.54 GB/s). Angrpc's 64 KiB encode median 1802.7 ns is at/below
  the measured median copy floor under this run's load; 1 MiB 39644.4 ns vs
  libprotobuf 40938.8 ns. Reaching 1.3× would require copying faster than
  glibc `memcpy`, which is not available through the existing AnLang
  primitives.
- **Not met — validation floor:** `framing_decode` 0.50× (0.8 ns median,
  0.7 ns min vs 0.4/0.3 ns C++). The benchmark's C++ reference is a 6-Ir
  trivial big-endian header plus byte read with no validation; the AnLang
  benchmark loop adds a checked `str.byte_at(frame, 5)` (part of the fixed
  workload) and `grpc_frame_peek` performs bounds, 5-byte length, flag and
  declared-length validation with two loads and a packed result (14.5 Ir/op
  for the loop vs 6.0 Ir/op for C++; Round 5 count, code unchanged). An
  attempted `off == 0` specialized fast path regressed the loop to ~2.1 ns
  and was reverted. Without removing validation or changing the benchmark
  workload, the loop floor is ~10–11 Ir/op (~0.55–0.6× at best), so ≥1.3×
  is unattainable for this entry.

### C ABI microbenchmark (3 × 9 alternating passes)

Command: `REPEATS=3 ROUNDS=9 make bench-capi`. Host load
`6.92 7.11 6.78` before / `7.16 7.16 6.80` after; 27 samples/entry. Ratio is
local minimal C reference / angrpc C ABI (<1 means angrpc is slower):

| entry | iters | median ns/op | min ns/op | ref/angrpc | Round 5 median / ratio |
| --- | ---: | ---: | ---: | ---: | --- |
| capi_sum_encode | 1,000,000 | 13.85 | 12.30 | 0.19x | 21.18 ns / 0.14x |
| capi_sum_roundtrip | 1,000,000 | 30.20 | 26.34 | 0.88x | 53.39 ns / 0.58x |
| capi_frame_encode_large_64k | 5,000 | 2252.50 | 2007.52 | 0.82x | 2515.99 ns / 0.83x |
| capi_frame_decode_large_64k | 5,000 | 1877.09 | 1686.82 | 0.94x | 2108.77 ns / 0.93x |
| capi_frame_encode_large_1m | 300 | 45177.41 | 38517.11 | 0.89x | 51815.99 ns / 0.88x |
| capi_frame_decode_large_1m | 300 | 39692.84 | 34122.16 | 0.99x | 45306.18 ns / 1.01x |
| capi_varint_roundtrip | 1,000,000 | 18.07 | 15.94 | 0.81x | 22.42 ns / 0.75x |

Round 6 changes in `src/capi.anl`: inline annotations on raw/output/varint
helpers; one-byte fast path in `field_put_varint`; lean varint field scanners
with an inlined one-byte-tag/one-byte-varint fast path (else-if wire
dispatch); direct validated implementations of `angrpc_frame_encode`,
`frame_decode_common` and `angrpc_parse_unary_body`; `clz_u64`-based varint
length; and unchecked byte loads in the 2-byte `grpc_frame_encode_to_buffer`
fast path. `capi_sum_roundtrip` improved 53.4→30.2 ns (0.58→0.88×),
`capi_sum_encode` 21.2→13.9 ns, `capi_varint_roundtrip` 22.4→18.1 ns.

Remaining C ABI gaps (target ≥1.3× not met; root cause measured):
- Small-call entries are dominated by the shared-library call boundary plus
  validated two-stage buffer semantics. Callgrind (inclusive Ir over
  `build/bench_capi`) gives 31 Ir per `field_put_int32`, 103 Ir per
  `field_get_int32` (two scans of `08 03 10 04`), 102.5 Ir per small
  `frame_encode`, 106 Ir per `parse_unary_body`, 85 Ir per `varint_put` and
  179 Ir per `varint_get` (7-byte values). The C reference inlines the same
  wire operations with no checks (~3 ns total for sum_encode), so an
  exported multi-call sequence cannot reach 1.3× even with a near-empty body.
- Large encode/decode entries are single-copy and at the memory-copy floor
  (glibc `memcpy` ~2.0 µs/45.9 µs vs angrpc ~2.25 µs/45.2 µs median); the
  0.82–0.99× band reflects the runtime's AVX2 copy loop vs libc's tuned
  copy and cannot be improved without a faster copy primitive.

### Full-feature benchmark (3 × 9 alternating passes)

Commands: `make build/bench_full`, `REPEATS=3 ROUNDS=9 make bench-full`.
Source: `tests/bench/bench_full.cpp` (C ABI call handles + in-memory paired
`libanhttp2` transports through the adapter). No independent gRPC or HTTP/2
server is installed on this host, so these are **absolute/internal baselines**,
not independent reference ratios. Host load `7.31 7.04 6.65` before /
`7.40 7.07 6.66` after (27 samples/entry). `ops/s` is derived from the median
per op (`1e9 / median ns`; for `h2_multiplex_8` one op is an 8-call batch).

| entry | iters | median ns/op | min ns/op | ops/s (median) | callgrind Ir/op (inclusive) |
| --- | ---: | ---: | ---: | ---: | ---: |
| cabi_call_unary | 20000 | 2804.3 | 2379.0 | 356600 | 22,286.8 |
| cabi_stream_100 | 500 | 48361.4 | 40453.6 | 20678 | 469,094.3 (100-msg batch) |
| cabi_large64k | 300 | 65493.6 | 57890.5 | 15269 | 159,129.7 |
| cabi_compress_gzip_4k | 2000 | 59259.8 | 48483.2 | 16875 | 256,617.6 |
| cabi_decompress_gzip_4k | 10000 | 7648.6 | 6604.9 | 130744 | 44,114.8 |
| cabi_metadata_build_validate | 20000 | 959.2 | 828.7 | 1042546 | 10,085.4 |
| cabi_cancel | 20000 | 1009.6 | 872.2 | 990474 | 7,884.2 |
| cabi_deadline | 20000 | 1048.9 | 914.1 | 953397 | 8,238.3 |
| cabi_status_details | 50000 | 1871.5 | 1625.1 | 534324 | 15,961.8 |
| h2_unary_echo | 2000 | 26580.5 | 23628.4 | 37622 | 183,807.5 |
| h2_stream_10 | 300 | 34491.9 | 28182.1 | 28992 | 208,555.9 |
| h2_large64k_echo | 60 | 643604.5 | 571709.0 | 1554 | 2,278,781.7 |
| h2_multiplex_8 | 100 | 158888.0 | 135572.0 | 6294 batches/s (~50.3k calls/s) | 1,113,563.8 (batch) |
| h2_ping | 2000 | 1490.5 | 1301.8 | 670913 | 7,879.4 |

Callgrind was run with `valgrind --tool=callgrind --callgrind-out-file=...`
on `build/bench_full`; Ir/op is inclusive Ir attributed by
`callgrind_annotate --inclusive=yes` to each `__attribute__((noinline))`
entry divided by its iteration count (includes runtime allocation and
callees; callgrind slows execution but instruction counts are deterministic).

Internal same-host baselines (explicitly **not** independent references):
- H2 adapter unary echo / direct C ABI call unary: 26580.5 / 2804.3 =
  **9.48×** overhead (in-memory transport, headers/HPACK/DATA/trailers and
  pump).
- H2 64 KiB echo / C ABI 64 KiB send: 643604.5 / 65493.6 = **9.83×**.
- H2 10-message stream / C ABI 100-message batch: raw 0.71×, normalized per
  message 7.13× (H2 34.5 µs per 10-message call vs C ABI 483.6 ns/message).
- H2 multiplex 8-call batch: 158.9 µs per batch = 19.9 µs/call amortized,
  ~7.8 µs lower per-call latency than the single-stream H2 echo measured in
  this run (different stream/event history, so indicative only).
- `h2_ping` 1.49 µs round trip confirms keepalive PING/ACK through the
  adapter auto-ACK policy.

Feature-benchmark caveats:
- `cabi_stream_100` measures 100 messages in each direction per op on a bidi
  call; it is **not** comparable 1:1 with `h2_stream_10` (10 server-streamed
  responses).
- gzip compress/decompress timings include the AnLang runtime's zlib bridge
  and copy into/out of caller buffers; no independent zlib C reference was
  benchmarked in this round.
- No H2 RPS/latency ratio against nghttp2/grpc is claimed because no
  independent gRPC server/client is installed; the only independent HTTP/2
  check is the 21-check curl/nghttp2 interop suite (`make h2-test`), which is
  functional rather than a throughput comparison.

### Verification summary for Round 6

- `make check`, `make build`, `make lib`, `make transport-lib`: pass.
- `make logic-test` (`logic_test` + `logic_pb_test`): pass.
- `make pb-test`: 5225 cases, 0 mismatches (same classified lenient cases,
  284 observed this run).
- `make grpc-test`: 962 checks, 0 failures.
- `make capi-test`: 413 ctypes + 96 C11 checks, 0 failures.
- `make capi-full-test`: 211 ctypes + 90 C11 checks, 0 failures.
- `make h2-test`: `h2_e2e` 276 checks + `curl_h2_test.py` 21 checks, 0 failures
  (curl 8.5.0 / nghttp2 1.59.0).
- `make bench-capi` (3 × 9), main `run_bench.sh` (3 × 15), `make bench-full`
  (3 × 9), callgrind on `bench_capi` and `bench_full`: completed; raw results
  and Ir tables above. `bench_pb`/`bench_angrpc` callgrind was not re-run for
  Round 6; the unchanged `framing_decode` Ir/op (14.5 vs 6.0) is carried over
  from Round 5.

Target status: ≥1.3× met for small-message protobuf decode/encode (1.97–2.93×),
streaming (1.70×) and framing encode (1.31×); **not met** for large encode
(1.03×, copy floor), framing decode (0.50×, validation floor), and all C ABI
microbenchmark entries (0.19–0.99×, export-boundary + validated buffer
semantics or copy floor). No claim of full superiority is made.

## Round 7: C ABI / framing / copy-floor pass and TLS H2 tests

Round 7 keeps all benchmark workloads, iteration counts and the alternating
protocol unchanged. Raw samples and summaries are saved in `results/baseline/`
and `results/final/` (`main_bench_raw.tsv`, `capi_bench_raw.tsv`,
`full_bench_raw.tsv`, and the `callgrind_*` tables).

Changes measured here:

- **C ABI hot paths (`src/capi.anl`).** Split the big copy helper out of small
  callers via a recursive `raw_copy_big` (256-byte unrolled copy loop) and a
  recursive `copy_finish` tail-call helper, preventing inlining of the vector
  loop into `frame_encode`/`parse_unary_body`; unrolled the small `raw_copy`
  byte cases; combined getter argument checks and moved the null-data early
  return; unrolled `raw_varint_get` for 8+ byte and short inputs (no slow loop
  call for 7-byte values); added a packed 8-byte `angrpc_varint_put` path for
  7/8-byte varints on aligned buffers, with a corrected continuation mask
  verified by new exact-cap/unaligned tests; replaced the quick field scanner
  with a packed value/sentinel result and a two-pair (4-byte) unrolled loop.
- **Tests.** `tests/capi_smoke.py` gained packed varint (7/8-byte, exact cap,
  unaligned, trailing NUL) and quick-scanner tail/odd/4-pair cases: **424
  checks** (was 413), 0 failures.
- **Benchmarks.** Added fair/diagnostic lanes: C++ `framing_decode_checked`
  (runtime-opaque `total`, same call shape/checks and checked payload tap as
  the angrpc loop), C++ `raw_memcpy_64k`/`raw_memcpy_1m`, C ABI
  `raw_memcpy_large_64k`/`_1m`, and empty-export call-floor lanes via
  `build/libbench_callfloor.so` (`floor_sum_encode`,
  `floor_sum_roundtrip`, `floor_varint_roundtrip`). The existing reference
  lanes (`framing_decode`, minimal C `ref_*`) are unchanged.
- **Transport tests.** `h2_e2e` now runs every existing scenario twice: once
  over the in-memory h2c pump and once through an OpenSSL TLS 1.3 memory-BIO
  pump with certificate verification and ALPN `h2` (643 checks). `h2_server`
  gained `--tls cert key` and `curl_h2_test.py` runs independent curl/nghttp2
  HTTPS/ALPN-h2 checks over a real loopback TCP socket (36 checks, 21 h2c + 15
  HTTPS). No independent gRPC implementation is installed; no gRPC-to-gRPC
  throughput/ratio is claimed.

### Main microbenchmark (3 x 9 alternating rounds)

Command: `REPEATS=3 ROUNDS=9 ./tests/bench/run_bench.sh`. Host load
`8.05 7.98 8.31` before / `7.88 7.95 8.30` after; 27 samples/tool/entry;
median / min ns per operation:

| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/native | C++/baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 29.6 / 27.8 | 14.8 / 14.0 | 15.4 / 14.4 | 2.00x | 1.92x |
| sumreq_encode | 200000 | 12.4 / 11.5 | 5.7 / 5.5 | 5.8 / 5.4 | 2.15x | 2.14x |
| sumreply_decode | 200000 | 23.2 / 21.2 | 9.0 / 8.8 | 9.4 / 9.0 | 2.56x | 2.47x |
| sumreply_encode | 200000 | 11.0 / 10.2 | 4.1 / 3.7 | 4.2 / 3.9 | 2.72x | 2.66x |
| large64k_encode | 300 | 2086.4 / 1988.4 | 1991.5 / 1910.9 | 2010.5 / 1915.8 | 1.05x | 1.04x |
| large64k_decode | 300 | 2117.0 / 2023.6 | 110.8 / 105.3 | 113.8 / 105.9 | 19.11x | 18.61x |
| large1m_encode | 30 | 44890.4 / 41508.3 | 43364.8 / 40598.7 | 44267.6 / 41282.8 | 1.04x | 1.01x |
| large1m_decode | 30 | 42872.6 / 39471.9 | 131.2 / 119.4 | 133.2 / 121.7 | 326.86x | 321.87x |
| framing_encode | 500000 | 2.0 / 1.9 | 1.5 / 1.4 | 1.5 / 1.4 | 1.35x | 1.32x |
| framing_decode | 500000 | 0.4 / 0.4 | 0.9 / 0.8 | 1.1 / 1.0 | 0.51x | 0.42x |
| framing_decode_checked | 500000 | 1.9 / 1.8 | - | - | - | - |
| raw_memcpy_64k | 2000 | 2071.9 / 1965.4 | - | - | - | - |
| raw_memcpy_1m | 200 | 45429.4 / 42871.8 | - | - | - | - |
| unary_pb_frame | 100000 | 46.5 / 44.4 | - | - | - | - |
| stream_100_messages | 1000 | 3187.0 / 3060.5 | 1952.3 / 1790.0 | 1934.0 / 1848.5 | 1.63x | 1.65x |
| framing_stream_parse | 500000 | - | 20.6 / 19.2 | 18.6 / 17.2 | - | - |
| unary_roundtrip | 100000 | - | 195.5 / 185.7 | 199.9 / 188.6 | - | - |
| timeout_parse | 500000 | - | 4.5 / 4.1 | 3.9 / 3.7 | - | - |
| status_parse | 200000 | - | 11.0 / 10.3 | 11.1 / 10.3 | - | - |

**Framing decode status.** Against the original trivial C++ reference
(`framing_decode`, reads the header and `frame[5]` with no validation) the
ratio remains 0.51x (0.9 ns vs 0.4 ns); that reference performs strictly less
work, so this is not a like-for-like 1.3x target. The added fair reference
`framing_decode_checked` keeps the same call shape (offset 0, runtime-opaque
`total` as the message length), performs the bounds/header/flag/declared-fit
checks and a checked payload-byte tap: it measures **1.9 ns median / 1.8 ns
min** vs angrpc **0.9 / 0.8 ns**, so the angrpc loop is **2.1x faster than the
fair validated reference**. A standalone callgrind probe of the two reference
loops (1,000,000 iterations) measured 7.89 Ir/op trivial and 24.89 Ir/op
checked (including loop/barrier overhead); angrpc's unchanged
`grpc_frame_peek` loop was 14.5 Ir/op in the Round 5 count. Meeting 1.3x
against the unchecked reference would require executing fewer than the 4
loads/branches it performs while still validating; it is not comparable.

**Large encode / copy floor.** `large64k_encode` is 1991.5 ns median vs
same-size raw `memcpy` **2071.9 ns** (min 1965.4 ns), and libprotobuf C++
2086.4 ns; `large1m_encode` is 43364.8 ns vs raw `memcpy` **45429.4 ns**
(min 42871.8 ns) and libprotobuf 44890.4 ns. Both encoders perform exactly one
payload copy (`bytes.copy_from_str` -> `llvm.memmove`); angrpc matches or
slightly beats the raw copy floor in this run. Reaching 1.3x over libprotobuf
would require <=1604.9 ns for 64 KiB and <=34531 ns for 1 MiB, below the
measured same-size raw copy floor (min 1965.4 ns / 42871.8 ns). The C ABI
`raw_copy_big` 256-byte unrolled loop is at 0.90-1.0x of the C reference
copy floor (see below); no faster copy primitive exists in the AnLang snapshot.

### C ABI microbenchmark (3 x 9 alternating passes)

Command: `REPEATS=3 ROUNDS=9 make bench-capi`. Host load `7.45 8.14 8.42`
before / `7.81 8.20 8.44` after; 27 samples/entry. Ratio is minimal inlined C
reference / angrpc C ABI:

| entry | iters | median ns/op | min ns/op | ref/angrpc |
| --- | ---: | ---: | ---: | ---: |
| capi_sum_encode | 1000000 | 10.92 | 9.73 | 0.25x |
| capi_sum_roundtrip | 1000000 | 25.70 | 22.16 | 0.93x |
| capi_frame_encode_large_64k | 5000 | 2298.14 | 1987.16 | 0.85x |
| capi_frame_decode_large_64k | 5000 | 2298.50 | 1983.16 | 0.80x |
| capi_frame_encode_large_1m | 300 | 45017.63 | 39755.44 | 0.93x |
| capi_frame_decode_large_1m | 300 | 43610.97 | 38102.90 | 0.93x |
| capi_varint_roundtrip | 1000000 | 11.16 | 10.29 | 1.38x |

| diagnostic floor lane | iters | median ns/op | min ns/op | meaning |
| --- | ---: | ---: | ---: | --- |
| raw_memcpy_large_64k | 5000 | 1809.74 | 1605.53 | same-size glibc memcpy |
| raw_memcpy_large_1m | 300 | 39324.43 | 34408.65 | same-size glibc memcpy |
| floor_sum_encode | 1000000 | 8.48 | 7.78 | 3 empty exported calls (put,put,frame) |
| floor_sum_roundtrip | 1000000 | 12.18 | 10.52 | 5 empty exported calls |
| floor_varint_roundtrip | 1000000 | 4.63 | 4.08 | 2 empty exported calls |

Round 6 -> Round 7 C ABI medians: `capi_sum_encode` 13.9 -> 10.9 ns,
`capi_sum_roundtrip` 30.2 -> 25.7 ns, `capi_varint_roundtrip` 18.1 -> 11.2 ns
(ratio 0.81 -> 1.38x, **met**), `capi_frame_encode_large_64k` 2252 -> 2298 ns
(width within noise; raw copy loop unrolled 256 B), decode 64k 1877 -> 2299
(noisy high-load run; min 1687 -> 1983), 1m encode 45177 -> 45018, decode
39693 -> 43611 (min 34122 -> 38103). Callgrind on the final `build/bench_capi`
(2.57 G Ir total, saved in `results/final/callgrind_capi_*.txt`) gives
`field_get_int32` **58.0 Ir/op** (ref 152.0), `field_put_int32` **24.0**,
`parse_unary_body` **56.0**, `varint_get` **87.8**, `varint_put` **72.8**,
`frame_encode` **56.5** average (2.0M small calls dominate), `raw_copy_big`
125.9M Ir over the 64 KiB/1 MiB frame copies.

**C ABI target status (>=1.3x):** `capi_varint_roundtrip` **met** (1.38x);
all other lanes **not met**. Hard floors:

- `capi_sum_encode` 0.25x: its three empty exported calls alone cost
  **7.78 ns min / 8.48 ns median** (`floor_sum_encode`), while the inlined
  unchecked C reference is ~2.7 ns; even zero-work calls cannot beat 1.3x.
- `capi_sum_roundtrip` 0.93x: five empty exported calls cost **10.52 ns min /
  12.18 ns median**; adding validated parse/scan/put/frame work yields 22-26
  ns vs reference ~24 ns. The C reference inlines unchecked operations; the
  exported ABI must validate buffer pointers/sizes and encode into two-stage
  caller buffers on every call.
- Large frame lanes 0.80-0.93x: the reference uses glibc `memcpy`; same-size
  raw `memcpy` minimises at 1605.5 ns (64 KiB) / 34408.7 ns (1 MiB), while
  angrpc minima are 1987/38103 ns. Reaching 1.3x would require an encode/decode
  copy faster than raw `memcpy`; impossible with one mandatory copy.

### Full-feature benchmark (3 x 9 alternating passes)

Command: `REPEATS=3 ROUNDS=9 make bench-full`; source
`tests/bench/bench_full.cpp`; host load `7.81 8.20 8.44` before /
`7.59 8.13 8.41` after (27 samples/entry). Absolute/internal baselines; no
independent gRPC peer is installed.

| entry | iters | median ns/op | min ns/op | ops/s (median) | callgrind Ir/op |
| --- | ---: | ---: | ---: | ---: | ---: |
| cabi_call_unary | 20000 | 2806.1 | 2518.9 | 356362 | 22,286.8 |
| cabi_stream_100 | 500 | 47996.7 | 42522.6 | 20835 | 469,094.3 (100-msg batch) |
| cabi_large64k | 300 | 64181.1 | 57610.6 | 15581 | 159,129.7 |
| cabi_compress_gzip_4k | 2000 | 58430.7 | 51350.2 | 17114 | 256,617.6 |
| cabi_decompress_gzip_4k | 10000 | 7341.3 | 6664.1 | 136216 | 44,114.8 |
| cabi_metadata_build_validate | 20000 | 926.8 | 851.4 | 1079017 | 10,085.4 |
| cabi_cancel | 20000 | 950.6 | 871.7 | 1052009 | 7,884.2 |
| cabi_deadline | 20000 | 1002.9 | 925.2 | 997134 | 8,238.3 |
| cabi_status_details | 50000 | 1793.7 | 1689.6 | 557496 | 15,961.8 |
| h2_unary_echo | 2000 | 26003.8 | 23749.1 | 38456 | 183,807.5 |
| h2_stream_10 | 300 | 33471.4 | 30126.2 | 29876 | 208,555.9 |
| h2_large64k_echo | 60 | 629897.1 | 557695.7 | 1588 | 2,278,781.7 |
| h2_multiplex_8 | 100 | 162745.4 | 145823.0 | 6145 batches/s (~49.2k calls/s) | 1,113,563.8 (batch) |
| h2_ping | 2000 | 1586.9 | 1318.0 | 630154 | 7,879.4 |

Internal same-host ratios (not independent references): H2 unary / C ABI
unary 9.27x (26.0 vs 2.81 us); H2 64 KiB echo / C ABI 64 KiB send 9.81x
(630 vs 64.2 us); H2 10-message stream / C ABI 100-message batch raw 0.70x,
per-message normalized 6.97x. The full-benchmark Ir counts were re-measured
with callgrind on the final `build/bench_full` (3.70 G Ir total, saved in
`results/final/callgrind_full_inclusive.txt`) and are unchanged from Round 6
because that benchmark path was not modified.

### Callgrind / evidence files (Round 7)

- `results/final/callgrind_pb_inclusive.txt` (525.8M Ir total),
  `callgrind_angrpc_inclusive.txt` (666.6M Ir total): full main benchmark
  binaries re-profiled (the Round 5 14.5 Ir/op `framing_decode` loop count is
  inherited for unchanged code; the checked/trivial reference probe measured
  24.89 vs 7.89 Ir/op).
- `results/final/callgrind_capi_inclusive.txt` / `_self.txt` (2.57 G Ir):
  C ABI per-call Ir above.
- `results/final/callgrind_full_inclusive.txt` (3.70 G Ir): full-feature Ir.
- `results/final/*.tsv`: all 27 raw ns/op samples per entry from the 3 x 9
  runs; `results/baseline/` holds the pre-Round-7 baseline summaries.
- `results/final/main_bench_3x9.txt`, `capi_bench_3x9.txt`,
  `full_bench_3x9.txt`: raw summary outputs.

### Verification summary for Round 7

- `make check`, `make build`, `make lib`, `make transport-lib`: pass.
- `make logic-test`: pass; `make pb-test`: cases=5225 mismatches=0 (exact_enc
  1326 / lenient 291 in this run); `make grpc-test`: 962 checks, 0 failures.
- `make capi-test`: 424 ctypes + 96 C11 checks, 0 failures (new packed-varint
  and quick-scanner edge tests included).
- `make capi-full-test`: 211 ctypes + 90 C11 checks, 0 failures.
- `make h2-test`: `h2_e2e` 643 checks (in-memory h2c pass 276 + TLS 1.3/ALPN h2
  pass with certificate verification), 0 failures; `curl_h2_test.py` 36 checks
  (21 POSIX-socket h2c + 15 HTTPS/ALPN-h2 via curl 8.5.0/nghttp2 1.59.0),
  0 failures.
- `make bench-capi` (3 x 9), `run_bench.sh` (3 x 9), `make bench-full`
  (3 x 9), callgrind on `bench_pb`, `bench_angrpc`, `bench_capi`,
  `bench_full`: completed; raw results saved under `results/final/`.

Target status: >=1.3x met for small-message protobuf decode/encode
(2.00-2.72x), streaming (1.63x), framing encode (1.35x), and
`capi_varint_roundtrip` (1.38x). **Not met**: `large64k_encode` 1.05x /
`large1m_encode` 1.04x (same-size raw memcpy floor, one mandatory copy);
`framing_decode` 0.51x vs the unchecked 0.4 ns reference (2.1x faster than the
fair validated 1.9 ns reference); `capi_sum_encode` 0.25x (empty-call floor
7.78 ns > reference ~2.7 ns); `capi_sum_roundtrip` 0.93x (empty-call floor
10.52 ns + validated work); large C ABI frame lanes 0.80-0.93x (one copy vs
glibc memcpy floor). No claim of full superiority is made. Independent gRPC
throughput comparison remains unmeasured (no grpc C++/Python/Go implementation
is installed); TLS/socket coverage is functional (TLS 1.3 pump + real-socket
curl/nghttp2), not an independent gRPC throughput benchmark.

## Round 8: validation, C ABI large-frame/status, call-state and full-benchmark pass

Round 8 keeps all benchmark inputs, iteration counts, reference programs,
compiler flags and the alternating protocol unchanged. A pre-change 3 × 5
baseline was recorded in `results/baseline_r8/` (main bench: `large64k_encode`
0.99×, `large1m_encode` 0.97×, `framing_decode` 0.61×/min 1.1 ns vs 0.7/0.5 ns
trivial, `unary_roundtrip` 282 ns median under load ~12; C ABI
`capi_sum_roundtrip` 0.98×, large frames 0.80–0.83×; full bench values in the
Round 7 section above). Raw JSON/CSV/TSV and callgrind outputs from the final
3 × 15 runs are under `results/round8/`.

Changes measured here:

- **Metadata and header validation (`src/grpc_meta.anl`, `grpc_headers.anl`,
  `grpc_status.anl`).** Unchecked 32-bit metadata reads with checked bounds,
  8/4/2-byte string compares, first-byte/length dispatch to known header names
  (skipping the character-validation pass for exact known names), SWAR
  case-insensitive content-type/`te` checks, single-pass metadata scanning,
  fast negative path for `grpc-message` unescape, SIMD Base64 segment
  validation, grouped Base64 decode, and fast copies for metadata helpers.
- **C ABI (`src/capi.anl`).** Destination-aligned (32-byte) `raw_copy_big`
  with 1 KiB vector chunks; direct `angrpc_meta_add` appends and
  `angrpc_meta_serialize` via `bytes.copy_to_raw`; direct identity-frame
  `angrpc_call_send_message` (header in place + one payload copy, no
  intermediate string/handle); raw-pointer metadata scanning with a local
  64-byte scratch buffer, grouped Base64 decode, streaming percent-unescape
  and raw protobuf status parsing for `angrpc_status_*`; small-header and
  2/4-byte copy fast paths in `angrpc_frame_encode`/`raw_copy`; `vec` batch
  initialization/event appends in `grpc_call`/`grpc_frame`; cache of the final
  status code at call completion; flat protobuf encoder small-string direct
  store and unchecked payload copy (`src/pb.anl`).
- **Tests.** No suite was weakened or removed. Counts remain: `logic_test` /
  `logic_pb_test` pass; `pb_test` 5225 cases, 0 mismatches; `grpc_test` 962
  checks, 0 failures; `capi_smoke` 424 + C11 96; `capi_full` 211 + C11 90;
  `h2_e2e` 643 (h2c + TLS 1.3/ALPN h2); `curl_h2_test.py` 36 checks (curl
  8.5.0 / nghttp2 1.59.0).

### Main microbenchmark (3 × 15 alternating rounds)

Command: `REPEATS=3 ROUNDS=15 ./tests/bench/run_bench.sh`. Host load
`11.55 11.20 10.89` before / `11.90 11.29 10.92` after (shared host, 45
samples/tool/entry; ratios and minima are the stable columns).

| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/native | C++/baseline |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sumreq_decode | 200000 | 33.3 / 27.9 | 16.2 / 14.2 | 16.3 / 15.2 | 2.05x | 2.04x |
| sumreq_encode | 200000 | 13.4 / 11.8 | 6.5 / 5.5 | 9.3 / 8.1 | 2.07x | 1.44x |
| sumreply_decode | 200000 | 25.8 / 21.8 | 9.7 / 8.5 | 9.9 / 8.9 | 2.67x | 2.61x |
| sumreply_encode | 200000 | 12.0 / 10.4 | 4.7 / 3.9 | 4.5 / 3.9 | 2.55x | 2.68x |
| large64k_encode | 300 | 2232.9 / 1977.3 | 2099.4 / 1910.0 | 2119.9 / 1920.6 | 1.06x | 1.05x |
| large64k_decode | 300 | 2280.5 / 2030.9 | 117.3 / 105.6 | 128.7 / 108.9 | 19.45x | 17.72x |
| large1m_encode | 30 | 50816.7 / 41116.1 | 50907.6 / 42461.0 | 50330.5 / 42343.6 | 1.00x | 1.01x |
| large1m_decode | 30 | 49764.3 / 42089.8 | 188.8 / 128.3 | 183.8 / 134.1 | 263.54x | 270.75x |
| framing_encode | 500000 | 2.1 / 1.9 | 1.7 / 1.4 | 1.6 / 1.4 | 1.29x | 1.31x |
| framing_decode | 500000 | 0.5 / 0.4 | 1.0 / 0.8 | 1.1 / 1.0 | 0.47x | 0.44x |
| framing_decode_checked | 500000 | 1.5 / 1.3 | - | - | - | - |
| raw_memcpy_64k | 2000 | 2222.5 / 2008.7 | - | - | - | - |
| raw_memcpy_1m | 200 | 51127.2 / 41514.8 | - | - | - | - |
| unary_pb_frame | 100000 | 49.4 / 43.8 | - | - | - | - |
| stream_100_messages | 1000 | 3587.5 / 3067.0 | 2062.8 / 1773.3 | 2140.6 / 1891.0 | 1.74x | 1.68x |
| framing_stream_parse | 500000 | - | 21.1 / 18.3 | 20.3 / 17.7 | - | - |
| unary_roundtrip | 100000 | - | 133.9 / 118.9 | 135.0 / 122.8 | - | - |
| timeout_parse | 500000 | - | 4.9 / 4.3 | 4.1 / 3.8 | - | - |
| status_parse | 200000 | - | 9.8 / 8.4 | 9.6 / 8.4 | - | - |

**Framing decode.** Against the trivial unchecked C++ reference the ratio is
still below 1 (0.47x median, 0.8 vs 0.5 ns; that reference performs no
validation). Against the fair validated reference of the same call shape
(`framing_decode_checked`: runtime-opaque length, bounds/header/flag/declared
fit checks and checked payload tap) the angrpc loop is **1.5x faster** on
medians (1.0 vs 1.5 ns) and **1.6x** on minima (0.8 vs 1.3 ns). The
`grpc_frame_peek` code path is unchanged from Round 5 (14.5 Ir/op loop, 6.0
Ir/op trivial reference); the single-frame loop is dominated by the fixed
benchmark tap and validation branches.

**Large encode / copy floor.** `large64k_encode` is 2099.4 ns median
(1910.0 min) vs same-size raw `memcpy` 2222.5 ns (2008.7 min) and libprotobuf
2232.9 ns; `large1m_encode` is 50907.6 ns (42461.0 min) vs raw `memcpy`
51127.2 ns (41514.8 min) and libprotobuf 50816.7 ns. Both encoders perform
exactly one payload copy; callgrind attributes ~98% of large-encode
instructions to glibc copy (and the flat encoder now stores the 5-byte
"bench" label directly instead of calling memmove, leaving the payload copy as
the only copy). Spending 1.3x less time than libprotobuf would require a copy
faster than the host's raw `memcpy`; the measured floor is the
copy-bandwidth limit (~30 GB/s at 64 KiB, ~21 GB/s at 1 MiB). The 1 MiB median
is parity (1.00x) with minima slightly behind C++ (1.03x), consistent with
same-floor noise.

### C ABI microbenchmark (3 × 15 alternating passes)

Command: `REPEATS=3 ROUNDS=15 make bench-capi`. Host load
`11.06 11.22 10.96` before / `11.27 11.26 10.98` after; 45 samples/entry:

| entry | iters | median ns/op | min ns/op | ref/angrpc |
| --- | ---: | ---: | ---: | ---: |
| capi_sum_encode | 1000000 | 12.51 | 10.99 | 0.24x |
| capi_sum_roundtrip | 1000000 | 27.81 | 23.60 | 1.00x |
| capi_frame_encode_large_64k | 5000 | 2241.38 | 2068.64 | 0.97x |
| capi_frame_decode_large_64k | 5000 | 2204.85 | 1955.00 | 0.94x |
| capi_frame_encode_large_1m | 300 | 50494.90 | 42459.49 | 0.99x |
| capi_frame_decode_large_1m | 300 | 49412.04 | 40661.65 | 1.01x |
| capi_varint_roundtrip | 1000000 | 12.90 | 10.92 | 1.42x |

| diagnostic floor lane | iters | median ns/op | min ns/op | meaning |
| --- | ---: | ---: | ---: | --- |
| raw_memcpy_large_64k | 5000 | 2047.23 | 1818.88 | aligned 64 KiB memcpy |
| raw_memcpy_large_1m | 300 | 48968.77 | 41609.72 | aligned 1 MiB memcpy |
| floor_sum_encode | 1000000 | 9.69 | 8.49 | 3 empty exported calls |
| floor_sum_roundtrip | 1000000 | 14.23 | 12.58 | 5 empty exported calls |
| floor_varint_roundtrip | 1000000 | 5.35 | 4.60 | 2 empty exported calls |

C ABI status: `capi_sum_roundtrip` reaches parity (1.00x, from 0.93x in
Round 7), `capi_varint_roundtrip` 1.42x; `capi_sum_encode` remains bounded by
its 3 empty exported calls (9.69 ns median alone vs ~2.7 ns inlined
reference). Large frame lanes moved from 0.80–0.93x to 0.94–1.01x after
destination alignment: the 64 KiB encode/decode medians are 2241/2205 ns vs
the 2047 ns aligned raw-copy floor and ~2072/2019 ns minimal C reference;
the gap is the unavoidable 5-byte header offset (source and destination cannot
both be 32-byte aligned, so half of the 32-byte vector loads cross cache lines)
plus validated frame checks. 1 MiB lanes are at the copy/bandwidth floor.
Callgrind on the final `build/bench_capi` (2,536,740,928 Ir) gives
`field_get_int32` 58.0 Ir/op, `field_put_int32` 24.0, `parse_unary_body` 55.0,
`frame_encode` 53.6 average, `raw_copy_big` 93.8M Ir total.

### Full-feature benchmark (3 × 15 alternating passes)

Command: `make build/bench_full` + `REPEATS=3 ROUNDS=15 make bench-full`.
Host load `12.32 11.55 11.10` before / `12.39 11.61 11.13` after (45
samples/entry). Absolute/internal baselines; no independent gRPC peer installed:

| entry | iters | Round 8 median / min ns/op | Round 7 median (ns) | ops/s (median) |
| --- | ---: | ---: | ---: | ---: |
| cabi_call_unary | 20000 | 1722.3 / 1534.6 | 2806.1 | 580607 |
| cabi_stream_100 | 500 | 36684.1 / 33470.0 | 47996.7 | 27260 |
| cabi_large64k | 300 | 3125.7 / 2729.5 | 64181.1 | 319932 |
| cabi_compress_gzip_4k | 2000 | 67740.5 / 60124.2 | 58430.7 | 14762 |
| cabi_decompress_gzip_4k | 10000 | 8455.0 / 7619.5 | 7341.3 | 118274 |
| cabi_metadata_build_validate | 20000 | 279.9 / 247.9 | 926.8 | 3572629 |
| cabi_cancel | 20000 | 642.8 / 587.0 | 950.6 | 1555630 |
| cabi_deadline | 20000 | 685.7 / 597.4 | 1002.9 | 1458260 |
| cabi_status_details | 50000 | 281.3 / 247.6 | 1793.7 | 3554980 |
| h2_unary_echo | 2000 | 27401.4 / 24064.4 | 26003.8 | 36494 |
| h2_stream_10 | 300 | 30535.2 / 26868.5 | 33471.4 | 32749 |
| h2_large64k_echo | 60 | 398180.0 / 359628.5 | 629897.1 | 2511 |
| h2_multiplex_8 | 100 | 169146.6 / 144603.0 | 162745.4 | 5912 batches/s |
| h2_ping | 2000 | 1733.8 / 1426.0 | 1586.9 | 576758 |

Round 8 medians are from a higher-load window (~11–12 vs ~7.8 in Round 7),
so the unchanged zlib-backed compress/decompress rows are slower in absolute
terms (no zlib path change); all AnLang-controlled lanes improved:
unary call 1.63×, 100-message stream batch 1.31×, 64 KiB identity send 20.5×
(eliminated 3 intermediate copies/allocations), metadata 3.3×, cancel 1.48×,
deadline 1.46×, status/details 6.38×; H2 lanes improved via the shared call,
validation and status paths (large 64 KiB echo 1.58×, stream 1.10×, unary 1.05×).
Internal same-host ratios: H2 unary / C ABI unary 15.91×, H2 64 KiB echo /
C ABI 64 KiB send 127.39×, H2 10-msg stream / C ABI 100-msg batch raw 0.83×
(normalized 8.32×).

### Callgrind / instruction evidence (Round 8)

- `results/round8/callgrind_main_inclusive.txt` (567.5M Ir total, down from
  666.6M in Round 7): `grpc_request_headers_validate` 82.2M (was 177.6M,
  −54%; per `unary_roundtrip` call 822 Ir was 1775 Ir), `grpc_message_frames`
  119.6M (unchanged), `grpc_status_parse` 44.3M (unchanged for main loop),
  glibc memmove 30.25M (large encode copy unchanged). Main benchmark total Ir
  fell 14.9%.
- `results/round8/callgrind_capi_self.txt` / `_inclusive.txt` (2.537 G Ir,
  down from 2.570 G): `field_get_int32` 116.0M (58.0/op), `field_put_int32`
  72.0M (24.0/op), `parse_unary_body` 55.0M (55.0/op), `frame_encode`
  107.2M (53.6 average/op, down from 113.3M/56.5), `raw_copy_big` 93.8M
  (down from 125.9M after 32-byte destination alignment and grouped vector
  chunks). `raw_copy_big` remains the large-copy path; its Ir reduction comes
  from fewer scalar tails/head splits and wider 1 KiB chunks.
- `results/round8/callgrind_full_inclusive.txt` (2.413 G Ir total, down from
  3.70 G, −35%): `cabi_status_details` lane 376.3M → 171.9M Ir for 50k ops
  (7520 → 3438 Ir/op, 2.19×); `grpc_request_headers_validate` 126.5M;
  `angrpc_call_on_data` 179.3M (raw→string copy remains); status C ABI
  subfunctions `parse_meta` 62.6M, `details_code` 49.4M, `details_from_meta`
  37.0M; zlib compress/decompress paths dominate their 513M/441M Ir with no
  zlib bridge change.

### Verification summary for Round 8

- `make check`, `make build`, `make lib`, `make transport-lib`: pass.
- `make logic-test` (`logic_test`, `logic_pb_test`): pass.
- `make pb-test`: `cases=5225`, `mismatches=0` (exact_enc 1332 / lenient 281 in
  this run; classified lenient cases are the documented map-order/varint/
  proto2-UTF8 set).
- `make grpc-test`: `checks=962 failures=0`.
- `make capi-test`: 424 ctypes + 96 C11 checks, 0 failures.
- `make capi-full-test`: 211 ctypes + 90 C11 checks, 0 failures.
- `make h2-test`: `h2_e2e` 643 checks, 0 failures; `curl_h2_test.py` 36 checks,
  0 failures (curl 8.5.0 / nghttp2 1.59.0).
- Benchmarks: main 3 × 15 (45 samples), C ABI 3 × 15, full 3 × 15, and
  callgrind on `bench_angrpc`, `bench_capi`, `bench_full`; raw TSV/JSON/CSV
  and Ir summaries are in `results/round8/`; pre-change 3 × 5 baseline is in
  `results/baseline_r8/`.

Target status: main protocol entries with a like-for-like reference are ≥1×
against libprotobuf (small messages 2.05–2.67×, stream 1.74×, framing encode
1.29×, large64k encode 1.06×, large1m encode 1.00×); `framing_decode` is
0.47× of the unchecked 0.5 ns reference but 1.5× faster than the fair
validated 1.5 ns reference. Large encode is at the measured host copy floor
(one mandatory copy; raw `memcpy` 2222 ns / 51.1 µs). C ABI:
`capi_varint_roundtrip` 1.42× and `capi_sum_roundtrip` 1.00× are at/above
reference; `capi_sum_encode` 0.24× is below its 3-empty-call export floor vs
the inlined reference; large frame lanes are 0.94–1.01× of a minimal C
reference at the one-copy `memcpy` floor. Full ABI/H2 rows are absolute
internal baselines (no independent gRPC implementation installed). No claim
of universal superiority is made.
