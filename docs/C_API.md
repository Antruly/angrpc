# angrpc C ABI

`make lib` builds `build/libangrpc.so` from `src/capi.anl`; the public header
is [`include/angrpc.h`](../include/angrpc.h). The library is a Linux ELF
x86-64 shared object intended for C11 and C++ callers (`extern "C"`). It
depends only on libc/runtime (`ldd build/libangrpc.so` shows `libc.so.6` and
`ld-linux-x86-64.so.2`).

```sh
make lib            # anlangc build --shared --cpu native src/capi.anl -o build/libangrpc.so
make capi-test      # legacy ctypes smoke (413 checks) + C11 smoke (96 checks)
make capi-full-test # full ABI ctypes suite (211 checks) + full C11 suite (90 checks)
make bench-capi     # optional local microbenchmark vs a minimal C reference
```

Link with `-Lbuild -langrpc -Wl,-rpath,'$ORIGIN'` or load with `dlopen`/`dlsym`.
The original 31-symbol C ABI (preserved unchanged) covers the unary
gRPC request/response path needed by a wire-level handler. The full extension
(103 additional symbols, 134 exported total) adds all-wire-type protobuf field
helpers, compression and compressed frames, status/details parsing, a complete
sans-IO call handle for unary/client-stream/server-stream/bidi RPCs with
deadline/cancel/RST_STREAM semantics, and a schema-backed message API with
nested/packed/map/oneof/unknown preservation.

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

## Full C ABI extension

`include/angrpc.h` documents the full surface and exact ownership rules. New
symbols complement the legacy 31 functions without changing their semantics.

### All-wire protobuf field helpers

`angrpc_field_get_fixed32/fixed64/float/double/sint32/sint64/bool` and
matching `angrpc_field_put_*` cover wire types 0, 1 and 5 (in addition to the
legacy int32/int64/uint64/string/bytes functions). Last occurrence wins;
a field number with a different wire type is treated as absent using protobuf
unknown-field skip rules. `angrpc_field_get_raw()` returns the exact encoded
bytes (tag plus value) of the last occurrence of a field across wire types
0/1/2/5, so unknown fields can be stored and re-emitted byte-for-byte.
Varint/fixed encoders use the same two-stage buffer contract.

### Compression and compressed frames

- `angrpc_compress(enc, ...)` / `angrpc_decompress(enc, max_out, ...)` support
  identity (0), gzip (1) and deflate/zlib (2). Decompression is bounded by
  `max_out`; outputs exceeding the bound return `ANGRPC_ERR_TOO_LARGE`,
  corrupt streams return `ANGRPC_ERR_INVALID`.
- `angrpc_frame_encode_compressed(msg, len, enc, max_msg, ...)` enforces
  `max_msg` on the uncompressed message and sets compressed flag 1 for
  gzip/deflate.
- `angrpc_frame_decode_ext(data, len, enc, max_msg, out, cap, out_len,
  consumed, out_flag)` decodes one frame, copies flag-0 payloads directly (with
  `max_msg` bound) and decompresses flag-1 payloads with `max_msg` bound;
  flag 1 with identity encoding is `ANGRPC_ERR_INVALID`, flag > 1 is
  `ANGRPC_ERR_FLAG`, truncated input is `ANGRPC_ERR_TRUNCATED`.

### Status, metadata and details

`angrpc_meta_count()` / `angrpc_meta_get()` inspect flattened metadata.
`angrpc_status_parse_meta()` extracts `grpc-status`, status parse error and
presence. `angrpc_status_message_from_meta()` unescapes `grpc-message`;
`angrpc_status_details_from_meta()` returns the base64-decoded
`google.rpc.Status` bytes; `angrpc_status_details_message_from_meta()` and
`angrpc_status_details_code_from_meta()` expose its fields.

### Sans-IO call handle

`angrpc_call_new(role, rpc_type)` (role 0 client / 1 server; rpc_type 0
unary, 1 server-streaming, 2 client-streaming, 3 bidi) returns an opaque
`angrpc_call` handle.

- **State and input:** `angrpc_call_begin_request` validates client request
  metadata (positive `grpc_err_*` on failure); `angrpc_call_on_headers` feeds
  response headers (client), request headers or response headers (server);
  `angrpc_call_on_data` feeds raw DATA bytes including compressed frames and
  optional remote END_STREAM; `angrpc_call_on_message` feeds one unframed
  message; `angrpc_call_on_end_stream`, `angrpc_call_on_trailers` and
  `angrpc_call_request_close` drive half-close and completion.
- **Bidi interleaving:** server response headers are accepted after request
  headers for server-streaming/bidi RPCs, client streaming sends remain legal
  after response headers arrive, and request and response halves track
  independent closure.
- **Outbound messages:** `angrpc_call_send_message` validates state/limits,
  encodes and commits a gRPC frame (identity/gzip/deflate), and reports the
  compressed flag. Buffer-too-small and NULL/0 size queries return
  `ANGRPC_ERR_BUFFER_TOO_SMALL` with the required length without mutating call
  state or send counters.
