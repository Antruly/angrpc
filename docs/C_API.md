# angrpc C ABI

`make lib` builds `build/libangrpc.so` from `src/capi.anl`; the public header
is [`include/angrpc.h`](../include/angrpc.h). The library is a Linux ELF
x86-64 shared object intended for C11 and C++ callers (`extern "C"`). It
depends only on libc/runtime (`ldd build/libangrpc.so` shows `libc.so.6` and
`ld-linux-x86-64.so.2`).

```sh
make lib          # anlangc build --shared --cpu native src/capi.anl -o build/libangrpc.so
make capi-test    # ctypes smoke (413 checks) + C11 smoke (96 checks)
make bench-capi   # optional local microbenchmark vs a minimal C reference
```

Link with `-Lbuild -langrpc -Wl,-rpath,'$ORIGIN'` or load with `dlopen`/`dlsym`.
The C ABI covers the unary gRPC request/response path needed by a wire-level
handler: uncompressed 5-byte length-prefixed framing, protobuf varint and
length-delimited field get/put, status/message/timeout helpers, metadata
validation and a metadata builder, and flattened header validation.

## Design and ABI rules

- **Caller buffers, two-stage outputs.** Every frame, field, string/bytes,
  message, timeout and status-name output uses the same buffer contract:
  - `out_len` (and `out_found` / `fail_status` where present) must be non-NULL
    and is zero-initialized on entry.
  - `out == NULL && cap == 0` is a size query. A non-empty result returns
    `ANGRPC_ERR_BUFFER_TOO_SMALL` with `*out_len = required`; an empty result
    returns `ANGRPC_OK` with `*out_len = 0`.
  - `out == NULL && cap > 0` is `ANGRPC_ERR_INVALID_ARGUMENT`.
  - `cap < required` returns `ANGRPC_ERR_BUFFER_TOO_SMALL` with
    `*out_len = required` and leaves `out` untouched.
  - `cap >= required` writes `required` bytes. If `cap > required`, a trailing
    NUL is written at `out[required]` (not counted in `*out_len`).
  - Strings/bytes may contain embedded NUL; always use `*out_len`.
- **Ownership.** Input buffers are borrowed only for the call. Outputs are
  copied into caller buffers; no internal pointer is returned. The only
  library-owned state is the metadata builder handle `angrpc_meta` (`int64_t`,
  `> 0`) created by `angrpc_meta_new()` and released by `angrpc_meta_free()`.
  `h <= 0` is a no-op for free/add/serialize/validate; using a freed handle or
  double-freeing it is undefined behaviour.
- **Threading.** Handles are single-threaded. The AnLang runtime keeps
  process-global allocation state without a lock; synchronize calls externally
  or isolate runtimes per thread (for example `dlmopen(LM_ID_NEWLM, ...)` or
  separate `.so` copies). Buffer operations that do not allocate have no shared
  mutable state, but message escaping/unescaping, timeout formatting, status
  resolution, metadata/header validation and the metadata builder allocate on
  the shared runtime, so the same locking rule applies to them.
- **Bounds.** Input pointer/length pairs with `len > 0` require non-NULL
  pointers; `len == 0` permits NULL. Lengths above `2^48` are rejected with
  `ANGRPC_ERR_INVALID_ARGUMENT`. Field numbers must be in `1..2^29-1`.
- **Semantics alignment.** The core framing/field rules mirror the documented
  protocol modules and the libuvcpp `grpc_*` helper contract (5-byte big-endian
  length prefix, uncompressed-only frames on decode/unary, negative `int32`
  sign-extended to a 10-byte varint, last duplicate scalar wins, wire types
  1/2/5 skipped, unknown/groups wire types 3/4/6/7 rejected, missing int32
  default 0). Buffer-too-small uses an explicit error code plus required length
  instead of `std::string` appends, and missing fields report
  `ANGRPC_OK + found=false + value=0` instead of `UV_ENOENT`.

### Local error codes

| Code | Value | Meaning |
| --- | ---: | --- |
| `ANGRPC_OK` | 0 | success |
| `ANGRPC_ERR_INVALID_ARGUMENT` | -1 | null pointer/zero length mismatch, invalid field number/handle, input length limit |
| `ANGRPC_ERR_NO_MEMORY` | -2 | runtime allocation failure |
| `ANGRPC_ERR_BUFFER_TOO_SMALL` | -3 | size query or caller buffer too small (`*out_len` set, `out` untouched) |
| `ANGRPC_ERR_TRUNCATED` | -4 | not enough bytes for a varint, tag, field payload or frame |
| `ANGRPC_ERR_INVALID` | -5 | malformed encoding (overflow, wire type, trailing bytes in exact decode, invalid timeout, corrupt metadata) |
| `ANGRPC_ERR_TOO_LARGE` | -6 | frame/message length exceeds `max_msg` or `UINT32_MAX` |
| `ANGRPC_ERR_FLAG` | -7 | compressed flag rejected/non-zero on uncompressed decode, or flag > 1 in `frame_peek` |
| `ANGRPC_ERR_UTF8` | -8 | invalid UTF-8 in a string field or `grpc-message` operation |

