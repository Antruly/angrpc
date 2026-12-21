/* C11 microbenchmark for the angrpc C ABI.
 *
 * Compares caller-buffer C ABI calls against a minimal self-contained C
 * reference with the same wire contract (libuvcpp grpc_* helper style).
 * This is a local microbenchmark, not an HttpArena or HTTP/2 result.
 */
#define _POSIX_C_SOURCE 200809L
#include "angrpc.h"

/* Empty cross-library call-boundary floor (libbench_callfloor.so). */
int64_t floor_field_put_int32(uint8_t *out, size_t cap, uint32_t field,
                              int32_t value, size_t *out_len);
int64_t floor_frame_encode(const uint8_t *msg, size_t msg_len, size_t max_msg,
                           uint8_t *out, size_t cap, size_t *out_len);
int64_t floor_parse_unary_body(const uint8_t *body, size_t len, size_t max_msg,
                               uint8_t *out, size_t cap, size_t *out_len,
                               int64_t *fail_status);
int64_t floor_field_get_int32(const uint8_t *data, size_t len, uint32_t field,
                              int32_t *out_value, bool *out_found);
int64_t floor_varint_put(uint64_t value, uint8_t *out, size_t cap,
                         size_t *out_len);
int64_t floor_varint_get(const uint8_t *data, size_t len, uint64_t *out_value,
                         uint64_t *out_consumed);

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static volatile uint64_t sink;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void report(const char *name, uint64_t iters, uint64_t ns) {
    printf("entry %s iters %llu ns %llu\n", name,
           (unsigned long long)iters, (unsigned long long)ns);
}

/* Minimal C reference helpers (same wire contract as libuvcpp helpers). */
static size_t ref_varint_put(uint8_t *out, uint64_t value) {
    size_t n = 0;
    do {
        uint8_t b = (uint8_t)(value & 0x7Fu);
        value >>= 7;
        if (value != 0) b |= 0x80u;
        out[n++] = b;
    } while (value != 0);
    return n;
}

static size_t ref_field_put_int32(uint8_t *out, uint32_t field, int32_t value) {
    size_t n = ref_varint_put(out, (uint64_t)field << 3);
    n += ref_varint_put(out + n, (uint64_t)(int64_t)value);
    return n;
}

static size_t ref_frame_encode(const uint8_t *msg, size_t len, uint8_t *out) {
    uint32_t n = (uint32_t)len;
    out[0] = 0;
    out[1] = (uint8_t)(n >> 24);
    out[2] = (uint8_t)(n >> 16);
    out[3] = (uint8_t)(n >> 8);
    out[4] = (uint8_t)n;
    if (len != 0) memcpy(out + 5, msg, len);
    return 5 + len;
}

static int ref_varint_get(const uint8_t *p, size_t len, uint64_t *v,
                          size_t *used) {
    uint64_t val = 0;
    for (size_t i = 0; i < len && i < 10; i++) {
        uint8_t b = p[i];
        if (i == 9 && (b & 0x80u || b > 1u)) return -1;
        val |= (uint64_t)(b & 0x7Fu) << (7 * i);
        if (!(b & 0x80u)) {
            *v = val;
            *used = i + 1;
            return 0;
        }
    }
    return -2;
}

static int ref_field_get_int32(const uint8_t *data, size_t len, uint32_t field,
                               int32_t *value, int *found) {
    size_t pos = 0;
    *found = 0;
    while (pos < len) {
        uint64_t tag = 0;
        size_t used = 0;
        if (ref_varint_get(data + pos, len - pos, &tag, &used) != 0) return -1;
        pos += used;
        uint32_t num = (uint32_t)(tag >> 3);
        uint32_t wire = (uint32_t)(tag & 7u);
        if (num == 0) return -1;
        if (wire == 0) {
            uint64_t v = 0;
            if (ref_varint_get(data + pos, len - pos, &v, &used) != 0) return -1;
            pos += used;
            if (num == field) {
                *value = (int32_t)v;
                *found = 1;
            }
        } else if (wire == 2) {
            uint64_t l = 0;
            if (ref_varint_get(data + pos, len - pos, &l, &used) != 0) return -1;
            pos += used;
            if (l > len - pos) return -1;
            pos += (size_t)l;
        } else if (wire == 1) {
            if (len - pos < 8) return -1;
            pos += 8;
        } else if (wire == 5) {
            if (len - pos < 4) return -1;
            pos += 4;
        } else {
            return -1;
        }
    }
    return 0;
}

