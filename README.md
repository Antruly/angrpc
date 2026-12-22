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
- **Handles and zero-copy spans.** Decoded messages are reusable handles backed by a `std::vec` of `u32` records. The schema loader compiles per-field tag/kind/flag metadata and message fast-path flags; proto3 32-bit scalar messages use compact records and inline scalar codecs. Length-delimited fields point into the input buffer (pinned) or internal buffers; accessors return offsets/lengths and `str.slice` views without copying. Encoding writes into a reusable bytes buffer, with flat messages using a position-based overwrite path and `llvm.memmove` for payloads.
- **gRPC framing.** Incremental `Compressed-Flag(1) + Length(4, big-endian) + Message` parser with arbitrary input splitting, frame/message size limits, strict compressed-flag vs `grpc-encoding` consistency, and gzip/deflate decompression through the AnLang standard library's zlib bindings with decompressed-size caps.
- **gRPC call semantics.** Unary, server-streaming, client-streaming, and bidi state machines (client and server roles); request/response header validation (`:method`, `:path`, `:scheme`, `:authority`, `te`, `content-type`); trailers-only responses; status resolution rules (`grpc-status`, HTTP status fallback, missing trailers); percent-encoded `grpc-message`; `grpc-status-details-bin` (base64 `google.rpc.Status`); `grpc-timeout` parse/format; metadata validation including `-bin` base64 checks.
- **Differential testing.** Protobuf encode/decode is compared against official C++ libprotobuf 3.21.12 (oracle driver) and Python `google.protobuf` 4.21.12 for verdicts, field values, and re-encoded bytes. gRPC semantics are checked against independent Python reference logic, spec vectors, split-invariance cases, and fuzzed/mutated frames.
- **C ABI shared library.** `make lib` builds `build/libangrpc.so` with `include/angrpc.h` (C11 / `extern "C"`, libc-only dependency): uncompressed unary gRPC frame encode/peek/decode, protobuf varint and int32/int64/uint64/string/bytes field get/put, status/message/timeout helpers, metadata builder and flattened header validation. Outputs use caller buffers with two-stage size-query/buffer-too-small/NUL semantics; ownership, error codes and single-threaded runtime rules are documented in [`docs/C_API.md`](docs/C_API.md).

## Quick start

Requirements: the AnLang toolchain (`anlangc` + standard library), `clang`/`clang++`, GNU Make, and Python 3.12 for the test harnesses. The Makefile defaults to the workspace toolchain snapshot and can be overridden:

