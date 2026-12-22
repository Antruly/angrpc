# Changelog

All notable changes to angrpc are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project follows
semantic versioning; while pre-1.0, releases increment the minor version.
Entries are generated from conventional commit subjects.

## [Unreleased]

### Changed

- Performance (Round 8): validation, C ABI and call-state pass. Metadata/header
  validation uses unchecked 32-bit metadata reads, 8/4/2-byte string compares,
  known-name dispatch and SWAR case-insensitive checks (`grpc_request_headers_validate`
  Ir 177.6M→82.2M, per-call 1775→822); Base64 validation uses SIMD and decode
  processes 4-character groups; `grpc_message_unescape` has a no-`%` fast path;
  call/parser vectors initialize with batched zero fill and event records use
  packed appends; the final status code is cached at completion. C ABI: 32-byte
  destination-aligned 1 KiB vector `raw_copy_big` (large frame lanes
  0.80–0.93×→0.94–1.01× vs minimal C reference), direct `angrpc_meta_add`/
  `serialize`, direct identity `angrpc_call_send_message` (eliminates three
  intermediate copies/allocations), and raw-pointer status/message/details
  decoding with a 64-byte scratch buffer and grouped Base64 decoder
  (`cabi_status_details` lane 376.3M→171.9M Ir). Flat protobuf encoding stores
  small string fields directly and copies large payloads unchecked. Round 8
  results (3 × 15, shared-host load ~11–12): main small protobuf 2.05–2.67×,
  stream 1.74×, framing encode 1.29×, large encode 1.06×/1.00× at the raw
  `memcpy` floor (2222 ns/51.1 µs); `framing_decode` 0.47× vs trivial unchecked
  reference but 1.5× faster than fair `framing_decode_checked`; C ABI
  `capi_sum_roundtrip` 0.93×→1.00×, `capi_varint_roundtrip` 1.42×,
  `capi_sum_encode` 0.24× (3-call export floor 9.7 ns > inlined reference);
  full bench: call unary 2.81→1.72 µs, stream 48.0→36.7 µs, large64k call
  64.2→3.13 µs, metadata 927→280 ns, status/details 1.79→0.28 µs, H2 64 KiB
  echo 630→398 µs. All suites pass unchanged (5225/0 pb, 962 grpc, 424+96 and
  211+90 C ABI, 643+36 H2/curl); raw TSV/JSON/CSV and callgrind outputs are in
  `results/round8/` (`results/baseline_r8/` has the pre-change 3 × 5 baseline);
  `docs/BENCHMARKS.md`, `docs/C_API.md`, README/README.zh-CN updated.
- Performance (Round 7): `src/capi.anl` hot-path pass — recursive non-inlined
  256-byte-unrolled `raw_copy_big` / `copy_finish` tail helpers, unrolled small
  `raw_copy`, reordered/combined field getter and `field_put_varint` validation,
  unrolled `raw_varint_get` (8+ bytes and short inputs), packed 8-byte
  `varint_put` fast path for 7/8-byte varints on aligned buffers (with
  corrected continuation mask and exact-cap/unaligned/NUL/quick-scanner tests;
  `capi_smoke.py` 424 checks), and a 4-byte-unrolled packed quick field
  scanner. Round 7 C ABI results: `capi_varint_roundtrip` 18.1→11.2 ns
  (0.81→1.38x, target met), `capi_sum_encode` 13.9→10.9 ns, `capi_sum_roundtrip`
  30.2→25.7 ns, large-copy lanes at the glibc memcpy floor. Added diagnostic
  benchmark lanes: fair C++ `framing_decode_checked`, same-size raw memcpy
  floors (`raw_memcpy_64k/1m`, `raw_memcpy_large_*`), and empty-export call
  floors (`build/libbench_callfloor.so`); raw samples saved under
  `results/`. Main suite: small protobuf 2.00–2.72x, stream 1.63x,
  `framing_encode` 1.35x; `framing_decode` is 0.51x vs the unchecked 0.4 ns
  reference but 2.1x faster than the fair validated reference; large encode
  1.04–1.05x at the raw copy floor.
- Tests/transport: `h2_e2e` now also runs the full suite through an OpenSSL
  TLS 1.3 + ALPN `h2` memory-BIO pump (643 checks), and the real-socket
  `h2_server` supports `--tls cert key` with curl/nghttp2 HTTPS checks (36
  curl checks total). Added test-only localhost certificate/key under
  `tests/h2/`.

### Added

