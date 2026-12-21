#ifndef ANGRPC_H
#define ANGRPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * angrpc C ABI
 *
 * Shared library: build/libangrpc.so (Linux ELF x86-64, System V ABI).
 * Link with -langrpc or load with dlopen(); exported symbols use the
 * angrpc_ prefix. The library has no dependencies beyond libc/runtime.
 *
 * Ownership and lifetimes:
 *   - All frame, protobuf-field, status, timeout, escaping and header
 *     validation functions operate directly on caller buffers. Input pointers
 *     are borrowed only for the duration of the call; outputs are copied into
 *     caller buffers. No pointer into internal storage is ever returned.
 *   - Metadata builder handles are opaque int64_t values (> 0) created by
 *     angrpc_meta_new() and released by angrpc_meta_free(); <= 0 is a no-op
 *     for free, add, serialize and validate. Using a handle after free or
 *     freeing it twice is undefined behavior.
 *   - Threading: every handle is single-threaded. The AnLang runtime keeps
 *     process-global allocation state without a lock; synchronize calls
 *     externally or isolate runtimes per thread (for example with
 *     dlmopen(LM_ID_NEWLM, ...) or separate .so copies). Pure buffer
 *     functions contain no shared mutable state, but they still allocate on
 *     the same runtime for operations that copy into AnLang bytes/string
 *     values (message escaping/timeouts/status/metadata/header validation),
 *     so the same runtime lock applies.
 *
 * Buffer semantics (copy outputs, including string/bytes accessors):
 *   - out_len (and out_found / fail_status when present) must be non-NULL.
 *     *out_len receives the byte length, excluding the optional trailing NUL.
 *   - out == NULL with cap == 0 is a size query. A non-empty value returns
 *     ANGRPC_ERR_BUFFER_TOO_SMALL with *out_len set to the required length;
 *     a zero-length value returns ANGRPC_OK with *out_len = 0.
 *   - out == NULL with cap > 0 is ANGRPC_ERR_INVALID_ARGUMENT.
 *   - cap < need returns ANGRPC_ERR_BUFFER_TOO_SMALL with *out_len = need and
 *     leaves out untouched.
 *   - cap >= need writes need bytes. If cap > need, a trailing NUL is also
 *     written at out[need] (NUL is not counted in *out_len).
 *   - Strings/bytes may contain embedded NUL; always trust *out_len.
 *
 * Error codes: functions returning int64_t return 0 on success, one of the
 * negative ANGRPC_ERR_* local codes below, a positive grpc_err_* code for
 * header/metadata validation (0 = valid), or a gRPC status code (0..16) where
 * documented. Input validation happens before any output is written, and
 * output length/accessor out-parameters are zero-initialized on entry.
 */

typedef enum angrpc_rc {
    ANGRPC_OK = 0,
    ANGRPC_ERR_INVALID_ARGUMENT = -1,
    ANGRPC_ERR_NO_MEMORY = -2,
    ANGRPC_ERR_BUFFER_TOO_SMALL = -3,
    ANGRPC_ERR_TRUNCATED = -4,
    ANGRPC_ERR_INVALID = -5,
    ANGRPC_ERR_TOO_LARGE = -6,
    ANGRPC_ERR_FLAG = -7,
    ANGRPC_ERR_UTF8 = -8,
    ANGRPC_ERR_SCHEMA = -9,
    ANGRPC_ERR_NOT_FOUND = -10
} angrpc_rc;

/* Canonical gRPC status codes (grpc-status). */
typedef enum angrpc_status {
    ANGRPC_STATUS_OK = 0,
    ANGRPC_STATUS_CANCELLED = 1,
    ANGRPC_STATUS_UNKNOWN = 2,
    ANGRPC_STATUS_INVALID_ARGUMENT = 3,
    ANGRPC_STATUS_DEADLINE_EXCEEDED = 4,
    ANGRPC_STATUS_NOT_FOUND = 5,
    ANGRPC_STATUS_ALREADY_EXISTS = 6,
    ANGRPC_STATUS_PERMISSION_DENIED = 7,
    ANGRPC_STATUS_RESOURCE_EXHAUSTED = 8,
    ANGRPC_STATUS_FAILED_PRECONDITION = 9,
    ANGRPC_STATUS_ABORTED = 10,
    ANGRPC_STATUS_OUT_OF_RANGE = 11,
    ANGRPC_STATUS_UNIMPLEMENTED = 12,
    ANGRPC_STATUS_INTERNAL = 13,
    ANGRPC_STATUS_UNAVAILABLE = 14,
    ANGRPC_STATUS_DATA_LOSS = 15,
    ANGRPC_STATUS_UNAUTHENTICATED = 16
} angrpc_status;

