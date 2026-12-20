<div align="center">

# angrpc

### A zero-copy protobuf wire codec and sans-IO gRPC protocol layer written in AnLang.

**Protobuf wire format (proto3 + common proto2 features), gRPC message framing, status/trailers, metadata, timeouts, and call state machines — no sockets, no I/O, no event loop.**

[![MIT license](https://img.shields.io/badge/license-MIT-f4c430?style=flat-square)](LICENSE)
[![CI](https://github.com/Antruly/angrpc/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/Antruly/angrpc/actions/workflows/ci.yml)
[![AnLang](https://img.shields.io/badge/AnLang-1-22d3ee?style=flat-square)](https://github.com/Antruly/AnLang)
[![Status](https://img.shields.io/badge/status-pre--1.0%20%C2%B7%20in%20development-orange?style=flat-square)](#status)

**English** · [简体中文](README.zh-CN.md)

[Overview](#overview) · [Quick start](#quick-start) · [API](#api) · [Compliance](#compliance) · [Benchmarks](#benchmarks) · [Documentation](#documentation)

</div>

> [!NOTE]
> angrpc is a protocol library, not a transport, HTTP/2 implementation, or server. It does not open sockets, bind ports, run an event loop, or do TLS. Its HTTP/2 boundary is the decoded header/trailer list (name/value pairs after HPACK) plus DATA payload bytes. Callers bring their own HTTP/2 transport and feed bytes/headers in whatever split the network delivers.

## Overview

angrpc implements the wire-level half of a gRPC stack in pure AnLang, with a small dependency-free codebase:

- **Protobuf wire codec.** Varint (canonical shortest form, 10-byte limit, overflow rejection, 10-byte negative `int32`), zigzag, fixed32/64, float/double, length-delimited strings/bytes/messages, groups (start/end matching), packed and unpacked repeated fields, oneof, map entries, enums (unknown values preserved), proto2 required/default semantics, and unknown-field preservation. UTF-8 is validated on `string` fields; recursion depth and message size are configurable (defaults: depth 100, 64 MiB).
- **Schema from `FileDescriptorSet`.** `protoc --descriptor_set_out` output (`.pb`) is loaded directly; message/field/enum/oneof/map/packed metadata is decoded and resolved, and fields are sorted into canonical field-number order.
- **Handles and zero-copy spans.** Decoded messages are reusable handles backed by a `std::vec` of `u32` records. Length-delimited fields point into the input buffer (pinned) or internal buffers; accessors return offsets/lengths and `str.slice` views without copying. Encoding writes into a reusable bytes buffer.
- **gRPC framing.** Incremental `Compressed-Flag(1) + Length(4, big-endian) + Message` parser with arbitrary input splitting, frame/message size limits, strict compressed-flag vs `grpc-encoding` consistency, and gzip/deflate decompression through the AnLang standard library's zlib bindings with decompressed-size caps.
- **gRPC call semantics.** Unary, server-streaming, client-streaming, and bidi state machines (client and server roles); request/response header validation (`:method`, `:path`, `:scheme`, `:authority`, `te`, `content-type`); trailers-only responses; status resolution rules (`grpc-status`, HTTP status fallback, missing trailers); percent-encoded `grpc-message`; `grpc-status-details-bin` (base64 `google.rpc.Status`); `grpc-timeout` parse/format; metadata validation including `-bin` base64 checks.
- **Differential testing.** Protobuf encode/decode is compared against official C++ libprotobuf 3.21.12 (oracle driver) and Python `google.protobuf` 4.21.12 for verdicts, field values, and re-encoded bytes. gRPC semantics are checked against independent Python reference logic, spec vectors, split-invariance cases, and fuzzed/mutated frames.

## Quick start

Requirements: the AnLang toolchain (`anlangc` + standard library), `clang`/`clang++`, GNU Make, and Python 3.12 for the test harnesses. The Makefile defaults to the workspace toolchain snapshot and can be overridden:

```sh
make check                 # anlangc check on src and test drivers
make build                 # build/angrpc, logic tests, pb/grpc drivers (--cpu native)
make test                  # logic_test, logic_pb_test, pb_test.py, grpc_test.py
make build-bench           # libprotobuf C++ bench, angrpc native + baseline
make bench                 # 3 x 15-round alternating benchmark table
```

Overrides:

```make
ANLANGC ?= /home/zwy/projects/wsrpc-refs/toolchain/anlangc
ANLANG_STD ?= /home/zwy/projects/wsrpc-refs/toolchain/std
PROTOBUF_DIR ?= /home/zwy/projects/wsrpc-refs/protobuf
CC := clang
CXX := clang++
PYTHON ?= /usr/bin/python3.12
```

The verdict CLI (`build/angrpc`) exposes the protocol layer for manual checks:

```sh
build/angrpc pb-roundtrip build/schemas/benchmark.pb benchmark.SumRequest 08011002
build/angrpc pb-dump      build/schemas/benchmark.pb benchmark.SumRequest 08011002
build/angrpc frame-encode 08011002
build/angrpc frame-parse  0 000000000408011002
build/angrpc timeout      100m
```

Metadata is flattened as repeated `u32le name_len, name, u32le value_len, value` records. `tests/grpc_test.py` shows how to build it with `grpc_meta_*` or Python.

## API

Sources live in [`src/`](src): `wire.anl` (varints/zigzag/fixed/tags), `pb.anl` (message decode/encode/accessors/builders), `schema.anl` (`FileDescriptorSet` loader), `float_bits.anl`, `model.anl` (error/type/status constants and result types), `grpc_frame.anl` (framing + zlib), `grpc_headers.anl`, `grpc_meta.anl`, `grpc_status.anl`, `grpc_call.anl`, `api.anl` (façade helpers), and `main.anl` (CLI).

### Protobuf

```anl
(import "fs.anl" (only read_file))
(import "../src/hex.anl" (only hex_decode_or))
(import "../src/schema.anl"
  (only pb_schema_load_checked pb_schema_free pb_schema_find_msg))
(import "../src/pb.anl"
  (only pb_msg_new pb_msg_free pb_decode pb_encode pb_field_i64))

(let sbytes (call read_file "schema.pb"))       ; protoc --descriptor_set_out
(let sr (call pb_schema_load_checked sbytes))
(let schema (get sr handle))                     ; sr.code = 0 on success
(let mid (call pb_schema_find_msg schema "benchmark.SumRequest"))
(let h (call pb_msg_new schema mid))
(let r (call pb_decode h (call hex_decode_or "08011002" "")))
;; r.code, r.field_count, r.consumed
(let a (call pb_field_i64 h (const u64 0)))     ; 1
(let b (call pb_field_i64 h (const u64 1)))     ; 2
(let out (call pb_encode h))                     ; canonical bytes
(call pb_msg_free h)
(call pb_schema_free schema)
```

Decode entry points: `pb_decode(h, bytes)` and `pb_decode_with_limits(h, bytes, max_size, max_depth)`. Accessors: `pb_field_count`, `pb_field_number`, `pb_field_type`, `pb_field_is_unknown`, `pb_field_u64`, `pb_field_i64`, `pb_field_f64`, `pb_field_f32`, `pb_field_span_off`, `pb_field_span_len`, `pb_field_bytes`, `pb_field_string`, `pb_submsg`, `pb_field_find`. Builders: `pb_set_*`, `pb_add_*`, `pb_encode_to_buffer`, `pb_calc_size`. Result codes are in `model.anl` (`pb_ok` = 0, `pb_error_message`).

### gRPC framing

```anl
(import "../src/grpc_frame.anl"
  (only grpc_frames_new grpc_message_frames grpc_frames_end grpc_frames_free
        grpc_event_count grpc_event_type grpc_event_msg grpc_frame_encode))

(let p (call grpc_frames_new (const u64 4194304) (const u32 0) (const u64 4194304)))
;; decoder: 0 identity, 1 gzip, 2 deflate; returns 0 or a grpc_err_* code
(let err (call grpc_message_frames p chunk (const u64 0) (str.len chunk)))
;; events: 1 msg_start, 2 msg_complete, 3 error; grpc_event_msg returns the payload
(let n (call grpc_event_count p))
(let msg (call grpc_event_msg p (const u64 1)))
(let tail (call grpc_frames_end p))
(call grpc_frames_free p)

(let frame (call grpc_frame_encode msg))         ; 5-byte header + payload
```

`grpc_frames_new_ex(max_frame, encoding, max_msg, strict)` allows non-strict mixed compression modes for testing; `grpc_frames_reset` reuses the parser across streams.

### gRPC status, metadata, and calls

```anl
(import "../src/grpc_status.anl"
  (only grpc_status_parse grpc_status_resolve grpc_timeout_parse
        grpc_timeout_format grpc_message_escape grpc_message_unescape))
(import "../src/grpc_call.anl"
  (only grpc_call_new_typed grpc_call_free grpc_on_headers grpc_on_data
        grpc_on_trailers grpc_on_end_stream grpc_call_state grpc_call_final_status))

(let sr (call grpc_status_parse trailers_meta))
;; sr.code, sr.raw_code, sr.has_status, sr.message, sr.details_ok, ...
(let resolved (call grpc_status_resolve http_status saw_trailers trailers_meta))

(let h (call grpc_call_new_typed (const u32 0) (const u32 0))) ; client, unary
(let rc (call grpc_on_headers h response_meta))
(let rc2 (call grpc_on_data h data (const u64 0) (str.len data) (const bool true)))
(let rc3 (call grpc_on_trailers h trailers_meta))
(let rc4 (call grpc_on_end_stream h))
(let st (call grpc_call_final_status h))
(call grpc_call_free h)
```

Roles: `0` client, `1` server; RPC types: `0` unary, `1` server-streaming, `2` client-streaming, `3` bidi. Events (`grpc_call_event_*`) report request/response headers, messages, trailers, final status, and errors. Duplicate singleton metadata, invalid names/values, non-base64 `-bin` values, and content-type/te/pseudo-header violations are rejected with `grpc_err_*` codes (see `model.anl`).

## Compliance

The functional authorities are **protobuf 3.21.12** (C++ libprotobuf and Python `google.protobuf`) and the **gRPC over HTTP/2 specification / grpc-go semantics**.

- `tests/logic_test.anl` — AnLang unit assertions for wire, float bits, gRPC framing/compression, metadata, status, timeouts, and call state machines.
- `tests/logic_pb_test.anl` — AnLang unit assertions for schema loading, decode/encode, nesting, maps, oneofs, packed fields, and proto2.
- `tests/pb_test.py` + `tests/pb_driver.anl` + `tests/cpp/pb_oracle.cpp` — **5225 protobuf cases** (1913 valid, 3283 invalid): verdicts compared with C++ libprotobuf and Python protobuf, decoded field values compared with Python, and re-encoded bytes compared with C++ (about 1330 exact byte matches; about 280 classified lenient differences, mostly unspecified map iteration order plus strict varint-overflow/proto2-UTF-8 rules; exact/lenient counts vary slightly between runs with libprotobuf map order). **0 mismatches.**
- `tests/grpc_test.py` + `tests/grpc_driver.anl` — **962 checks, 0 failures**: framing/gzip/deflate, split-invariance at byte/step boundaries, fuzzed frames against an independent Python reference parser, status/trailers/trailers-only/status-details, timeout parsing, percent-encoding, metadata validation, and all four RPC shapes for both roles.

The few intentional strictness differences from libprotobuf (varint overflow rejection, UTF-8 validation on proto2 strings) and the test methodology are documented in [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md).

## Benchmarks

Measured on Linux x86_64 (`Intel Core Ultra 5 125H`), `taskset -c 0`, `clang++ -O3 -march=native` (libprotobuf 3.21.12 C++) vs `anlangc --cpu native` / `--cpu baseline` with `ANLANG_CLANG=scripts/clang_o3.sh`, 3 × 15 alternating rounds = 45 samples per tool/entry, **median / min ns per operation**. Full protocol, caveats, and bottleneck notes are in [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md).

<!-- BENCH_TABLE_START -->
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
<!-- BENCH_TABLE_END -->

Notes on interpretation:

- `large64k_decode` and `large1m_decode` are **zero-copy span decodes** (angrpc validates framing and returns a span into the input; it does not copy the blob), whereas libprotobuf copies the `bytes` payload into a `std::string`. The large multiples reflect this architectural difference, not byte-copy throughput.
- `framing_encode` / `framing_decode` compare angrpc's full frame build/parse-and-event API against a minimal 5-byte header + `memcpy` C++ reference (not a libprotobuf API).
- `unary_pb_frame` (C++) does 5-byte framing + protobuf parse/serialize only; `unary_roundtrip` (angrpc) additionally validates request headers, materialises frame events, and parses status trailers, so the two rows are not directly equivalent.
- **Phase 1 performance target** (≥1.5–2× faster than libprotobuf C++ encode/decode) is **not met** overall: small-message decode is near parity (0.98×/1.16×), encode is 0.51–0.82×, large encode is 0.66–0.81×, and framing is slower. The zero-copy decode path is faster for large payloads by design. **Phase 2** (30% above the HttpArena gRPC leaders) was **not measured**; those servers include full HTTP/2/TLS/network stacks and are outside this sans-IO repository. Bottlenecks are listed in [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md).

## Documentation

- [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md) — protobuf/gRPC semantics, differential test corpus, classified deviations, and test commands.
- [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) — benchmark environment, workloads, raw results, and bottleneck analysis.
- [`CONTRIBUTING.md`](CONTRIBUTING.md), [`GOVERNANCE.md`](GOVERNANCE.md), [`SECURITY.md`](SECURITY.md), [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md), [`DISCLAIMER.md`](DISCLAIMER.md), [`AGENTS.md`](AGENTS.md), [`CHANGELOG.md`](CHANGELOG.md), [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

## Status

Pre-1.0 and under active development. The protobuf codec, schema loader, gRPC framing/status/metadata/call state machines, and differential suites pass on Linux x86_64 with the pinned AnLang toolchain snapshot. Known limitations: protobuf C++/Python oracle and `protoc` are external development dependencies; optional `anhttp2` HPACK/HTTP2 integration for an end-to-end unary benchmark is not included; full HTTP/2/TLS/server transport is out of scope; performance goals are partially met as described above.

## License

[MIT](LICENSE) © 2026 zhuweiye. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md): protobuf (`protoc`, libprotobuf, Python protobuf/grpcio) is used only as external test/benchmark references and is not distributed in this repository.