- Transport-neutral stream C ABI (`include/angrpc_transport.h`) and an
  `libanhttp2.so` C ABI adapter (`src/transport/angrpc_transport.cpp`,
  baseline `453f55c` driver API only), plus reusable gRPC-over-H2 client/server
  helpers (`include/angrpc_h2.h`, `src/transport/angrpc_grpc_h2.cpp`). New
  `make h2-test` runs an in-memory end-to-end suite (`tests/h2/h2_e2e.cpp`,
  276 base h2c checks) covering unary/client-stream/server-stream/bidi, metadata,
  gzip/deflate, deadline/cancel/RST_STREAM, 300 KiB flow control, 8-stream
  multiplexing and keepalive PING; the same suite also runs through an OpenSSL
  TLS 1.3 memory-BIO pump with certificate verification and ALPN `h2` (643
  checks total), and `tests/h2/h2_server.cpp` gained a `--tls cert key` mode
  tested by curl/nghttp2 over HTTPS (curl suite 36 checks: 21 h2c + 15 HTTPS).
  Documented in `docs/TRANSPORT.md`.
- Full call semantics and C ABI extension: `grpc_call` now supports outbound
  framing (`grpc_call_send_message` with gzip/deflate), host-driven
  deadline/timeout expiry with `DEADLINE_EXCEEDED`, local cancellation,
  RST_STREAM handling/mapping, synthesized terminal status/trailers metadata,
  and bidi interleaving (server response headers before request half-close and
  client sends after response headers). `include/angrpc.h` grows from 31 to
  134 exported `angrpc_*` symbols: all-wire-type field helpers and raw field
  pass-through, compression/decompression with message-size bounds, compressed
  frame encode/decode, metadata/status/details parsing, the full sans-IO call
  handle, and schema-backed message handles with nested/packed/map/oneof/
  proto3-optional/unknown-preservation/proto2-required support. New
  `make capi-full-test` suites `tests/capi_full_smoke.py` (211 checks) and
  `tests/capi_full_c_smoke.c` (90 checks), documented in `docs/C_API.md`.
- C ABI shared library: `src/capi.anl` exports 31 `angrpc_*` functions in
  `build/libangrpc.so` with the public C11/C++ header `include/angrpc.h`
  (`make lib`). It covers uncompressed 5-byte gRPC frame encode/peek/decode/
  exact/unary-body parsing, protobuf varint and int32/int64/uint64/string/bytes
  field get/put, status name/resolution, `grpc-message` escape/unescape,
  `grpc-timeout` parse/format, flattened metadata/header validation, and an
  opaque metadata builder handle, with caller-buffer two-stage size-query/
  buffer-too-small/NUL semantics and documented `ANGRPC_ERR_*` codes.
- C ABI validation and documentation: `tests/capi_smoke.py` (ctypes, 413
  checks), `tests/capi_c_smoke.c` (C11, 96 checks), `make capi-test`,
  `make bench-capi` (`tests/bench/bench_capi.c` / `bench_capi.py`), and
  `docs/C_API.md` covering buffer/ownership/thread rules, error codes,
  compatibility notes with the libuvcpp `grpc_*` helper semantics, and local
  microbenchmark results; README/README.zh-CN updated.
- `grpc_frame_peek` stateless single-frame fast path with packed
  status/flag/length result and `grpc_frame_peek_status`,
  `grpc_frame_peek_flag`, `grpc_frame_peek_len` accessors; logic tests cover
  valid, truncated, bad-flag, bounds and offset cases.
- Repository rules and documentation aligned with the AnLang repositories:
  `README.md` / `README.zh-CN.md`, `CONTRIBUTING.md`, `CODE_OF_CONDUCT.md`,
  `SECURITY.md`, `GOVERNANCE.md`, `DISCLAIMER.md`, `AGENTS.md`,
  `THIRD_PARTY_NOTICES.md`, `docs/COMPLIANCE.md`, `docs/BENCHMARKS.md`, CI and
  PR-title workflows.
- Protobuf differential corpus and oracle: `tests/pb_test.py`,
  `tests/pb_driver.anl`, `tests/cpp/pb_oracle.cpp`, `tests/proto/*.proto`
  (proto3 scalars/complex/maps/oneof/messages and proto2 required/defaults/
  groups/enums), comparing verdicts, fields and bytes against libprotobuf
  3.21.12 C++ and Python protobuf, including 1 MiB payload cases.
- gRPC protocol differential/spec suite: `tests/grpc_test.py` and
  `tests/grpc_driver.anl` covering framing, compression, split-invariance,
  fuzz, status/trailers/details, timeouts, percent-encoding, metadata
  validation, and streaming call state machines.