/* grpc-encoding values reported by header validation. */
typedef enum angrpc_encoding {
    ANGRPC_ENCODING_IDENTITY = 0,
    ANGRPC_ENCODING_GZIP = 1,
    ANGRPC_ENCODING_DEFLATE = 2
} angrpc_encoding;

/* Protocol constants. */
enum {
    ANGRPC_FRAME_HEADER_SIZE = 5,
    ANGRPC_DEFAULT_MAX_MESSAGE = 4 * 1024 * 1024,
    ANGRPC_DEFAULT_MAX_FRAME = 4 * 1024 * 1024
};
#define ANGRPC_FIELD_NUMBER_MAX 536870911u /* (1u << 29) - 1 */

/* Opaque metadata builder handle (int64_t > 0). */
typedef int64_t angrpc_meta;

/*
 * Protobuf varints.
 *
 * angrpc_varint_get() decodes at most 10 bytes and returns ANGRPC_OK with
 * *out_consumed = 1..10, ANGRPC_ERR_TRUNCATED when the input ends before a
 * terminating byte, or ANGRPC_ERR_INVALID when the 10th byte has a
 * continuation bit set or a value > 1 (64-bit overflow).
 *
 * angrpc_varint_put() encodes value into 1..10 bytes (buffer semantics).
 */
int64_t angrpc_varint_get(const uint8_t *data, size_t len,
                          uint64_t *out_value, uint64_t *out_consumed);
int64_t angrpc_varint_put(uint64_t value, uint8_t *out, size_t cap,
                          size_t *out_len);

/*
 * Protobuf varint / length-delimited fields (wire types 0 and 2 only).
 *
 * Field scanners walk the message in order, skipping known wire types
 * 0 (varint), 1 (8-byte fixed), 2 (length-delimited) and 5 (4-byte fixed) as
 * unknown fields require; wire types 3/4 (groups) and 6/7 are rejected with
 * ANGRPC_ERR_INVALID. If the requested field appears multiple times, the last
 * occurrence with the matching wire type wins (protobuf singular-scalar rule).
 *
 * Get functions:
 *   - missing field: ANGRPC_OK, value = 0 (int/uint) or empty string/bytes,
 *     *out_found = false.
 *   - found field: ANGRPC_OK or ANGRPC_ERR_BUFFER_TOO_SMALL (size query with
 *     *out_len = required length) with *out_found = true; out is untouched on
 *     buffer-too-small. String getters validate UTF-8 and return
 *     ANGRPC_ERR_UTF8 for invalid sequences, leaving out untouched.
 *   - malformed/truncated message: ANGRPC_ERR_INVALID / TRUNCATED.
 *   - int32/int64 getters truncate to the low 32/64 bits, so the 10-byte
 *     sign-extended encoding of negative values reads back as negative.
 *
 * Put functions encode tag + value. Negative int32/int64 values are
 * sign-extended to 64 bits and encoded as 10-byte varints, matching protobuf
 * and the libuvcpp grpc_field_put_int32() helper. Putting value 0 is not
 * omitted: proto3 default-value elision is the caller's decision.
 * String putters validate UTF-8 first; byte putters do not.
 */
int64_t angrpc_field_get_int32(const uint8_t *data, size_t len,
                               uint32_t field, int32_t *out_value,
                               bool *out_found);
int64_t angrpc_field_get_int64(const uint8_t *data, size_t len,
                               uint32_t field, int64_t *out_value,
                               bool *out_found);
int64_t angrpc_field_get_uint64(const uint8_t *data, size_t len,
                                uint32_t field, uint64_t *out_value,
                                bool *out_found);