static int ref_frame_decode_exact(const uint8_t *data, size_t len,
                                  uint8_t *out, size_t *out_len) {
    if (len < 5 || data[0] != 0) return -1;
    uint32_t n = ((uint32_t)data[1] << 24) | ((uint32_t)data[2] << 16) |
                 ((uint32_t)data[3] << 8) | data[4];
    if ((size_t)n + 5 != len) return -1;
    if (n != 0) memcpy(out, data + 5, n);
    *out_len = n;
    return 0;
}

int main(void) {
    static uint8_t msg[48], frame[64];
    static uint8_t big_in[1024 * 1024], big_out[1024 * 1024 + 16];
    static uint8_t req_msg[4] = {0x08, 0x03, 0x10, 0x04};
    static uint8_t req_frame[9] = {0x00, 0x00, 0x00, 0x00, 0x04, 0x08, 0x03,
                                   0x10, 0x04};

    /* sum_encode: field_put_int32 x2 + frame_encode. */
    const uint64_t iters_small = 1000000;
    {
        uint64_t t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            size_t n = 0, n2 = 0, flen = 0;
            angrpc_field_put_int32(msg, sizeof(msg), 1, 3, &n);
            angrpc_field_put_int32(msg + n, sizeof(msg) - n, 2, 4, &n2);
            angrpc_frame_encode(msg, n + n2, ANGRPC_DEFAULT_MAX_MESSAGE, frame,
                                sizeof(frame), &flen);
            sink += flen;
        }
        report("capi_sum_encode", iters_small, now_ns() - t0);
        t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            size_t n = ref_field_put_int32(msg, 1, 3);
            n += ref_field_put_int32(msg + n, 2, 4);
            size_t flen = ref_frame_encode(msg, n, frame);
            sink += flen;
        }
        report("ref_sum_encode", iters_small, now_ns() - t0);
    }

    /* sum_decode: parse_unary_body + field_get_int32 x2. */
    {
        uint64_t t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            size_t blen = 0, flen = 0, used = 0;
            int64_t fail = -1;
            angrpc_parse_unary_body(req_frame, sizeof(req_frame),
                                    ANGRPC_DEFAULT_MAX_MESSAGE, msg, sizeof(msg),
                                    &blen, &fail);
            int32_t a = 0, b = 0;
            bool fa = false, fb = false;
            angrpc_field_get_int32(msg, blen, 1, &a, &fa);
            angrpc_field_get_int32(msg, blen, 2, &b, &fb);
            angrpc_field_put_int32(msg, sizeof(msg), 1, a + b, &flen);
            angrpc_frame_encode(msg, flen, ANGRPC_DEFAULT_MAX_MESSAGE, frame,
                                sizeof(frame), &used);
            sink += (uint64_t)(uint32_t)(a + b) + used;
        }
        report("capi_sum_roundtrip", iters_small, now_ns() - t0);
        t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            size_t blen = 0;
            int32_t a = 0, b = 0;
            int fa = 0, fb = 0;
            ref_frame_decode_exact(req_frame, sizeof(req_frame), msg, &blen);
            ref_field_get_int32(msg, blen, 1, &a, &fa);
            ref_field_get_int32(msg, blen, 2, &b, &fb);
            size_t flen = ref_field_put_int32(frame + 5, 1, a + b);
            size_t used = ref_frame_encode(frame + 5, flen, frame);
            sink += (uint64_t)(uint32_t)(a + b) + used;
        }
        report("ref_sum_roundtrip", iters_small, now_ns() - t0);
    }

    /* 64 KiB and 1 MiB frame encode/decode (caller-buffer copies). */
    {
        static const size_t sizes[] = {64u * 1024u, 1024u * 1024u};
        static const char *names[] = {"64k", "1m"};
        static const uint64_t iters64[] = {5000, 300};
        memset(big_in, 0x5A, sizeof(big_in));
        for (size_t k = 0; k < 2; k++) {
            size_t payload = sizes[k];
            uint64_t iters = iters64[k];
            char name[80];
            snprintf(name, sizeof(name), "capi_frame_encode_large_%s", names[k]);
            uint64_t t0 = now_ns();
            for (uint64_t i = 0; i < iters; i++) {
                size_t flen = 0;
                angrpc_frame_encode(big_in, payload, ANGRPC_DEFAULT_MAX_MESSAGE,
                                    big_out, payload + 16, &flen);
                sink += flen + big_out[payload + 4];
            }
            report(name, iters, now_ns() - t0);
            snprintf(name, sizeof(name), "ref_frame_encode_large_%s", names[k]);
            t0 = now_ns();
            for (uint64_t i = 0; i < iters; i++) {
                size_t flen = ref_frame_encode(big_in, payload, big_out);
                sink += flen + big_out[payload + 4];
            }
            report(name, iters, now_ns() - t0);
            snprintf(name, sizeof(name), "capi_frame_decode_large_%s", names[k]);
            size_t pre_len = 0;
            angrpc_frame_encode(big_in, payload, ANGRPC_DEFAULT_MAX_MESSAGE,
                                big_out, payload + 16, &pre_len);
            t0 = now_ns();
            for (uint64_t i = 0; i < iters; i++) {
                size_t n = 0;
                int64_t rc = angrpc_frame_decode_exact(
                    big_out, pre_len, ANGRPC_DEFAULT_MAX_MESSAGE, big_in,
                    payload + 16, &n);
                sink += (uint64_t)(rc + 1) + n + big_in[payload - 1];
            }
            report(name, iters, now_ns() - t0);
            snprintf(name, sizeof(name), "ref_frame_decode_large_%s", names[k]);
            t0 = now_ns();
            for (uint64_t i = 0; i < iters; i++) {
                size_t n = 0;
                int rc = ref_frame_decode_exact(big_out, pre_len, big_in, &n);
                sink += (uint64_t)(rc + 1) + n + big_in[payload - 1];
            }
            report(name, iters, now_ns() - t0);
        }
    }

    /* Call-boundary floor: the same exported call sequence with empty bodies. */
    {
        uint64_t t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            size_t n = 0, n2 = 0, flen = 0;
            sink += (uint64_t)floor_field_put_int32(msg, sizeof(msg), 1, 3, &n);
            sink += (uint64_t)floor_field_put_int32(msg + n, sizeof(msg) - n, 2, 4, &n2);
            sink += (uint64_t)floor_frame_encode(msg, n + n2, ANGRPC_DEFAULT_MAX_MESSAGE,
                                                 frame, sizeof(frame), &flen);
        }
        report("floor_sum_encode", iters_small, now_ns() - t0);
        t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            size_t blen = 0, flen = 0, used = 0;
            int64_t fail = -1;
            int32_t a = 0, b = 0;
            bool fa = false, fb = false;
            sink += (uint64_t)floor_parse_unary_body(req_frame, sizeof(req_frame),
                                                     ANGRPC_DEFAULT_MAX_MESSAGE,
                                                     msg, sizeof(msg), &blen, &fail);
            sink += (uint64_t)floor_field_get_int32(msg, blen, 1, &a, &fa);
            sink += (uint64_t)floor_field_get_int32(msg, blen, 2, &b, &fb);
            sink += (uint64_t)floor_field_put_int32(msg, sizeof(msg), 1, a + b, &flen);
            sink += (uint64_t)floor_frame_encode(msg, flen, ANGRPC_DEFAULT_MAX_MESSAGE,
                                                 frame, sizeof(frame), &used);
        }
        report("floor_sum_roundtrip", iters_small, now_ns() - t0);
    }

    /* Raw same-size memcpy floor for the large frame lanes. */
    {
        memset(big_in, 0x5A, sizeof(big_in));
        static const size_t sizes[] = {64u * 1024u, 1024u * 1024u};
        static const char *names[] = {"64k", "1m"};
        static const uint64_t iters64[] = {5000, 300};
        for (size_t k = 0; k < 2; k++) {
            size_t payload = sizes[k];
            uint64_t iters = iters64[k];
            char name[80];
            snprintf(name, sizeof(name), "raw_memcpy_large_%s", names[k]);
            uint64_t t0 = now_ns();
            for (uint64_t i = 0; i < iters; i++) {
                memcpy(big_out, big_in, payload);
                sink += big_out[payload - 1];
            }
            report(name, iters, now_ns() - t0);
        }
    }

    /* Varint loop. */
    {
        uint64_t t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            uint8_t v[10];
            size_t n = 0;
            angrpc_varint_put((uint64_t)i * 2654435761ull, v, sizeof(v), &n);
            uint64_t outv = 0, used = 0;
            angrpc_varint_get(v, n, &outv, &used);
            sink += outv;
        }
        report("capi_varint_roundtrip", iters_small, now_ns() - t0);
        t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            uint8_t v[10];
            size_t n = 0;
            sink += (uint64_t)floor_varint_put((uint64_t)i * 2654435761ull,
                                               v, sizeof(v), &n);
            uint64_t outv = 0, used = 0;
            sink += (uint64_t)floor_varint_get(v, n, &outv, &used);
        }
        report("floor_varint_roundtrip", iters_small, now_ns() - t0);
        t0 = now_ns();
        for (uint64_t i = 0; i < iters_small; i++) {
            uint8_t v[10];
            size_t n = ref_varint_put(v, (uint64_t)i * 2654435761ull);
            uint64_t outv = 0, used = 0;
            ref_varint_get(v, n, &outv, &used);
            sink += outv;
        }
        report("ref_varint_roundtrip", iters_small, now_ns() - t0);
    }

    printf("sink %llu\n", (unsigned long long)sink);
    return 0;
}