- AnLang logic suites: `tests/logic_test.anl` and `tests/logic_pb_test.anl`.
- Benchmark harness: libprotobuf C++ (`tests/bench/bench_pb.cpp`) vs
  angrpc `--cpu native`/`--cpu baseline` (`tests/bench/bench_angrpc.anl`),
  3 × 15 alternating rounds with `taskset -c 0`, memory limits, and timeout.

### Changed

- Performance (Round 6): optimized the C ABI hot paths in `src/capi.anl`
  (inline helpers, one-byte field/varint fast paths, lean varint scanners,
  direct frame encode/decode/parse and `clz`-based varint sizing) and the
  2-byte `grpc_frame_encode_to_buffer` path (unchecked byte loads after the
  length check). `capi_sum_roundtrip` improved 0.58x→0.88x (53→30 ns),
  `capi_sum_encode` 0.14x→0.19x (21→14 ns), `capi_varint_roundtrip`
  0.75x→0.81x; main suite `framing_encode` 1.31x, small protobuf 1.97–2.93x,
  stream 1.70x. New `make bench-full` (`tests/bench/bench_full.cpp`,
  `run_full_bench.py`) and 3 × 9 callgrind/Ir evidence are recorded in
  `docs/BENCHMARKS.md`; remaining floors (copy-bound large encode,
  validation-bound `framing_decode` 0.50x, C ABI export-bound small calls)
  are documented with root causes.
- Performance (Round 5): `grpc_frame_peek` uses unchecked string loads after
  its explicit bounds/header checks, reducing the benchmark to 14.5 Ir/op and
  1.0 ns median (0.51x of the 6-Ir C++ header-read reference) while keeping
  flag-first error precedence and adding offset/precedence/wrap tests; legacy
  `grpc_message_frames` unchanged. Small-message, streaming, and
  `framing_encode` ratios retained; `large64k_encode`/`large1m_encode`
  verified single-copy at the host memcpy floor (98.9-99.2% of Ir in glibc
  copy), with Round 5 tables and copy-floor evidence in `docs/BENCHMARKS.md`.
- Performance (Round 4): `grpc_frame_encode_to_buffer` writes exact 7-byte
  small frames with two `store_u32_le` calls (1.35x vs C++ minimal
  reference); `grpc_frame_peek` provides a 19 Ir/op, 1.2 ns stateless
  single-frame parse (legacy streaming parser retained and benchmarked as
  `framing_stream_parse`); small-message and streaming performance unchanged;
  Round 4 benchmark tables and callgrind/Ir evidence added to
  `docs/BENCHMARKS.md`.
- Performance (Round 3): compiled schema field metadata and message fast-path
  flags; handle-cached field plans and compact records for proto3 32-bit scalar
  messages; inlined scalar decode/encode fast paths and cached encoded size for
  flat `pb_encode_to_buffer` (using `bytes.copy_from_str`/`llvm.memmove` for
  large payloads); bulk uncompressed framing parser with compact event storage
  and shared payload pins; small-frame encode fast path and inlined framing
  helpers. Benchmark report and README tables updated with before/after results.

## [0.1.0] - 2026-12-20

Initial public release of the pure-AnLang protobuf wire codec and sans-IO gRPC
protocol layer.

### Added

- Protobuf wire codec: canonical varints (10-byte limit, overflow rejection,
  negative int32 10-byte form), zigzag, fixed32/64, float/double, strings/bytes
  with UTF-8 validation, length-delimited nested messages, groups, packed and
  unpacked repeated fields, oneof, maps, enums, proto2 required/default
  semantics, recursion-depth and message-size limits, and unknown-field
  preservation.
- `FileDescriptorSet` schema loader (`protoc --descriptor_set_out` `.pb`):
  messages, fields, enums, oneofs, maps, packed options, proto3/proto2 syntax,
  with canonical field-number sorting and reflection accessors.
- Zero-copy message handles backed by `std::vec<u32>` records and reusable
  encode buffers; `pb_decode`, `pb_encode`, `pb_calc_size`, field accessors,
  submessage handles and `pb_set_*` / `pb_add_*` builders.
- gRPC message framing: incremental 5-byte header parser, split-invariance,
  compressed-flag/encoding consistency, frame/message size limits, gzip and
  deflate decompression with size caps, event queue, and frame encoders.
- gRPC semantics: request/response header validation, metadata flattening and
  validation (including `-bin` base64), status/trailers parsing and resolution
  (including trailers-only and HTTP-status fallback), percent-encoded
  `grpc-message`, `grpc-status-details-bin` `google.rpc.Status` parsing,
  `grpc-timeout` parse/format, and unary/streaming/bidi call state machines for
  client and server roles.
- Test CLI (`build/angrpc`) exposing protobuf round-trip/dump, frame
  encode/parse, status, timeout and header validation commands.