- **Deadline/cancel/RST:** the host drives its own clock.
  `angrpc_call_set_deadline` / `angrpc_call_set_timeout(..., now_ns)` store an
  absolute deadline; `angrpc_call_check_timeout(now_ns)` returns 1 and
  terminates the call with `DEADLINE_EXCEEDED` once expired.
  `angrpc_call_cancel()` terminates with `CANCELLED`. Both set a one-shot
  `angrpc_call_take_rst()` flag so the transport emits RST_STREAM(CANCEL).
  `angrpc_call_on_rst(code)` maps received RST_STREAM codes: CANCEL (8) ->
  CANCELLED, REFUSED_STREAM (7) -> UNAVAILABLE, ENHANCE_YOUR_CALM (11) ->
  RESOURCE_EXHAUSTED, other codes -> UNAVAILABLE; terminal RST after a
  completed call is ignored.
- **Events/status/trailers:** `angrpc_call_event_count/type/code/seq/
  compressed/data/len` expose the call event log (types 1 request_headers,
  2 response_headers, 3 message, 4 trailers, 5 status, 6 error);
  `angrpc_call_events_clear` releases event payloads. `angrpc_call_status_code/
  message/details/details_message/details_code` and `angrpc_call_trailers`
  expose the final status and metadata, including trailers-only responses,
  error statuses and `grpc-status-details-bin`. Terminations synthesized by
  deadline/cancel/RST also carry a parseable `grpc-status`/`grpc-message`.

### Schema-backed messages

- `angrpc_schema_load(fds, len, &schema)` loads a `FileDescriptorSet`
  (`ANGRPC_ERR_SCHEMA` on malformed input); `angrpc_schema_find_msg`,
  `angrpc_schema_msg_count` and `angrpc_schema_field_info` (type, label,
  packed, oneof, nested message id) inspect it.
- `angrpc_message_new(schema, msg_id)` creates a message handle;
  `angrpc_message_decode` / `angrpc_message_encode` use the same protobuf
  engine as the AnLang layer (proto3 + proto2, all wire types, nested
  messages/groups, packed repeated, maps, oneofs, proto3 optional presence,
  required-field validation and unknown-field preservation).
- Field mutators: `set_u64/i64/bool/f64/f32/bytes/string/msg` and matching
  `add_*` for repeated fields; string setters validate UTF-8 first
  (`ANGRPC_ERR_UTF8`) and bytes are copied. `set_msg`/`add_msg` transfer
  ownership of a newly created child handle on success; on failure the caller
  still owns the child.
- Reflection: `angrpc_message_field_count`, `angrpc_message_field_info`
  (number, wire type, unknown flag, schema type, submessage flag),
  `angrpc_message_field_find`, and value accessors `field_u64/i64/f64/f32/
  bytes/string`. `angrpc_message_field_child()` returns a BORROWED child
  handle valid until the parent is modified or freed; it must not be freed.
- `angrpc_message_validate_required()` enforces proto2 required fields before
  encoding; decode also rejects missing required fields.

### Full C ABI tests

`make capi-full-test` runs:
- `tests/capi_full_smoke.py` (**211 checks, 0 failures**): every new function,
  Python-protobuf differential encoding/decoding (Scalars all-wire types,
  Complex nested/packed/unpacked/map/oneof/proto3-optional/enums/bytes/unknown
  tail preservation, proto2 required/packed/group/defaults), gzip/deflate
  round-trips and bomb bounds, metadata/status/details vectors, all four call
  types including compressed response, trailers-only, deadline/cancel/RST
  mappings, limits/events, and a 150-case mutate/random fuzz loop.
- `tests/capi_full_c_smoke.c` (C11, `-Wall -Wextra -Werror`, **90 checks,
  0 failures**): all-wire fields, compression/frames, status/metadata, unary
  and client-stream call handles, deadline/cancel/RST, schema/message
  nested/packed/unknown/proto2-required tests from pure C.

## Microbenchmark (local C ABI vs minimal C reference)

`make bench-capi` runs `build/bench_capi` (clang 18, `-O3 -march=native`,
`taskset -c 0`, 5 repeats, samples converted to ns/op; 1,000,000 iterations for
small entries, 5,000 for 64 KiB, 300 for 1 MiB). The reference is a local
minimal C helper implementing the same wire contract in the libuvcpp style
(not a compiled libuvcpp build), and this is **not** an HttpArena or HTTP/2
result. Ratio is reference / angrpc (<1 means angrpc is slower).

| Entry | iters | median ns/op | min ns/op | ref/angrpc |
| --- | ---: | ---: | ---: | ---: |
| `capi_sum_encode` (two `put_int32` + `frame_encode`) | 1,000,000 | 13.85 | 12.30 | 0.19x |
| `capi_sum_roundtrip` (unary parse + two get + reply put/encode) | 1,000,000 | 30.20 | 26.34 | 0.88x |
| `capi_frame_encode_large_64k` | 5,000 | 2252.50 | 2007.52 | 0.82x |
| `capi_frame_decode_large_64k` | 5,000 | 1877.09 | 1686.82 | 0.94x |
| `capi_frame_encode_large_1m` | 300 | 45177.41 | 38517.11 | 0.89x |
| `capi_frame_decode_large_1m` | 300 | 39692.84 | 34122.16 | 0.99x |
| `capi_varint_roundtrip` | 1,000,000 | 18.07 | 15.94 | 0.81x |

