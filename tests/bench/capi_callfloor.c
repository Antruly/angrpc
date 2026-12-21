/* Empty exported functions with the same argument shapes as the angrpc C ABI
 * calls used by the sum/varint lanes. Built as a separate shared library so a
 * caller pays the same cross-library call boundary with zero validation or
 * copy work; used only to measure the call-boundary floor in bench_capi. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int64_t floor_field_put_int32(uint8_t *out, size_t cap, uint32_t field,
                              int32_t value, size_t *out_len) {
    (void)out; (void)cap; (void)field; (void)value; (void)out_len;
    return 0;
}

int64_t floor_frame_encode(const uint8_t *msg, size_t msg_len, size_t max_msg,
                           uint8_t *out, size_t cap, size_t *out_len) {
    (void)msg; (void)msg_len; (void)max_msg; (void)out; (void)cap; (void)out_len;
    return 0;
}

int64_t floor_parse_unary_body(const uint8_t *body, size_t len, size_t max_msg,
                               uint8_t *out, size_t cap, size_t *out_len,
                               int64_t *fail_status) {
    (void)body; (void)len; (void)max_msg; (void)out; (void)cap; (void)out_len;
    (void)fail_status;
    return 0;
}

int64_t floor_field_get_int32(const uint8_t *data, size_t len, uint32_t field,
                              int32_t *out_value, bool *out_found) {
    (void)data; (void)len; (void)field; (void)out_value; (void)out_found;
    return 0;
}

int64_t floor_varint_put(uint64_t value, uint8_t *out, size_t cap,
                         size_t *out_len) {
    (void)value; (void)out; (void)cap; (void)out_len;
    return 0;
}

int64_t floor_varint_get(const uint8_t *data, size_t len, uint64_t *out_value,
                         uint64_t *out_consumed) {
    (void)data; (void)len; (void)out_value; (void)out_consumed;
    return 0;
}