int64_t angrpc_field_get_string(const uint8_t *data, size_t len,
                                uint32_t field, uint8_t *out, size_t cap,
                                size_t *out_len, bool *out_found);
int64_t angrpc_field_get_bytes(const uint8_t *data, size_t len,
                               uint32_t field, uint8_t *out, size_t cap,
                               size_t *out_len, bool *out_found);
int64_t angrpc_field_put_int32(uint8_t *out, size_t cap, uint32_t field,
                               int32_t value, size_t *out_len);
int64_t angrpc_field_put_int64(uint8_t *out, size_t cap, uint32_t field,
                               int64_t value, size_t *out_len);
int64_t angrpc_field_put_uint64(uint8_t *out, size_t cap, uint32_t field,
                                uint64_t value, size_t *out_len);
int64_t angrpc_field_put_string(uint8_t *out, size_t cap, uint32_t field,
                                const uint8_t *value, size_t value_len,
                                size_t *out_len);
int64_t angrpc_field_put_bytes(uint8_t *out, size_t cap, uint32_t field,
                               const uint8_t *value, size_t value_len,
                               size_t *out_len);

/*
 * gRPC length-prefixed frames: 1-byte compressed flag + 4-byte big-endian
 * declared length + message payload. The header size is 5 bytes.
 *
 * angrpc_frame_encode() always writes compressed flag 0 and rejects
 * message_len > max_msg or > UINT32_MAX with ANGRPC_ERR_TOO_LARGE.
 *
 * angrpc_frame_peek() inspects and validates the first frame without copying
 * its payload. It accepts compressed flag 0 or 1 (rejecting > 1 with
 * ANGRPC_ERR_FLAG), rejects declared length > max_msg with
 * ANGRPC_ERR_TOO_LARGE, and returns ANGRPC_ERR_TRUNCATED unless the full
 * declared payload is present. Output pointers are optional (NULL allowed);
 * on success *out_consumed = 5 + declared length.
 *
 * angrpc_frame_decode() decodes the first uncompressed frame from a stream
 * buffer; trailing bytes are allowed and *consumed receives 5 + payload_len
 * on success (0 on failure, including size queries and buffer-too-small).
 * Compressed flag != 0 is ANGRPC_ERR_FLAG. Payload gets copied via buffer
 * semantics.
 *
 * angrpc_frame_decode_exact() additionally rejects trailing bytes with
 * ANGRPC_ERR_INVALID.
 *
 * angrpc_parse_unary_body() requires the body to be exactly one uncompressed
 * frame (empty body is ANGRPC_ERR_INVALID) and copies the message payload to
 * the caller buffer. On framing/protocol failure it returns the negative
 * local code and, when fail_status is non-NULL, writes the gRPC status code
 * to use (ANGRPC_STATUS_RESOURCE_EXHAUSTED for TOO_LARGE,
 * ANGRPC_STATUS_INVALID_ARGUMENT for INVALID/TRUNCATED/FLAG/oversized input).
 * fail_status is initialized to -1 at entry and remains -1 on success and on
 * argument/buffer errors.
 */
int64_t angrpc_frame_encode(const uint8_t *msg, size_t msg_len,
                            uint64_t max_msg, uint8_t *out, size_t cap,
                            size_t *out_len);
int64_t angrpc_frame_peek(const uint8_t *data, size_t len, uint64_t max_msg,
                          uint32_t *out_flag, uint64_t *out_declared,
                          uint64_t *out_consumed);
int64_t angrpc_frame_decode(const uint8_t *data, size_t len, uint64_t max_msg,
                            uint8_t *out, size_t cap, size_t *out_len,
                            uint64_t *consumed);
int64_t angrpc_frame_decode_exact(const uint8_t *data, size_t len,
                                  uint64_t max_msg, uint8_t *out, size_t cap,
                                  size_t *out_len);
int64_t angrpc_parse_unary_body(const uint8_t *body, size_t len,
                                uint64_t max_msg, uint8_t *out, size_t cap,
                                size_t *out_len, int64_t *fail_status);