Latest run: 3 × 9 = 27 samples/entry, `taskset -c 0`, host load
`6.92 7.11 6.78` before / `7.16 7.16 6.80` after. Round 6 optimizations in
`src/capi.anl` (inline hot helpers, one-byte fast paths for `field_put_varint`,
lean varint field scanners with a one-byte-tag/one-byte-varint fast path, direct
frame encode/decode/parse checks, unchecked 2-byte frame encoding, `clz`-based
varint length) improved `capi_sum_roundtrip` from 0.58x to 0.88x (53→30 ns),
`capi_sum_encode` from 0.14x to 0.19x (21→14 ns) and `capi_varint_roundtrip`
from 0.75x to 0.81x (22→18 ns).

Remaining gaps and root causes:

- **Small C ABI calls (0.19–0.88x).** The minimal C reference inlines every
  operation into the benchmark loop with no error/buffer checks (~3 ns for two
  field puts plus frame encode). Every angrpc call crosses a shared-library
  export boundary and enforces the two-stage buffer contract (NULL/zero checks,
  size/store `out_len`, trailing NUL, field-number/limit validation, and
  trailing byte semantics). Callgrind inclusive counts for the current library
  are 31 Ir per `field_put_int32`, 103 Ir per `field_get_int32`, 102.5 Ir per
  4-byte `frame_encode`, 106 Ir per `parse_unary_body`, 85 Ir per
  `varint_put` and 179 Ir per `varint_get`; even with an empty body, five
  cross-library calls cannot match an inlined unchecked loop.
- **Large encode/decode (0.82–0.99x).** Both sides perform one memory copy;
  angrpc's inlined 128-byte AVX copy loop is within 1–18% of glibc's
  `memcpy`/`memmove` (same-core floor measured 2025 ns for 64 KiB and 45.9 µs
  for 1 MiB), so no algorithmic headroom remains without a faster copy
  primitive than the runtime provides.
- **Full ABI / H2 benchmarks.** `make bench-full` (`tests/bench/bench_full.cpp`
  + `run_full_bench.py`) reports absolute/internal baselines (no independent
  gRPC implementation installed): 3 × 9 runs give `cabi_call_unary` 2.80 µs/op
  (357k calls/s), `cabi_stream_100` 48.4 µs/100-msg batch, `cabi_large64k`
  65.5 µs, gzip compress/decompress 4 KiB 59.3 µs / 7.65 µs, metadata
  build+validate 959 ns, cancel 1.01 µs, deadline 1.05 µs, status/details
  1.87 µs; in-memory libanhttp2 pair: `h2_unary_echo` 26.6 µs/op (37.6k RPS),
  `h2_stream_10` 34.5 µs/call, `h2_large64k_echo` 644 µs, `h2_multiplex_8`
  159 µs/batch (6.3k batches/s, ~50k calls/s), `h2_ping` 1.49 µs. Internal
  same-host ratios: H2 unary / direct C ABI unary 9.48×, H2 64 KiB echo /
  C ABI 64 KiB send 9.83×. Callgrind inclusive Ir/op is documented in
  `docs/BENCHMARKS.md`.

## Limitations

- Linux ELF x86-64 only (the pinned AnLang compiler only exports C ABI shared
  libraries for that target; Windows/macOS export is not implemented).
- The C ABI call handle is sans-IO: sockets, TLS, HTTP/2 framing, HPACK,
  flow control, event loops and retry/interceptor/load-balancing layers are
  outside this library (the repository's HTTP/2 adapter is a separate C++
  test/sample transport described in `docs/TRANSPORT.md`).
- Snappy compression is not implemented; supported encodings are identity,
  gzip and deflate/zlib.
- `grpc_health`/reflection/generated service stubs and retries/hedging are
  upper-layer concerns not implemented as generated code.
- `angrpc_field_get_string` validates strict UTF-8 for every string field
  because the standalone field API has no schema/proto2 syntax context; the
  schema-backed `angrpc_message_*` API uses the schema's proto2/proto3 rules.
- `angrpc_meta_get()` returns the first value for a repeated metadata key;
  iteration of all repeated entries is available at the AnLang layer.
- Decompression-bomb detection retries with a bounded larger output cap to
  distinguish overflow from corrupt input; outputs above that retry ceiling are
  safely rejected but may report `ANGRPC_ERR_INVALID` instead of
  `ANGRPC_ERR_TOO_LARGE`.
- Escaping/timeout/status/header/metadata validation functions copy inputs into
  AnLang runtime `bytes`/`string` values internally, so they allocate; only
  the frame/field/varint/UTF-8 paths are allocation-free aside from optional
  metadata builder handles.
- The optional `bench-capi` comparison uses a local minimal C reference rather
  than a compiled libuvcpp library; no HttpArena/libuvcpp integration is
  included in this repository.
