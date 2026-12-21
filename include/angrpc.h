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
    ANGRPC_ERR_UTF8 = -8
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

#ifdef __cplusplus
}
#endif

#endif /* ANGRPC_H */