Frame decode maps libuvcpp-style conditions as: incomplete bytes →
`ANGRPC_ERR_TRUNCATED` (libuvcpp `UV_ENODATA`), over limit →
`ANGRPC_ERR_TOO_LARGE` (`UV_EMSGSIZE`), compressed flag ≠ 0 →
`ANGRPC_ERR_FLAG` (`UV_EINVAL`), other malformed bytes →
`ANGRPC_ERR_INVALID` (`UV_EINVAL`).

Header/metadata validation returns positive `grpc_err_*` codes from
`src/model.anl` (`0` valid): 1 invalid compressed flag, 2 frame length limit,
3 unsupported encoding, 4 flag/encoding mismatch, 5 decompression failed,
6 decompressed size limit, 7 truncated frame, 8 invalid metadata name,
9 invalid metadata value, 10 invalid base64 `-bin`, 11 duplicate singleton,
12 non-200 HTTP status, 13 invalid content-type, 14 invalid call state
transition, 15 missing trailers/status, 16 invalid timeout, 17 message size
limit, 18 missing `te: trailers`, 19 invalid pseudo-header, 20 status-details
contradiction/malformed, 21 invalid argument.

## Exported functions (31)

Exported symbols are exactly the `angrpc_*` functions below (verified with
`nm -D --defined-only build/libangrpc.so`).

### Varints

| Function | Behaviour |
| --- | --- |
| `int64_t angrpc_varint_get(const uint8_t *data, size_t len, uint64_t *out_value, uint64_t *out_consumed)` | Decode one protobuf varint (1..10 bytes, non-canonical encodings accepted). `*out_consumed = 1..10` on success. `TRUNCATED` if bytes end early; `INVALID` if the 10th byte has a continuation bit or value > 1. Trailing bytes are left unconsumed. |
| `int64_t angrpc_varint_put(uint64_t value, uint8_t *out, size_t cap, size_t *out_len)` | Encode a canonical 1..10 byte varint using buffer semantics. |

### Protobuf fields

| Function | Behaviour |
| --- | --- |
| `angrpc_field_get_int32/int64/uint64(data, len, field, out_value, out_found)` | Scan a message for the last matching wire-type-0 occurrence of `field`. Missing → `OK`, value 0, `found=false`. Found → `OK`, `found=true`; int32/int64 truncate to the low 32/64 bits (negative 10-byte encodings read back negative). Malformed/truncated → negative error. |
| `angrpc_field_get_string/bytes(data, len, field, out, cap, out_len, out_found)` | Read the last wire-type-2 occurrence of `field`. Missing → `OK`, len 0, `found=false`. Present → `found=true`; on size query or too-small returns `BUFFER_TOO_SMALL` with `*out_len = payload_len` (and `found=true`). `string` validates strict UTF-8 (`ERR_UTF8`); `bytes` does not. |
| `angrpc_field_put_int32/int64/uint64(out, cap, field, value, out_len)` | Encode tag + varint. Negative signed values sign-extend to 64 bits and encode as 10-byte varints. Value 0 is still encoded; proto3 default elision is the caller's choice. |
| `angrpc_field_put_string/bytes(out, cap, field, value, value_len, out_len)` | Encode tag + length + payload. `string` validates input UTF-8 first (`ERR_UTF8`); `bytes` writes raw bytes. |

Field scanning skips wire types 1 (8 bytes), 2 (length+payload) and 5 (4 bytes)
for unknown or mismatched fields, and rejects wire types 3/4/6/7 and field
number 0.

### gRPC frames

| Function | Behaviour |
| --- | --- |
| `angrpc_frame_encode(msg, msg_len, max_msg, out, cap, out_len)` | Encode one frame with compressed flag 0. Rejects `msg_len > max_msg` or `> UINT32_MAX` with `TOO_LARGE`. |
| `angrpc_frame_peek(data, len, max_msg, out_flag, out_declared, out_consumed)` | Inspect/validate the first frame without copying its payload. Accepts flag 0 or 1 (rejects >1 with `ERR_FLAG`), rejects declared length > `max_msg` (`TOO_LARGE`), requires the full payload (`TRUNCATED`), and writes `*out_consumed = 5 + declared` on success. Output pointers are optional. |
| `angrpc_frame_decode(data, len, max_msg, out, cap, out_len, consumed)` | Decode the first frame from a stream buffer (trailing frames allowed). Flag must be 0 (`ERR_FLAG`). `*consumed = 5 + payload_len` only on success; 0 on failure including size query/too-small. |
| `angrpc_frame_decode_exact(data, len, max_msg, out, cap, out_len)` | Same as decode, but rejects trailing bytes with `ERR_INVALID`. |
| `angrpc_parse_unary_body(body, len, max_msg, out, cap, out_len, fail_status)` | Require exactly one uncompressed frame (empty body → `ERR_INVALID`) and copy the payload. On framing/protocol failure writes the gRPC status to use into `*fail_status`: `RESOURCE_EXHAUSTED` (8) for `TOO_LARGE`, `INVALID_ARGUMENT` (3) for `INVALID`/`TRUNCATED`/`FLAG`/oversized input length. `*fail_status` is initialized to `-1` and stays `-1` on success and on argument/buffer errors. |