```sh
make check                 # anlangc check on src and test drivers
make build                 # build/angrpc, logic tests, pb/grpc drivers (--cpu native)
make test                  # logic_test, logic_pb_test, pb_test.py, grpc_test.py
make build-bench           # libprotobuf C++ bench, angrpc native + baseline
make bench                 # 3 x 15-round alternating benchmark table
make lib                   # build/libangrpc.so from src/capi.anl + include/angrpc.h
make capi-test             # ctypes (424 checks) + C11 (96 checks) C ABI smoke tests
make capi-full-test       # full C ABI suites: ctypes (211 checks) + C11 (90 checks)
make h2-test              # HTTP/2 e2e (643, h2c + TLS 1.3/ALPN h2) + curl/nghttp2 interop (36, h2c + HTTPS)
make bench-capi            # local C ABI microbenchmark vs minimal C reference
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

Sources live in [`src/`](src): `wire.anl` (varints/zigzag/fixed/tags), `pb.anl` (message decode/encode/accessors/builders), `schema.anl` (`FileDescriptorSet` loader), `float_bits.anl`, `model.anl` (error/type/status constants and result types), `grpc_frame.anl` (framing + zlib), `grpc_headers.anl`, `grpc_meta.anl`, `grpc_status.anl`, `grpc_call.anl`, `api.anl` (façade helpers), `capi.anl` (C ABI exports for `include/angrpc.h`), and `main.anl` (CLI).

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
        grpc_event_count grpc_event_type grpc_event_msg grpc_frame_encode
        grpc_frame_peek grpc_frame_peek_status grpc_frame_peek_len))

(let p (call grpc_frames_new (const u64 4194304) (const u32 0) (const u64 4194304)))
;; decoder: 0 identity, 1 gzip, 2 deflate; returns 0 or a grpc_err_* code
(let err (call grpc_message_frames p chunk (const u64 0) (str.len chunk)))
;; events: 1 msg_start, 2 msg_complete, 3 error; grpc_event_msg returns the payload
(let n (call grpc_event_count p))
(let msg (call grpc_event_msg p (const u64 1)))
(let tail (call grpc_frames_end p))
(call grpc_frames_free p)

(let frame (call grpc_frame_encode msg))         ; 5-byte header + payload

;; stateless single-frame check (no allocation/parser state):
;; packed (status << 40) | (flag << 32) | msg_len
(let pk (call grpc_frame_peek frame (const u64 0) (str.len frame)))
(let st (call grpc_frame_peek_status pk))        ; 0 = ok, else grpc_err_*
(let n (call grpc_frame_peek_len pk))            ; declared message length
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

### C ABI

`include/angrpc.h` and `build/libangrpc.so` expose the legacy 31-symbol unary path plus the full extension (134 exported `angrpc_*` symbols total: all-wire fields, compression, status/details, call handles for unary/client-stream/server-stream/bidi with deadline/cancel/RST, and schema-backed message handles; `ldd` shows only libc/runtime). A separate opt-in C++ adapter (`build/libangrpc_transport.so`) implements the transport-neutral C ABI over `libanhttp2.so` and gRPC-over-H2 client/server helpers; see [`docs/TRANSPORT.md`](docs/TRANSPORT.md). The legacy snippet remains compatible:

```c
#include "angrpc.h"
uint8_t msg[16], frame[32], out[16], reply_msg[8], reply[32];
size_t n1 = 0, n2 = 0, flen = 0, rlen = 0, rn = 0, rflen = 0;
angrpc_field_put_int32(msg, sizeof msg, 1, 3, &n1);
angrpc_field_put_int32(msg + n1, sizeof msg - n1, 2, 4, &n2);
angrpc_frame_encode(msg, n1 + n2, ANGRPC_DEFAULT_MAX_MESSAGE, frame, sizeof frame, &flen);
int64_t fail = -1;
angrpc_parse_unary_body(frame, flen, ANGRPC_DEFAULT_MAX_MESSAGE, out, sizeof out, &rlen, &fail);
int32_t a = 0, b = 0;
bool fa = false, fb = false;
angrpc_field_get_int32(out, rlen, 1, &a, &fa);
angrpc_field_get_int32(out, rlen, 2, &b, &fb);
angrpc_field_put_int32(reply_msg, sizeof reply_msg, 1, a + b, &rn);
angrpc_frame_encode(reply_msg, rn, ANGRPC_DEFAULT_MAX_MESSAGE, reply, sizeof reply, &rflen);
```

All functions return `ANGRPC_OK` (0) or a negative `ANGRPC_ERR_*` code (header validation returns positive `grpc_err_*`, status resolution returns 0..16); `angrpc_*_free` releases opaque metadata/call/schema/message handles. See [`docs/C_API.md`](docs/C_API.md) for the full buffer contract, error codes, ownership/thread rules, new API families, compatibility notes with the libuvcpp `grpc_*` helpers, and the local microbenchmark.

## Compliance

The functional authorities are **protobuf 3.21.12** (C++ libprotobuf and Python `google.protobuf`) and the **gRPC over HTTP/2 specification / grpc-go semantics**.

- `tests/logic_test.anl` — AnLang unit assertions for wire, float bits, gRPC framing/compression, metadata, status, timeouts, and call state machines.
- `tests/logic_pb_test.anl` — AnLang unit assertions for schema loading, decode/encode, nesting, maps, oneofs, packed fields, and proto2.
- `tests/pb_test.py` + `tests/pb_driver.anl` + `tests/cpp/pb_oracle.cpp` — **5225 protobuf cases** (1913 valid, 3283 invalid): verdicts compared with C++ libprotobuf and Python protobuf, decoded field values compared with Python, and re-encoded bytes compared with C++ (about 1300–1340 exact byte matches; about 270–300 classified lenient differences, mostly unspecified map iteration order plus strict varint-overflow/proto2-UTF-8 rules; exact/lenient counts vary slightly between runs with libprotobuf map order). **0 mismatches.**
- `tests/grpc_test.py` + `tests/grpc_driver.anl` — **962 checks, 0 failures**: framing/gzip/deflate, split-invariance at byte/step boundaries, fuzzed frames against an independent Python reference parser, status/trailers/trailers-only/status-details, timeout parsing, percent-encoding, metadata validation, and all four RPC shapes for both roles.
- `tests/capi_smoke.py` (ctypes) + `tests/capi_c_smoke.c` (C11) — **424 + 96 checks, 0 failures**: legacy C ABI varint/field/frame boundary and error vectors, sum request/response bytes (`3+4 → 7` and `150+1 → 151`), string/bytes/search rules, buffer-too-small/size-query/NUL semantics, metadata builder/validation, header validation, status/timeout/escape vectors, and handle/free rules.
- `tests/capi_full_smoke.py` (ctypes) + `tests/capi_full_c_smoke.c` (C11) — **211 + 90 checks, 0 failures**: full C ABI extension including all-wire fields, gzip/deflate frames with bomb bounds, status/details, all four call types with deadline/cancel/RST/interleaving, schema-backed nested/packed/map/oneof/proto3-optional/unknown-preservation/proto2-required differential tests against Python protobuf, and a 150-case mutate/random fuzz loop.
- `make h2-test` — HTTP/2 adapter end-to-end suite **643 checks**: every scenario (unary, client/server/bidi streaming, metadata, compression, trailers-only/status details, deadline/cancel RST_STREAM, 300 KiB flow control, 8-stream multiplexing, keepalive PING) runs once over the in-memory h2c pump and once through an OpenSSL TLS 1.3 memory-BIO pump with certificate verification and ALPN `h2`, plus independent `curl 8.5.0` / `nghttp2 1.59.0` HTTP/2 interop **36 checks** (21 POSIX-socket h2c + 15 HTTPS/ALPN h2 via a `--tls` server harness). No independent gRPC C++/Python/Go peer is installed on this host, so gRPC-to-gRPC wire interop is not claimed (see `docs/TRANSPORT.md`).

The few intentional strictness differences from libprotobuf (varint overflow rejection, UTF-8 validation on proto2 strings) and the test methodology are documented in [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md).

## Benchmarks

Measured on Linux x86_64 (`Intel Core Ultra 5 125H`), `taskset -c 0`, `clang++ -O3 -march=native` (libprotobuf 3.21.12 C++) vs `anlangc --cpu native` / `--cpu baseline` with `ANLANG_CLANG=scripts/clang_o3.sh`, 3 × 15 alternating rounds = 45 samples per tool/entry, **median / min ns per operation**. Full protocol, caveats, and bottleneck notes are in [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md).

<!-- BENCH_TABLE_START -->
| entry | iters | libprotobuf C++ (ns) | angrpc native (ns) | angrpc baseline (ns) | C++/angrpc native | C++/angrpc baseline |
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
<!-- BENCH_TABLE_END -->

Notes on interpretation:

- `large64k_decode` and `large1m_decode` are **zero-copy span decodes** (angrpc validates framing and returns a span into the input; it does not copy the blob), whereas libprotobuf copies the `bytes` payload into a `std::string`. The large multiples reflect this architectural difference, not byte-copy throughput.
- `framing_encode` compares angrpc's small-frame encode fast path (`grpc_frame_encode_to_buffer`, two `store_u32_le` writes) against a minimal 5-byte header + `memcpy` C++ reference (not a libprotobuf API).
- `framing_decode` compares the stateless single-frame `grpc_frame_peek` (bounds/flag/length validation, packed result, no allocation or event record) against the same minimal 5-byte header read. `framing_stream_parse` (angrpc only) retains the previous `grpc_message_frames` + event-access workload for before/after reference.
- `unary_pb_frame` (C++) does 5-byte framing + protobuf parse/serialize only; `unary_roundtrip` (angrpc) additionally validates request headers, materialises frame events, and parses status trailers, so the two rows are not directly equivalent.
- **Round 8 performance:** 3 × 15 alternating rounds on a shared host (load ~11–12; absolute times are inflated, ratios/minima and Ir are the stable evidence). Small-message protobuf decode/encode 2.05–2.67× vs libprotobuf C++, 100-message stream 1.74×, framing encode 1.29× (min ratio 1.36×); `framing_decode` is 0.47× vs the unchecked 0.4 ns reference but **1.5× faster than the fair validated reference** (`framing_decode_checked` 1.5/1.3 ns vs 1.0/0.8 ns; 1.6× on minima); `large64k_encode` 1.06× / `large1m_encode` 1.00× sit at the same-size raw `memcpy` floor (2222.5 ns / 51.1 µs) — one mandatory payload copy, 99% of encode time in the copy routine in callgrind, 97% of execution in glibc memcpy for libprotobuf. C ABI: `capi_varint_roundtrip` 1.42×, `capi_sum_roundtrip` 1.00× (parity; empty 5-call floor 14.2 ns median), `capi_sum_encode` 0.24× (its 3 empty exported calls alone cost 9.7 ns median / 8.5 ns min, above the ~2.7 ns inlined reference), large frame lanes 0.94–1.01× (one copy at the raw `memcpy` floor: 2047 ns / 49.0 µs median; angrpc 2205–2241 ns / 49.4–50.5 µs). Full ABI/H2 baselines improved substantially (unary call 1.72 µs, stream batch 36.7 µs, large64k call 3.13 µs, metadata 280 ns, status/details 281 ns, H2 unary 27.4 µs, H2 64 KiB echo 398 µs) with all ABI/H2 test suites passing; raw samples are in `results/round8/` (`results/baseline_r8/` holds the pre-change 3 × 5 baseline). **Phase 2** (30% above HttpArena gRPC leaders) was **not measured**.

## Documentation

- [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md) — protobuf/gRPC semantics, differential test corpus, classified deviations, and test commands.
- [`docs/BENCHMARKS.md`](docs/BENCHMARKS.md) — benchmark environment, workloads, raw results, and bottleneck analysis.
- [`docs/C_API.md`](docs/C_API.md) — C ABI shared library: build, buffer/ownership/thread rules, error codes, 134 exported functions (legacy 31 plus call/stream/schema/compression extensions), compatibility notes, tests, and local microbenchmark.
- [`docs/TRANSPORT.md`](docs/TRANSPORT.md) — transport-neutral C ABI, libanhttp2 adapter, gRPC-over-H2 helpers, end-to-end tests and curl/nghttp2 interop status.
- [`CONTRIBUTING.md`](CONTRIBUTING.md), [`GOVERNANCE.md`](GOVERNANCE.md), [`SECURITY.md`](SECURITY.md), [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md), [`DISCLAIMER.md`](DISCLAIMER.md), [`AGENTS.md`](AGENTS.md), [`CHANGELOG.md`](CHANGELOG.md), [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

## Status

Pre-1.0 and under active development. The protobuf codec, schema loader, gRPC framing/status/metadata/call state machines, full C ABI, transport-neutral HTTP/2 adapter, and differential suites pass on Linux x86_64 with the pinned AnLang toolchain snapshot. Known limitations: protobuf C++/Python oracle and `protoc` are external development dependencies; the test/sample anhttp2 adapter is h2c-only (TLS/event loop outside the core library; the test harness adds an OpenSSL TLS 1.3 pump and a `--tls` socket server checked by curl HTTPS) and no independent gRPC peer is installed for gRPC-to-gRPC interop; retries/interceptors/load balancing/health/reflection/generated stubs are out of scope; small-message, streaming and `framing_encode` reference targets are met; large-payload encode is copy-bandwidth-bound (one mandatory copy at the host `memcpy` floor), framing decode is 0.47× of a trivial unchecked reference but faster than the fair validated reference, and C ABI small-call/large-copy lanes are bounded by export-call floors and one mandatory copy (details and raw evidence in `docs/BENCHMARKS.md` and `results/round8/`).

## License

[MIT](LICENSE) © 2026 zhuweiye. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md): protobuf (`protoc`, libprotobuf, Python protobuf/grpcio) is used only as external test/benchmark references and is not distributed in this repository.