/*
 * Status, grpc-message, grpc-timeout and HTTP status helpers.
 *
 * angrpc_status_name() copies the canonical status name for 0..16 ("UNKNOWN"
 * otherwise).
 *
 * angrpc_message_escape() / angrpc_message_unescape() percent-encode and
 * permissively decode grpc-message values using the same rules as the core
 * gRPC module (bytes 0x20..0x24, 0x26..0x7E are left literal; other bytes
 * become %XX uppercase; unescape keeps invalid escapes literally).
 *
 * angrpc_timeout_parse() parses 1..8 ASCII digits + H/M/S/m/u/n into
 * nanoseconds; malformed or overflowing values return ANGRPC_ERR_INVALID.
 * angrpc_timeout_format() formats nanoseconds with the largest fitting unit
 * (H/M/S/m/u/n), e.g. 0 -> "0n".
 *
 * angrpc_http_status_to_code() maps a non-200 HTTP status to a gRPC code
 * (400->INTERNAL, 401->UNAUTHENTICATED, 403->PERMISSION_DENIED,
 * 404->UNIMPLEMENTED, 429/502/503/504->UNAVAILABLE, otherwise UNKNOWN).
 *
 * angrpc_status_resolve() resolves the final gRPC status code from HTTP
 * status, whether trailers arrived, and flattened trailers metadata. A
 * non-200 HTTP status short-circuits to the mapped code; otherwise grpc-status
 * is parsed from metadata, falling back to UNKNOWN (trailers seen) or
 * INTERNAL (no trailers).
 */
int64_t angrpc_status_name(int64_t code, uint8_t *out, size_t cap,
                           size_t *out_len);
int64_t angrpc_message_escape(const uint8_t *msg, size_t msg_len, uint8_t *out,
                              size_t cap, size_t *out_len);
int64_t angrpc_message_unescape(const uint8_t *msg, size_t msg_len,
                                uint8_t *out, size_t cap, size_t *out_len);
int64_t angrpc_timeout_parse(const uint8_t *data, size_t len,
                             uint64_t *out_ns);
int64_t angrpc_timeout_format(uint64_t ns, uint8_t *out, size_t cap,
                              size_t *out_len);
int64_t angrpc_http_status_to_code(uint64_t http_status);
int64_t angrpc_status_resolve(uint64_t http_status, bool saw_trailers,
                              const uint8_t *meta, size_t meta_len);

/*
 * Flattened metadata / header validation.
 *
 * Metadata is a sequence of records:
 *   u32le name_len, name bytes, u32le value_len, value bytes
 * as produced by angrpc_meta_serialize(). Validation returns 0 (valid) or a
 * positive grpc_err_* code (1..21; see docs/C_API.md for the table) or a
 * negative ANGRPC_ERR_* local code for bad arguments/allocation failure.
 * out_encoding receives 0 identity / 1 gzip / 2 deflate (0 when absent or
 * when encoding parsing failed); out_http_status receives the parsed :status
 * value (0 when absent or parsing failed before it was established; it may
 * still report a parsed :status on other validation errors). Both output
 * pointers are optional and zeroed at entry.
 */
int64_t angrpc_request_headers_validate(const uint8_t *meta, size_t meta_len,
                                        uint32_t *out_encoding);
int64_t angrpc_response_headers_validate(const uint8_t *meta, size_t meta_len,
                                         uint32_t *out_encoding,
                                         uint64_t *out_http_status);

/*
 * Metadata builder handle (opaque int64_t).
 *
 * angrpc_meta_new() returns a handle > 0 or 0 on allocation failure.
 * angrpc_meta_add() appends one raw name/value pair (names/values are copied)
 * and returns ANGRPC_OK or a negative local code.
 * angrpc_meta_serialize() copies the flattened record bytes via buffer
 * semantics.
 * angrpc_meta_validate() validates the builder's metadata list and returns
 * 0 or a positive grpc_err_* code (or ANGRPC_ERR_INVALID_ARGUMENT for a
 * non-positive handle).
 * angrpc_meta_free() releases the handle; h <= 0 is a no-op.
 */
angrpc_meta angrpc_meta_new(void);
int64_t angrpc_meta_add(angrpc_meta h, const uint8_t *name, size_t name_len,
                        const uint8_t *value, size_t value_len);