### Status, message, timeout and headers

| Function | Behaviour |
| --- | --- |
| `angrpc_status_name(code, out, cap, out_len)` | Copy canonical status name for 0..16 (`UNKNOWN` otherwise). |
| `angrpc_message_escape/unescape(msg, msg_len, out, cap, out_len)` | Percent-encode / permissively decode `grpc-message` values using the core rules (bytes `0x20..0x24`, `0x26..0x7E` literal; others `%XX` uppercase; invalid escapes kept literally on decode). |
| `angrpc_timeout_parse(data, len, out_ns)` | Parse `grpc-timeout` (1..8 digits + `H`/`M`/`S`/`m`/`u`/`n`) into nanoseconds. Invalid/overflowing values return `ERR_INVALID` and `*out_ns = 0` (the core `grpc_err_timeout` code is not returned here). |
| `angrpc_timeout_format(ns, out, cap, out_len)` | Format nanoseconds with the largest fitting unit (`0n`, `1u`, `123m`, `1H`, ...). |
| `angrpc_status_resolve(http_status, saw_trailers, meta, meta_len)` | Resolve the final gRPC status code from HTTP status, trailers presence and flattened trailers metadata (non-200 short-circuits via HTTP mapping; otherwise parses `grpc-status`, falling back to UNKNOWN when trailers arrived or INTERNAL when they did not). Negative local code for bad arguments/allocation failure. |
| `angrpc_http_status_to_code(http_status)` | Map non-200 HTTP status to a gRPC code (400→13, 401→16, 403→7, 404→12, 429/502/503/504→14, otherwise 2). |
| `angrpc_request_headers_validate(meta, meta_len, out_encoding)` | Validate flattened request headers; returns 0 or positive `grpc_err_*`, or negative local code. `out_encoding` receives 0 identity / 1 gzip / 2 deflate (0 absent/parse-failed). |
| `angrpc_response_headers_validate(meta, meta_len, out_encoding, out_http_status)` | Validate flattened response headers; `out_http_status` receives parsed `:status` (may still be reported on other validation errors, e.g. missing content-type on `:status 200`). |

Flattened metadata format: repeated `u32le name_len, name bytes, u32le
value_len, value bytes` records (same as the core API and `tests/grpc_test.py`).

### Metadata builder handle

| Function | Behaviour |
| --- | --- |
| `angrpc_meta_new(void)` | Create a metadata builder handle (`> 0`) or 0 on allocation failure. |
| `angrpc_meta_add(h, name, name_len, value, value_len)` | Copy and append one raw name/value pair. Rejects non-positive handles and null pointers with non-zero length. |
| `angrpc_meta_serialize(h, out, cap, out_len)` | Copy the flattened metadata bytes using buffer semantics. |
| `angrpc_meta_validate(h)` | Validate the builder's metadata list; returns 0 or positive `grpc_err_*` (negative for non-positive handle). |
| `angrpc_meta_free(h)` | Release a builder handle; `h <= 0` is a no-op. |

## Compatibility notes vs libuvcpp helpers

- `grpc_frame_decode`/`grpc_frame_decode_exact`/`grpc_field_get_int32` in
  libuvcpp use `UV_E*` return codes and append/return `std::string` values. The
  C ABI uses the local `ANGRPC_ERR_*` codes and caller buffers; error classes
  map as shown above. `frame_peek` is an additional inspection helper that
  accepts compressed flag 1 so callers can observe it; unary decode still
  rejects compressed frames because the C ABI does not expose gzip/deflate.
- `grpc_field_get_int32` returns `UV_ENOENT` for a missing field; the C ABI
  returns `ANGRPC_OK` with `found=false` and value 0. Encoded bytes for
  `put_int32`, duplicate last-wins scanning, wire-type skipping and negative
  int32 sign-extension are identical, verified by the sum request/response
  vectors (`field1=3, field2=4` → request `00 00 00 00 04 08 03 10 04`, reply
  `00 00 00 00 02 08 07`; existing `SumReq(a=150,b=1)` → `08 96 01 10 01`,
  reply 151 → `08 97 01`).
