/* C11 smoke test for the angrpc C ABI shared library. */
#include "angrpc.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int checks = 0;

#define CHECK(cond, what)                                                    \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            fprintf(stderr, "capi_c_smoke FAIL: %s (line %d)\n", (what),     \
                    __LINE__);                                               \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static int all_eq(const uint8_t *p, size_t n, uint8_t v) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != v) return 0;
    }
    return 1;
}

int main(void) {
    CHECK(ANGRPC_OK == 0 && ANGRPC_ERR_INVALID_ARGUMENT == -1, "enum values");
    CHECK(ANGRPC_ERR_BUFFER_TOO_SMALL == -3 && ANGRPC_ERR_INVALID == -5,
          "enum values 2");
    CHECK(ANGRPC_FRAME_HEADER_SIZE == 5 && ANGRPC_DEFAULT_MAX_MESSAGE == 4194304,
          "constants");

    /* Varint boundaries and malformed inputs. */
    {
        static const struct {
            uint64_t value;
            size_t len;
            uint8_t first;
        } cases[] = {
            {0, 1, 0x00}, {1, 1, 0x01}, {127, 1, 0x7F}, {128, 2, 0x80},
            {300, 2, 0xAC}, {0xFFFFFFFFFFFFFFFFull, 10, 0xFF},
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            uint8_t out[16];
            memset(out, 0xAA, sizeof(out));
            size_t n = 0xDEAD;
            int64_t rc = angrpc_varint_put(cases[i].value, out, sizeof(out), &n);
            CHECK(rc == ANGRPC_OK && n == cases[i].len && out[0] == cases[i].first,
                  "varint_put vector");
            CHECK(out[n] == 0, "varint_put trailing NUL");
            uint64_t v = 0xDEAD, used = 0xDEAD;
            rc = angrpc_varint_get(out, n, &v, &used);
            CHECK(rc == ANGRPC_OK && v == cases[i].value && used == n,
                  "varint_get roundtrip");
            size_t need = 0xDEAD;
            rc = angrpc_varint_put(cases[i].value, NULL, 0, &need);
            CHECK(rc == ANGRPC_ERR_BUFFER_TOO_SMALL && need == cases[i].len,
                  "varint_put size query");
        }
        uint8_t small[1];
        memset(small, 0xAA, sizeof(small));
        size_t n = 0xDEAD;
        int64_t rc = angrpc_varint_put(300, small, sizeof(small), &n);
        CHECK(rc == ANGRPC_ERR_BUFFER_TOO_SMALL && n == 2 && small[0] == 0xAA,
              "varint_put too small untouched");
        uint64_t v = 0xDEAD, used = 0xDEAD;
        const uint8_t trunc[] = {0x80};
        rc = angrpc_varint_get(trunc, sizeof(trunc), &v, &used);
        CHECK(rc == ANGRPC_ERR_TRUNCATED && v == 0 && used == 0,
              "varint_get truncated");
        const uint8_t overflow[] = {0x80, 0x80, 0x80, 0x80, 0x80,
                                    0x80, 0x80, 0x80, 0x80, 0x02};
        rc = angrpc_varint_get(overflow, sizeof(overflow), &v, &used);
        CHECK(rc == ANGRPC_ERR_INVALID, "varint_get 10th byte overflow");
    }

    /* Sum request/response: field1=3, field2=4 -> reply field1=7. */
    {
        uint8_t msg[16];
        size_t n = 0, n2 = 0;
        int64_t rc = angrpc_field_put_int32(msg, sizeof(msg), 1, 3, &n);
        CHECK(rc == ANGRPC_OK && n == 2 && msg[0] == 0x08 && msg[1] == 0x03,
              "put field1=3");
        rc = angrpc_field_put_int32(msg + n, sizeof(msg) - n, 2, 4, &n2);
        CHECK(rc == ANGRPC_OK && n2 == 2 &&
                  msg[n] == 0x10 && msg[n + 1] == 0x04,
              "put field2=4");
        uint8_t req_msg[4];
        memcpy(req_msg, msg, 4);
        CHECK(memcmp(req_msg, "\x08\x03\x10\x04", 4) == 0, "sum request bytes");

        uint8_t frame[32];
        size_t flen = 0;
        rc = angrpc_frame_encode(req_msg, sizeof(req_msg),
                                 ANGRPC_DEFAULT_MAX_MESSAGE, frame,
                                 sizeof(frame), &flen);
        CHECK(rc == ANGRPC_OK && flen == 9, "sum request frame len");
        const uint8_t want_req_frame[] = {0x00, 0x00, 0x00, 0x00, 0x04,
                                          0x08, 0x03, 0x10, 0x04};
        CHECK(memcmp(frame, want_req_frame, sizeof(want_req_frame)) == 0,
              "sum request frame bytes");

        /* Size query and truncated buffer. */
        size_t need = 0;
        rc = angrpc_frame_encode(req_msg, sizeof(req_msg),
                                 ANGRPC_DEFAULT_MAX_MESSAGE, NULL, 0, &need);
        CHECK(rc == ANGRPC_ERR_BUFFER_TOO_SMALL && need == 9,
              "frame_encode size query");
        uint8_t tiny[8];
        memset(tiny, 0xAA, sizeof(tiny));
        rc = angrpc_frame_encode(req_msg, sizeof(req_msg),
                                 ANGRPC_DEFAULT_MAX_MESSAGE, tiny, sizeof(tiny),
                                 &need);
        CHECK(rc == ANGRPC_ERR_BUFFER_TOO_SMALL && need == 9 &&
                  all_eq(tiny, sizeof(tiny), 0xAA),
              "frame_encode too small untouched");

        /* Unary parse and field extraction. */
        uint8_t body[16];
        size_t blen = 0;
        int64_t fail_status = 0xDEAD;
        rc = angrpc_parse_unary_body(frame, flen, ANGRPC_DEFAULT_MAX_MESSAGE,
                                     body, sizeof(body), &blen, &fail_status);
        CHECK(rc == ANGRPC_OK && blen == 4 && fail_status == -1 &&
                  memcmp(body, req_msg, 4) == 0,
              "parse_unary_body sum request");
        int32_t a = 0, b = 0;
        bool found_a = true, found_b = true;
        rc = angrpc_field_get_int32(body, blen, 1, &a, &found_a);
        int64_t rc2 = angrpc_field_get_int32(body, blen, 2, &b, &found_b);
        CHECK(rc == ANGRPC_OK && rc2 == ANGRPC_OK && found_a && found_b &&
                  a == 3 && b == 4,
              "read sum fields");
        uint8_t reply_msg[8];
        size_t rlen = 0;
        rc = angrpc_field_put_int32(reply_msg, sizeof(reply_msg), 1, a + b,
                                    &rlen);
        CHECK(rc == ANGRPC_OK && rlen == 2 &&
                  memcmp(reply_msg, "\x08\x07", 2) == 0,
              "sum reply bytes");
        uint8_t reply_frame[16];
        size_t reply_flen = 0;
        rc = angrpc_frame_encode(reply_msg, rlen, ANGRPC_DEFAULT_MAX_MESSAGE,
                                 reply_frame, sizeof(reply_frame),
                                 &reply_flen);
        const uint8_t want_rep_frame[] = {0x00, 0x00, 0x00, 0x00, 0x02,
                                          0x08, 0x07};
        CHECK(rc == ANGRPC_OK && reply_flen == sizeof(want_rep_frame) &&
                  memcmp(reply_frame, want_rep_frame, sizeof(want_rep_frame)) ==
                      0,
              "sum reply frame bytes");

        /* Existing SumReq(a=150, b=1) -> SumReply(151) vector. */
        uint8_t m150[8];
        size_t l150 = 0, l1 = 0;
        rc = angrpc_field_put_int32(m150, sizeof(m150), 1, 150, &l150);
        rc2 = angrpc_field_put_int32(m150 + l150, sizeof(m150) - l150, 2, 1,
                                     &l1);
        CHECK(rc == ANGRPC_OK && rc2 == ANGRPC_OK && l150 + l1 == 5 &&
                  memcmp(m150, "\x08\x96\x01\x10\x01", 5) == 0,
              "sumreq 150+1 bytes");
        rc = angrpc_field_get_int32(m150, l150 + l1, 1, &a, &found_a);
        rc2 = angrpc_field_get_int32(m150, l150 + l1, 2, &b, &found_b);
        uint8_t r151[8];
        size_t r151n = 0;
        int64_t rc3 = angrpc_field_put_int32(r151, sizeof(r151), 1, a + b,
                                             &r151n);
        CHECK(rc == ANGRPC_OK && rc2 == ANGRPC_OK && rc3 == ANGRPC_OK &&
                  a == 150 && b == 1 && r151n == 3 &&
                  memcmp(r151, "\x08\x97\x01", 3) == 0,
              "sumreply 151 bytes");
    }

    /* Field edge cases: negative int32, duplicates, missing, string, bytes. */
    {
        uint8_t buf[32];
        size_t n = 0;
        int64_t rc = angrpc_field_put_int32(buf, sizeof(buf), 2, -1, &n);
        CHECK(rc == ANGRPC_OK && n == 11 && buf[0] == 0x10 && buf[1] == 0xFF &&
                  buf[10] == 0x01,
              "negative int32 is 10-byte sign-extended varint");
        int32_t v = 123;
        bool found = true;
        rc = angrpc_field_get_int32(buf, n, 2, &v, &found);
        CHECK(rc == ANGRPC_OK && found && v == -1, "negative int32 roundtrip");
        v = 123;
        found = true;
        rc = angrpc_field_get_int32(buf, n, 1, &v, &found);
        CHECK(rc == ANGRPC_OK && !found && v == 0, "missing field default 0");
        const uint8_t dup[] = {0x08, 0x01, 0x08, 0x02};
        rc = angrpc_field_get_int32(dup, sizeof(dup), 1, &v, &found);
        CHECK(rc == ANGRPC_OK && found && v == 2, "duplicate field last wins");
        const uint8_t badwire[] = {0x0B, 0x00};
        rc = angrpc_field_get_int32(badwire, sizeof(badwire), 1, &v, &found);
        CHECK(rc == ANGRPC_ERR_INVALID, "wire type 3 rejected");
        const uint8_t truncv[] = {0x08, 0x80};
        rc = angrpc_field_get_int32(truncv, sizeof(truncv), 1, &v, &found);
        CHECK(rc == ANGRPC_ERR_TRUNCATED, "truncated varint field");
        rc = angrpc_field_put_int32(buf, sizeof(buf), 0, 1, &n);
        CHECK(rc == ANGRPC_ERR_INVALID_ARGUMENT, "field 0 rejected");

        const char *hello = "hello";
        rc = angrpc_field_put_string(buf, sizeof(buf), 2, (const uint8_t *)hello,
                                     5, &n);
        CHECK(rc == ANGRPC_OK && n == 7 && memcmp(buf, "\x12\x05hello", 7) == 0,
              "put string");
        uint8_t sout[16];
        size_t slen = 0xDEAD;
        found = false;
        rc = angrpc_field_get_string(buf, n, 2, sout, sizeof(sout), &slen,
                                     &found);
        CHECK(rc == ANGRPC_OK && found && slen == 5 &&
                  memcmp(sout, "hello", 5) == 0 && sout[5] == 0,
              "get string");
        const uint8_t badutf8[] = {0x12, 0x01, 0xFF};
        rc = angrpc_field_get_string(badutf8, sizeof(badutf8), 2, sout,
                                     sizeof(sout), &slen, &found);
        CHECK(rc == ANGRPC_ERR_UTF8 && found, "get string invalid utf8");
        rc = angrpc_field_put_string(buf, sizeof(buf), 2,
                                     (const uint8_t *)"\xFF", 1, &n);
        CHECK(rc == ANGRPC_ERR_UTF8, "put string invalid utf8");
        uint8_t raw[4] = {0xFF, 0x00, 0xFE, 0x01};
        rc = angrpc_field_put_bytes(buf, sizeof(buf), 3, raw, sizeof(raw), &n);
        CHECK(rc == ANGRPC_OK && n == 6 && buf[0] == 0x1A && buf[1] == 4,
              "put bytes raw");
        rc = angrpc_field_get_bytes(buf, n, 3, sout, 2, &slen, &found);
        CHECK(rc == ANGRPC_ERR_BUFFER_TOO_SMALL && slen == 4 && found,
              "get bytes too small required len");
    }

    /* Frame errors, peek, stream decode, exact and unary failures. */
    {
        const uint8_t two_frames[] = {0x00, 0x00, 0x00, 0x00, 0x03, 'o', 'n', 'e',
                                      0x00, 0x00, 0x00, 0x00, 0x03, 't', 'w', 'o'};
        uint32_t flag = 9;
        uint64_t declared = 9, consumed = 9;
        int64_t rc = angrpc_frame_peek(two_frames, sizeof(two_frames), 100,
                                       &flag, &declared, &consumed);
        CHECK(rc == ANGRPC_OK && flag == 0 && declared == 3 && consumed == 8,
              "frame_peek");
        uint8_t out[16];
        size_t n = 0xDEAD;
        uint64_t used = 0xDEAD;
        rc = angrpc_frame_decode(two_frames, sizeof(two_frames), 100, out,
                                 sizeof(out), &n, &used);
        CHECK(rc == ANGRPC_OK && n == 3 && used == 8 &&
                  memcmp(out, "one", 3) == 0 && out[3] == 0,
              "frame_decode stream first");
        rc = angrpc_frame_decode(two_frames + used,
                                 sizeof(two_frames) - used, 100, out,
                                 sizeof(out), &n, &used);
        CHECK(rc == ANGRPC_OK && n == 3 && used == 8 &&
                  memcmp(out, "two", 3) == 0,
              "frame_decode stream second");
        rc = angrpc_frame_decode_exact(two_frames, sizeof(two_frames), 100, out,
                                       sizeof(out), &n);
        CHECK(rc == ANGRPC_ERR_INVALID, "frame_decode_exact rejects trailing");
        const uint8_t comp[] = {0x01, 0x00, 0x00, 0x00, 0x01, 'x'};
        rc = angrpc_frame_decode(comp, sizeof(comp), 100, out, sizeof(out), &n,
                                 &used);
        CHECK(rc == ANGRPC_ERR_FLAG && used == 0, "compressed flag rejected");
        rc = angrpc_frame_peek(comp, sizeof(comp), 100, &flag, &declared,
                               &consumed);
        CHECK(rc == ANGRPC_OK && flag == 1 && declared == 1 && consumed == 6,
              "frame_peek observes compressed flag");
        const uint8_t badflag[] = {0x02, 0x00, 0x00, 0x00, 0x01, 'x'};
        rc = angrpc_frame_peek(badflag, sizeof(badflag), 100, &flag, &declared,
                               &consumed);
        CHECK(rc == ANGRPC_ERR_FLAG && flag == 0 && declared == 0 &&
                  consumed == 0,
              "frame_peek flag > 1");
        rc = angrpc_frame_decode(two_frames, sizeof(two_frames), 2, out,
                                 sizeof(out), &n, &used);
        CHECK(rc == ANGRPC_ERR_TOO_LARGE, "frame too large");
        rc = angrpc_frame_decode(two_frames, 4, 100, out, sizeof(out), &n,
                                 &used);
        CHECK(rc == ANGRPC_ERR_TRUNCATED, "frame header truncated");
        const uint8_t short_payload[] = {0x00, 0x00, 0x00, 0x00, 0x05, 'a', 'b'};
        rc = angrpc_frame_decode(short_payload, sizeof(short_payload), 100, out,
                                 sizeof(out), &n, &used);
        CHECK(rc == ANGRPC_ERR_TRUNCATED, "frame payload truncated");

        int64_t fs = 0;
        rc = angrpc_parse_unary_body(two_frames, sizeof(two_frames), 100, out,
                                     sizeof(out), &n, &fs);
        CHECK(rc == ANGRPC_ERR_INVALID && fs == 3, "unary trailing bytes status");
        const uint8_t too_big[] = {0x00, 0x00, 0x00, 0x00, 0x05, 'a', 'b', 'c',
                                   'd', 'e'};
        rc = angrpc_parse_unary_body(too_big, sizeof(too_big), 4, out,
                                     sizeof(out), &n, &fs);
        CHECK(rc == ANGRPC_ERR_TOO_LARGE && fs == 8,
              "unary too large -> RESOURCE_EXHAUSTED");
        rc = angrpc_parse_unary_body(NULL, 0, 100, out, sizeof(out), &n, &fs);
        CHECK(rc == ANGRPC_ERR_INVALID && fs == 3, "unary empty body");
        rc = angrpc_parse_unary_body(too_big, sizeof(too_big), 100, out, 4, &n,
                                     &fs);
        CHECK(rc == ANGRPC_ERR_BUFFER_TOO_SMALL && n == 5 && fs == -1,
              "unary buffer too small");
    }

    /* Status, escape, timeout, headers, metadata builder. */
    {
        uint8_t out[256];
        size_t n = 0;
        int64_t rc = angrpc_status_name(3, out, sizeof(out), &n);
        CHECK(rc == ANGRPC_OK && n == 16 &&
                  memcmp(out, "INVALID_ARGUMENT", 16) == 0 && out[16] == 0,
              "status_name");
        rc = angrpc_status_name(99, out, sizeof(out), &n);
        CHECK(rc == ANGRPC_OK && n == 7 && memcmp(out, "UNKNOWN", 7) == 0,
              "status_name unknown");

        const char *msg = "a b%c";
        rc = angrpc_message_escape((const uint8_t *)msg, 5, out, sizeof(out),
                                   &n);
        CHECK(rc == ANGRPC_OK && n == 7 && memcmp(out, "a b%25c", 7) == 0,
              "message_escape");
        rc = angrpc_message_unescape((const uint8_t *)"a%20b%zz", 9, out,
                                     sizeof(out), &n);
        CHECK(rc == ANGRPC_OK && n == 7 && memcmp(out, "a b%zz", 7) == 0,
              "message_unescape permissive");

        uint64_t ns = 0xDEAD;
        rc = angrpc_timeout_parse((const uint8_t *)"1500m", 5, &ns);
        CHECK(rc == ANGRPC_OK && ns == 1500000000ull, "timeout_parse");
        ns = 0xDEAD;
        rc = angrpc_timeout_parse((const uint8_t *)"1X", 2, &ns);
        CHECK(rc == ANGRPC_ERR_INVALID && ns == 0, "timeout_parse invalid");
        rc = angrpc_timeout_format(1500, out, sizeof(out), &n);
        CHECK(rc == ANGRPC_OK && n == 2 && memcmp(out, "1u", 2) == 0 &&
                  out[2] == 0,
              "timeout_format");
        rc = angrpc_http_status_to_code(503);
        CHECK(rc == ANGRPC_STATUS_UNAVAILABLE, "http 503 mapping");
        if (rc != ANGRPC_STATUS_UNAVAILABLE) return 1;

        angrpc_meta h = angrpc_meta_new();
        CHECK(h > 0, "meta_new");
        const char *k1 = "grpc-status", *v1 = "5";
        const char *k2 = "grpc-message", *v2 = "not%20found";
        rc = angrpc_meta_add(h, (const uint8_t *)k1, strlen(k1),
                             (const uint8_t *)v1, strlen(v1));
        CHECK(rc == ANGRPC_OK, "meta_add status");
        rc = angrpc_meta_add(h, (const uint8_t *)k2, strlen(k2),
                             (const uint8_t *)v2, strlen(v2));
        CHECK(rc == ANGRPC_OK, "meta_add message");
        rc = angrpc_meta_serialize(h, out, sizeof(out), &n);
        const uint8_t want_meta[] = {
            0x0B, 0x00, 0x00, 0x00, 'g', 'r', 'p', 'c', '-', 's', 't', 'a',
            't', 'u', 's', 0x01, 0x00, 0x00, 0x00, '5',
            0x0C, 0x00, 0x00, 0x00, 'g', 'r', 'p', 'c', '-', 'm', 'e', 's',
            's', 'a', 'g', 'e', 0x0B, 0x00, 0x00, 0x00, 'n', 'o', 't', '%',
            '2', '0', 'f', 'o', 'u', 'n', 'd'};
        CHECK(rc == ANGRPC_OK && n == sizeof(want_meta) &&
                  memcmp(out, want_meta, sizeof(want_meta)) == 0,
              "meta_serialize records");
        CHECK(angrpc_meta_validate(h) == 0, "meta_validate");
        rc = angrpc_status_resolve(200, true, out, n);
        CHECK(rc == 5, "status_resolve status 5");
        rc = angrpc_meta_serialize(h, NULL, 0, &n);
        CHECK(rc == ANGRPC_ERR_BUFFER_TOO_SMALL && n == sizeof(want_meta),
              "meta_serialize size query");
        angrpc_meta_free(h);
        angrpc_meta_free(0);
        angrpc_meta_free(-5);
        CHECK(angrpc_meta_add(0, NULL, 0, NULL, 0) == ANGRPC_ERR_INVALID_ARGUMENT,
              "meta_add invalid handle");
        CHECK(angrpc_meta_validate(0) == ANGRPC_ERR_INVALID_ARGUMENT,
              "meta_validate invalid handle");

        /* Request header validation through the builder. */
        angrpc_meta req = angrpc_meta_new();
        const char *pairs[][2] = {
            {":method", "POST"}, {":scheme", "http"},
            {":authority", "localhost"},
            {":path", "/benchmark.BenchmarkService/GetSum"},
            {"te", "trailers"}, {"content-type", "application/grpc+proto"},
        };
        for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
            rc = angrpc_meta_add(req, (const uint8_t *)pairs[i][0],
                                 strlen(pairs[i][0]),
                                 (const uint8_t *)pairs[i][1],
                                 strlen(pairs[i][1]));
            CHECK(rc == ANGRPC_OK, "meta_add req header");
        }
        rc = angrpc_meta_serialize(req, out, sizeof(out), &n);
        CHECK(rc == ANGRPC_OK, "meta_serialize req");
        uint32_t enc = 0xDEAD;
        rc = angrpc_request_headers_validate(out, n, &enc);
        CHECK(rc == 0 && enc == ANGRPC_ENCODING_IDENTITY,
              "request_headers_validate");
        uint32_t renc = 0xDEAD;
        uint64_t http = 0;
        const uint8_t resp_meta[] = {
            0x07, 0x00, 0x00, 0x00, ':', 's', 't', 'a', 't', 'u', 's',
            0x03, 0x00, 0x00, 0x00, '2', '0', '0',
            0x0C, 0x00, 0x00, 0x00, 'c', 'o', 'n', 't', 'e', 'n', 't', '-',
            't', 'y', 'p', 'e',
            0x10, 0x00, 0x00, 0x00, 'a', 'p', 'p', 'l', 'i', 'c', 'a', 't',
            'i', 'o', 'n', '/', 'g', 'r', 'p', 'c'};
        rc = angrpc_response_headers_validate(resp_meta, sizeof(resp_meta),
                                              &renc, &http);
        CHECK(rc == 0 && renc == ANGRPC_ENCODING_IDENTITY && http == 200,
              "response_headers_validate");
        angrpc_meta_free(req);
    }

    printf("capi_c_smoke: %d checks, 0 failures\n", checks);
    return 0;
}