int64_t angrpc_meta_serialize(angrpc_meta h, uint8_t *out, size_t cap,
                              size_t *out_len);
int64_t angrpc_meta_validate(angrpc_meta h);
void angrpc_meta_free(angrpc_meta h);


/*
 * Full-wire protobuf field helpers (wire types 0/1/2/5).
 *
 * The legacy int32/int64/uint64/string/bytes getters above remain unchanged.
 * These additions cover fixed32/sfixed32/float (wire 5), fixed64/sfixed64/
 * double (wire 1), zigzag sint32/sint64 and bool, plus raw field pass-through
 * for unknown-field re-emission. Last occurrence wins; wrong wire type for a
 * field number is treated as absent (unknown-field skip rules).
 */
int64_t angrpc_field_get_fixed32(const uint8_t *data, size_t len,
                                 uint32_t field, uint32_t *out_value,
                                 bool *out_found);
int64_t angrpc_field_get_fixed64(const uint8_t *data, size_t len,
                                 uint32_t field, uint64_t *out_value,
                                 bool *out_found);
int64_t angrpc_field_get_float(const uint8_t *data, size_t len,
                               uint32_t field, float *out_value,
                               bool *out_found);
int64_t angrpc_field_get_double(const uint8_t *data, size_t len,
                                uint32_t field, double *out_value,
                                bool *out_found);
int64_t angrpc_field_get_sint32(const uint8_t *data, size_t len,
                                uint32_t field, int32_t *out_value,
                                bool *out_found);
int64_t angrpc_field_get_sint64(const uint8_t *data, size_t len,
                                uint32_t field, int64_t *out_value,
                                bool *out_found);
int64_t angrpc_field_get_bool(const uint8_t *data, size_t len,
                              uint32_t field, bool *out_value,
                              bool *out_found);
int64_t angrpc_field_put_fixed32(uint8_t *out, size_t cap, uint32_t field,
                                 uint32_t value, size_t *out_len);
int64_t angrpc_field_put_fixed64(uint8_t *out, size_t cap, uint32_t field,
                                 uint64_t value, size_t *out_len);
int64_t angrpc_field_put_float(uint8_t *out, size_t cap, uint32_t field,
                               float value, size_t *out_len);
int64_t angrpc_field_put_double(uint8_t *out, size_t cap, uint32_t field,
                                double value, size_t *out_len);
int64_t angrpc_field_put_sint32(uint8_t *out, size_t cap, uint32_t field,
                                int32_t value, size_t *out_len);
int64_t angrpc_field_put_sint64(uint8_t *out, size_t cap, uint32_t field,
                                int64_t value, size_t *out_len);
int64_t angrpc_field_put_bool(uint8_t *out, size_t cap, uint32_t field,
                              bool value, size_t *out_len);
int64_t angrpc_field_get_raw(const uint8_t *data, size_t len, uint32_t field,
                             uint8_t *out, size_t cap, size_t *out_len,
                             bool *out_found);

/*
 * Compression and compressed gRPC frames.
 *
 * encoding is 0 identity, 1 gzip, 2 deflate/zlib. Decompression is bounded by
 * max_out/max_msg to reject decompression bombs. angrpc_frame_decode_ext()
 * handles both compressed flag 0 (raw copy, max_msg check) and 1
 * (decompress with max_msg bound; flag 1 with encoding 0 is invalid).
 * On malformed compressed data these return ANGRPC_ERR_INVALID, on output
 * limit violations ANGRPC_ERR_TOO_LARGE, on bad compressed flag
 * ANGRPC_ERR_FLAG, and on truncated frames ANGRPC_ERR_TRUNCATED.
 */
int64_t angrpc_compress(uint32_t encoding, const uint8_t *src, size_t src_len,
                        uint8_t *out, size_t cap, size_t *out_len);
int64_t angrpc_decompress(uint32_t encoding, const uint8_t *src,
                          size_t src_len, uint64_t max_out, uint8_t *out,
                          size_t cap, size_t *out_len);
int64_t angrpc_frame_encode_compressed(const uint8_t *msg, size_t msg_len,
                                       uint32_t encoding, uint64_t max_msg,
                                       uint8_t *out, size_t cap,
                                       size_t *out_len);