- C ABI frame functions do not support streamed/partial state, gzip/deflate
  decompression, schema-driven messages, nested/tree protobuf parsing, or call
  state machines. `angrpc_parse_unary_body` with `max_msg` is the direct
  unary-server request path; response encoding uses `field_put_*` +
  `frame_encode`.

## Test coverage

`make capi-test` runs both tests under `ulimit -v 2 GiB` / 60 s timeouts:

- `tests/capi_smoke.py` (ctypes, **413 checks, 0 failures**): varint boundaries
  and malformed inputs; int32/int64/uint64 boundaries including negative
  sign-extended 10-byte values; missing/duplicate/wrong-wire/unknown field
  scanning; string UTF-8 and raw bytes; size queries, buffer-too-small
  untouched buffers, exact-cap and trailing-NUL rules; invalid handles and NULL
  arguments; framed stream decoding and `consumed`; compressed/truncated/
  oversized frames; unary `fail_status` mapping; sum request/response byte
  vectors; status names/resolution; escaping/unescaping roundtrips and
  permissive vectors; timeout parse/format vectors; metadata builder and
  validation vectors; request/response header validation vectors from
  `tests/grpc_test.py`.
- `tests/capi_c_smoke.c` (C11, compiled with
  `clang -std=c11 -O2 -Wall -Wextra -Werror`, **96 checks, 0 failures**):
  header/enum layout, varints, sum request/response byte vectors, field error
  cases, frame error codes/peek/stream/exact/unary, status/escape/timeout,
  metadata builder/validation, header validation, and handle free/no-op rules.

The header also compiles cleanly as C++17 (`extern "C"`). `docs/COMPLIANCE.md`
and the READMEs record the same check counts.

## Microbenchmark (local C ABI vs minimal C reference)

`make bench-capi` runs `build/bench_capi` (clang 18, `-O3 -march=native`,
`taskset -c 0`, 5 repeats, samples converted to ns/op; 1,000,000 iterations for
small entries, 5,000 for 64 KiB, 300 for 1 MiB). The reference is a local
minimal C helper implementing the same wire contract in the libuvcpp style
(not a compiled libuvcpp build), and this is **not** an HttpArena or HTTP/2
result. Ratio is reference / angrpc (<1 means angrpc is slower).

| Entry | iters | median ns/op | min ns/op | ref/angrpc |
| --- | ---: | ---: | ---: | ---: |
| `capi_sum_encode` (two `put_int32` + `frame_encode`) | 1,000,000 | 21.18 | 21.00 | 0.14x |
| `capi_sum_roundtrip` (unary parse + two get + reply put/encode) | 1,000,000 | 53.39 | 51.81 | 0.58x |
| `capi_frame_encode_large_64k` | 5,000 | 2515.99 | 2437.32 | 0.83x |
| `capi_frame_decode_large_64k` | 5,000 | 2108.77 | 2020.67 | 0.93x |
| `capi_frame_encode_large_1m` | 300 | 51815.99 | 50177.75 | 0.88x |
| `capi_frame_decode_large_1m` | 300 | 45306.18 | 44256.47 | 1.01x |
| `capi_varint_roundtrip` | 1,000,000 | 22.42 | 21.85 | 0.75x |

The small-message gap is dominated by C ABI call/argument checks and runtime
buffer helpers; large payloads are copy-bandwidth-bound (the copy loop in
`src/capi.anl` is optimized by clang at `-O3`; no callgrind attribution was
collected for this microbenchmark). These numbers are from one shared-host
run and will vary; the tree's primary benchmark suite (`make bench`, 3 × 15
alternating rounds) is unchanged.

## Limitations

- Linux ELF x86-64 only (the pinned AnLang compiler only exports C ABI shared
  libraries for that target; Windows/macOS export is not implemented).
- No compressed frame decoding/decompression, incremental frame parser, call
  state machine, schema/reflection/dump helpers, or nested message field
  parsing in the C ABI. Only wire types 0/2 field get/put and skipping of
  wire types 1/2/5 are exposed.
- `angrpc_status_resolve` returns only the final status code; `grpc-message`
  decoding, `grpc-status-details-bin` parsing, and raw status diagnostics are
  not exposed.
- `angrpc_field_get_string` validates strict UTF-8 for every string field
  because the C ABI has no schema/proto2 syntax context; wire-level proto2
  leniency is not selectable here.
- Escaping/timeout/status/header/metadata validation functions copy inputs into
  AnLang runtime `bytes`/`string` values internally, so they allocate; only
  the frame/field/varint/UTF-8 paths are allocation-free aside from optional
  metadata builder handles.
- The optional `bench-capi` comparison uses a local minimal C reference rather
  than a compiled libuvcpp library; no HttpArena/libuvcpp integration is
  included in this repository.