int64_t angrpc_frame_decode_ext(const uint8_t *data, size_t len,
                                uint32_t encoding, uint64_t max_msg,
                                uint8_t *out, size_t cap, size_t *out_len,
                                uint64_t *consumed, uint32_t *out_flag);

/*
 * Flattened metadata / status introspection.
 *
 * Metadata is the same flattened record list as above. angrpc_meta_count()
 * counts entries, angrpc_meta_get() returns the first value for a name.
 * angrpc_status_parse_meta() extracts code/has_status/err from trailers;
 * details accessors return base64-decoded google.rpc.Status bytes and its
 * embedded message/status code.
 */
int64_t angrpc_meta_count(const uint8_t *meta, size_t meta_len,
                          uint64_t *out_count);
int64_t angrpc_meta_get(const uint8_t *meta, size_t meta_len,
                        const uint8_t *name, size_t name_len,
                        uint8_t *out, size_t cap, size_t *out_len,
                        bool *out_found);
int64_t angrpc_status_parse_meta(const uint8_t *meta, size_t meta_len,
                                 int64_t *out_code, bool *out_has_status,
                                 int64_t *out_err);
int64_t angrpc_status_message_from_meta(const uint8_t *meta, size_t meta_len,
                                        uint8_t *out, size_t cap,
                                        size_t *out_len, bool *out_has);
int64_t angrpc_status_details_from_meta(const uint8_t *meta, size_t meta_len,
                                        uint8_t *out, size_t cap,
                                        size_t *out_len, bool *out_has);
int64_t angrpc_status_details_message_from_meta(const uint8_t *meta,
                                                size_t meta_len, uint8_t *out,
                                                size_t cap, size_t *out_len,
                                                bool *out_has);
int64_t angrpc_status_details_code_from_meta(const uint8_t *meta,
                                             size_t meta_len,
                                             int64_t *out_code,
                                             bool *out_has);

/*
 * Full sans-IO call handle (unary / client-stream / server-stream / bidi).
 *
 * role: 0 client, 1 server. rpc_type: 0 unary, 1 server-streaming,
 * 2 client-streaming, 3 bidi. Event types: 1 request_headers,
 * 2 response_headers, 3 message, 4 trailers, 5 status, 6 error.
 * States: 0 init, 1 req_headers, 2 req_closed, 3 resp_headers, 4 done,
 * 5 failed.
 *
 * Host drives clocks and transport: set a deadline in the host ns clock and
 * call angrpc_call_check_timeout(now); on expiry the call terminates with
 * DEADLINE_EXCEEDED and angrpc_call_take_rst() returns 1 once so the caller
 * sends RST_STREAM(CANCEL). angrpc_call_cancel() terminates with CANCELLED
 * and also requests RST_STREAM. angrpc_call_on_rst() feeds a received
 * HTTP/2 RST_STREAM code (CANCEL->CANCELLED, REFUSED_STREAM->UNAVAILABLE,
 * ENHANCE_YOUR_CALM->RESOURCE_EXHAUSTED, else UNAVAILABLE). Optional
 * "no error" RST codes after completion are ignored.
 *
 * angrpc_call_send_message() encodes one outbound message as a gRPC frame
 * (encoding 0 identity / 1 gzip / 2 deflate) and commits it. Buffer-too-small
 * and NULL/0 size queries never commit or mutate call state.
 * angrpc_call_on_data() accepts raw DATA bytes including compressed frames;
 * errors from framing/metadata follow the grpc_err_* positive codes.
 */
typedef int64_t angrpc_call;
angrpc_call angrpc_call_new(uint32_t role, uint32_t rpc_type);
void angrpc_call_free(angrpc_call h);
int64_t angrpc_call_reset(angrpc_call h);
int64_t angrpc_call_begin_request(angrpc_call h, const uint8_t *meta,
                                  size_t meta_len);
int64_t angrpc_call_on_headers(angrpc_call h, const uint8_t *meta,
                               size_t meta_len);
int64_t angrpc_call_on_trailers(angrpc_call h, const uint8_t *meta,
                                size_t meta_len);
int64_t angrpc_call_on_data(angrpc_call h, const uint8_t *data, size_t len,
                            bool end_stream);
int64_t angrpc_call_on_message(angrpc_call h, const uint8_t *msg, size_t len);
int64_t angrpc_call_on_end_stream(angrpc_call h);
int64_t angrpc_call_on_rst(angrpc_call h, uint64_t rst_code);
int64_t angrpc_call_request_close(angrpc_call h);
int64_t angrpc_call_set_limits(angrpc_call h, uint64_t max_frame,
                               uint64_t max_msg);
int64_t angrpc_call_set_deadline(angrpc_call h, uint64_t deadline_ns);
int64_t angrpc_call_set_timeout(angrpc_call h, uint64_t timeout_ns,
                                uint64_t now_ns);
int64_t angrpc_call_deadline_ns(angrpc_call h, uint64_t *out_deadline);
int64_t angrpc_call_check_timeout(angrpc_call h, uint64_t now_ns);
int64_t angrpc_call_cancel(angrpc_call h);
int64_t angrpc_call_take_rst(angrpc_call h);
int64_t angrpc_call_rst_needed(angrpc_call h);
int64_t angrpc_call_set_send_encoding(angrpc_call h, uint32_t encoding);
int64_t angrpc_call_get_send_encoding(angrpc_call h);
int64_t angrpc_call_send_message(angrpc_call h, const uint8_t *msg,
                                 size_t msg_len, uint32_t encoding,
                                 uint8_t *out, size_t cap, size_t *out_len,
                                 bool *out_compressed);
int64_t angrpc_call_state(angrpc_call h);
int64_t angrpc_call_failed(angrpc_call h);
int64_t angrpc_call_http_status(angrpc_call h);
int64_t angrpc_call_message_count(angrpc_call h);
int64_t angrpc_call_status_code(angrpc_call h);
int64_t angrpc_call_status_message(angrpc_call h, uint8_t *out, size_t cap,
                                   size_t *out_len, bool *out_has);
int64_t angrpc_call_status_details(angrpc_call h, uint8_t *out, size_t cap,
                                   size_t *out_len, bool *out_has);
int64_t angrpc_call_status_details_message(angrpc_call h, uint8_t *out,
                                           size_t cap, size_t *out_len,
                                           bool *out_has);
int64_t angrpc_call_status_details_code(angrpc_call h, int64_t *out_code,
                                        bool *out_has);
int64_t angrpc_call_trailers(angrpc_call h, uint8_t *out, size_t cap,
                             size_t *out_len);
int64_t angrpc_call_event_count(angrpc_call h);
int64_t angrpc_call_event_type(angrpc_call h, uint64_t idx);
int64_t angrpc_call_event_code(angrpc_call h, uint64_t idx);
int64_t angrpc_call_event_seq(angrpc_call h, uint64_t idx);
int64_t angrpc_call_event_compressed(angrpc_call h, uint64_t idx);
int64_t angrpc_call_event_data(angrpc_call h, uint64_t idx, uint8_t *out,
                               size_t cap, size_t *out_len);
int64_t angrpc_call_event_len(angrpc_call h, uint64_t idx);
int64_t angrpc_call_events_clear(angrpc_call h);

/*
 * Schema and message handles.
 *
 * angrpc_schema_load() loads a FileDescriptorSet (protoc --descriptor_set_out)
 * and returns 0 with a handle > 0, or ANGRPC_ERR_SCHEMA for malformed input.
 * Message handles preserve unknown fields on decode and re-encode them
 * verbatim; schema fields cover nested messages, groups, packed repeated,
 * maps (as repeated map-entry messages), oneofs (set clears siblings) and
 * proto2 required checks (angrpc_message_validate_required()).
 * angrpc_message_field_child() returns a BORROWED child handle valid until
 * the parent is modified or freed; do not free it. angrpc_message_set_msg()
 * and angrpc_message_add_msg() transfer ownership of a newly created child
 * to the parent on success.
 */
typedef int64_t angrpc_schema;
typedef int64_t angrpc_message;
int64_t angrpc_schema_load(const uint8_t *fds, size_t len,
                           angrpc_schema *out_schema);
void angrpc_schema_free(angrpc_schema s);
int64_t angrpc_schema_msg_count(angrpc_schema s, uint64_t *out_count);
int64_t angrpc_schema_find_msg(angrpc_schema s, const uint8_t *name,
                               size_t name_len, uint64_t *out_msg_id);
int64_t angrpc_schema_field_info(angrpc_schema s, uint64_t msg_id,
                                 uint32_t number, uint64_t *out_index,
                                 uint32_t *out_type, uint32_t *out_label,
                                 bool *out_packed, int64_t *out_msg_id,
                                 bool *out_in_oneof);
angrpc_message angrpc_message_new(angrpc_schema s, uint64_t msg_id);
void angrpc_message_free(angrpc_message h);
int64_t angrpc_message_clear(angrpc_message h);
int64_t angrpc_message_validate_required(angrpc_message h);
int64_t angrpc_message_decode(angrpc_message h, const uint8_t *data,
                              size_t len);
int64_t angrpc_message_encode(angrpc_message h, uint8_t *out, size_t cap,
                              size_t *out_len);
int64_t angrpc_message_set_u64(angrpc_message h, uint32_t field,
                               uint64_t value);
int64_t angrpc_message_set_i64(angrpc_message h, uint32_t field,
                               int64_t value);
int64_t angrpc_message_set_bool(angrpc_message h, uint32_t field, bool value);
int64_t angrpc_message_set_f64(angrpc_message h, uint32_t field, double value);
int64_t angrpc_message_set_f32(angrpc_message h, uint32_t field, float value);
int64_t angrpc_message_set_bytes(angrpc_message h, uint32_t field,
                                 const uint8_t *value, size_t value_len);
int64_t angrpc_message_set_string(angrpc_message h, uint32_t field,
                                  const uint8_t *value, size_t value_len);
int64_t angrpc_message_set_msg(angrpc_message h, uint32_t field,
                               angrpc_message child);
int64_t angrpc_message_add_u64(angrpc_message h, uint32_t field,
                               uint64_t value);
int64_t angrpc_message_add_i64(angrpc_message h, uint32_t field,
                               int64_t value);
int64_t angrpc_message_add_bool(angrpc_message h, uint32_t field, bool value);
int64_t angrpc_message_add_f64(angrpc_message h, uint32_t field, double value);
int64_t angrpc_message_add_f32(angrpc_message h, uint32_t field, float value);
int64_t angrpc_message_add_bytes(angrpc_message h, uint32_t field,
                                 const uint8_t *value, size_t value_len);
int64_t angrpc_message_add_string(angrpc_message h, uint32_t field,
                                  const uint8_t *value, size_t value_len);
int64_t angrpc_message_add_msg(angrpc_message h, uint32_t field,
                               angrpc_message child);
int64_t angrpc_message_field_count(angrpc_message h);
int64_t angrpc_message_field_info(angrpc_message h, uint64_t idx,
                                  uint32_t *out_number, uint32_t *out_wire,
                                  bool *out_unknown, uint32_t *out_type,
                                  bool *out_is_submsg);
int64_t angrpc_message_field_find(angrpc_message h, uint32_t number,
                                  uint64_t occurrence, int64_t *out_index);
int64_t angrpc_message_field_u64(angrpc_message h, uint64_t idx,
                                 uint64_t *out_value);
int64_t angrpc_message_field_i64(angrpc_message h, uint64_t idx,
                                 int64_t *out_value);
int64_t angrpc_message_field_f64(angrpc_message h, uint64_t idx,
                                 double *out_value);
int64_t angrpc_message_field_f32(angrpc_message h, uint64_t idx,
                                 float *out_value);
int64_t angrpc_message_field_bytes(angrpc_message h, uint64_t idx,
                                   uint8_t *out, size_t cap,
                                   size_t *out_len);
int64_t angrpc_message_field_string(angrpc_message h, uint64_t idx,
                                    uint8_t *out, size_t cap,
                                    size_t *out_len);
angrpc_message angrpc_message_field_child(angrpc_message h, uint64_t idx);

#ifdef __cplusplus
}
#endif

#endif /* ANGRPC_H */
