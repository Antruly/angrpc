/* C11 smoke test for the full angrpc C ABI: all-wire fields, compression,
 * status/metadata, call handles (unary/stream/deadline/cancel/RST), schema
 * messages (nested/packed/unknown/proto2 required). */
#define _POSIX_C_SOURCE 200809L
#include "angrpc.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0;

#define CHECK(cond, what)                                                    \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            fprintf(stderr, "capi_full_c_smoke FAIL: %s (line %d)\n",        \
                    (what), __LINE__);                                       \
            return 1;                                                        \
        }                                                                    \
    } while (0)

static uint8_t *read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf); fclose(f); return NULL;
    }
    buf[n] = 0;
    fclose(f);
    *out_len = (size_t)n;
    return buf;
}

static int contains(const uint8_t *hay, size_t hn, const uint8_t *needle,
                    size_t nn) {
    if (nn == 0 || hn < nn) return 0;
    for (size_t i = 0; i + nn <= hn; i++) {
        if (memcmp(hay + i, needle, nn) == 0) return 1;
    }
    return 0;
}

static size_t pack_meta_n(uint8_t *out, size_t cap, const char **names,
                          const char **vals, int count) {
    size_t pos = 0;
    for (int i = 0; i < count; i++) {
        uint32_t nl = (uint32_t)strlen(names[i]);
        uint32_t vl = (uint32_t)strlen(vals[i]);
        if (pos + 8 + nl + vl > cap) return 0;
        memcpy(out + pos, &nl, 4); pos += 4;
        memcpy(out + pos, names[i], nl); pos += nl;
        memcpy(out + pos, &vl, 4); pos += 4;
        memcpy(out + pos, vals[i], vl); pos += vl;
    }
    return pos;
}

int main(void) {
    uint8_t ob[4096], bb[4096];
    size_t n = 0;

    /* All-wire field helpers. */
    {
        double d = 0.0; float f = 0.0f; uint64_t u64 = 0; uint32_t u32 = 0;
        int32_t si32 = 0; int64_t si64 = 0; bool b = false, found = false;
        CHECK(angrpc_field_put_double(ob, sizeof ob, 1, 1.5, &n) == 0 && n == 9,
              "put double");
        CHECK(angrpc_field_get_double(ob, n, 1, &d, &found) == 0 && found && d == 1.5,
              "get double");
        CHECK(angrpc_field_put_float(ob, sizeof ob, 2, -2.25f, &n) == 0 && n == 5,
              "put float");
        CHECK(angrpc_field_get_float(ob, n, 2, &f, &found) == 0 && found &&
              fabsf(f + 2.25f) < 1e-6f, "get float");
        CHECK(angrpc_field_put_fixed64(ob, sizeof ob, 3, 0x1122334455667788ull, &n) == 0,
              "put fixed64");
        CHECK(angrpc_field_get_fixed64(ob, n, 3, &u64, &found) == 0 && found &&
              u64 == 0x1122334455667788ull, "get fixed64");
        CHECK(angrpc_field_put_fixed32(ob, sizeof ob, 4, 0x89ABCDEFu, &n) == 0,
              "put fixed32");
        CHECK(angrpc_field_get_fixed32(ob, n, 4, &u32, &found) == 0 && found &&
              u32 == 0x89ABCDEFu, "get fixed32");
        CHECK(angrpc_field_put_sint32(ob, sizeof ob, 5, -123456, &n) == 0,
              "put sint32");
        CHECK(angrpc_field_get_sint32(ob, n, 5, &si32, &found) == 0 && found &&
              si32 == -123456, "get sint32");
        CHECK(angrpc_field_put_sint64(ob, sizeof ob, 6, -9876543210123ll, &n) == 0,
              "put sint64");
        CHECK(angrpc_field_get_sint64(ob, n, 6, &si64, &found) == 0 && found &&
              si64 == -9876543210123ll, "get sint64");
        CHECK(angrpc_field_put_bool(ob, sizeof ob, 7, true, &n) == 0,
              "put bool");
        CHECK(angrpc_field_get_bool(ob, n, 7, &b, &found) == 0 && found && b,
              "get bool");
        const uint8_t rawmem[] = {0x08, 0x05, 0x12, 0x03, 'a', 'b', 'c'};
        CHECK(angrpc_field_get_raw(rawmem, sizeof rawmem, 2, bb, sizeof bb, &n,
                                   &found) == 0 && found && n == 5 &&
              memcmp(bb, rawmem + 2, 5) == 0, "get_raw bytes");
        CHECK(angrpc_field_get_raw(rawmem, sizeof rawmem, 2, NULL, 0, &n, &found) ==
              ANGRPC_ERR_BUFFER_TOO_SMALL && n == 5, "get_raw size query");
    }

    /* Compression and compressed frames. */
    {
        uint8_t msg[1024];
        for (size_t i = 0; i < sizeof msg; i++) msg[i] = (uint8_t)(i * 7);
        for (uint32_t enc = 1; enc <= 2; enc++) {
            uint8_t comp[4096], dec[2048], frame[8192];
            size_t cn = 0, dn = 0, fn = 0, used = 0;
            uint32_t flag = 0;
            CHECK(angrpc_compress(enc, msg, sizeof msg, comp, sizeof comp, &cn) == 0 &&
                  cn > 0 && cn < sizeof msg, "compress");
            CHECK(angrpc_decompress(enc, comp, cn, sizeof msg, dec, sizeof dec, &dn) == 0 &&
                  dn == sizeof msg && memcmp(dec, msg, dn) == 0, "decompress");
            CHECK(angrpc_frame_encode_compressed(msg, sizeof msg, enc, 1 << 20, frame,
                                                 sizeof frame, &fn) == 0 &&
                  fn == cn + 5 && frame[0] == 1, "frame_encode_compressed");
            CHECK(angrpc_frame_decode_ext(frame, fn, enc, 1 << 20, dec, sizeof dec,
                                          &dn, &used, &flag) == 0 &&
                  flag == 1 && used == fn && dn == sizeof msg &&
                  memcmp(dec, msg, dn) == 0, "frame_decode_ext");
            CHECK(angrpc_frame_decode_ext(frame, fn, 0, 1 << 20, dec, sizeof dec,
                                          &dn, &used, &flag) == ANGRPC_ERR_INVALID,
                  "compressed frame identity invalid");
            CHECK(angrpc_decompress(enc, (const uint8_t *)"junk", 4, 16, dec,
                                    sizeof dec, &dn) == ANGRPC_ERR_INVALID,
                  "decompress junk");
        }
        /* Decompression bomb limit: compress 200k zeros with zlib through C ABI. */
        static uint8_t zeros[200000];
        uint8_t zbuf[4096], small[64];
        size_t zn = 0, sn = 0;
        CHECK(angrpc_compress(2, zeros, sizeof zeros, zbuf, sizeof zbuf, &zn) == 0,
              "compress zeros");
        CHECK(angrpc_decompress(2, zbuf, zn, 64, small, sizeof small, &sn) ==
              ANGRPC_ERR_TOO_LARGE, "decompress bomb limit");
        uint8_t badflag[5] = {2, 0, 0, 0, 0};
        uint32_t bflag = 0;
        CHECK(angrpc_frame_decode_ext(badflag, 5, 0, 64, small, sizeof small, &sn,
                                      &n, &bflag) == ANGRPC_ERR_FLAG, "bad flag");
    }

    /* Status / metadata parsing. */
    {
        const char *names[] = {"grpc-status", "grpc-message", "x-a"};
        const char *vals[] = {"5", "not%20found", "v"};
        uint8_t meta[256];
        size_t ml = pack_meta_n(meta, sizeof meta, names, vals, 3);
        uint64_t cnt = 0;
        CHECK(angrpc_meta_count(meta, ml, &cnt) == 0 && cnt == 3, "meta_count");
        uint8_t ov[64];
        size_t on = 0;
        bool found = false;
        CHECK(angrpc_meta_get(meta, ml, (const uint8_t *)"grpc-message", 12, ov,
                              sizeof ov, &on, &found) == 0 && found &&
              on == 11 && memcmp(ov, "not%20found", 11) == 0, "meta_get");
        int64_t code = -1, err = -1;
        bool has = false;
        CHECK(angrpc_status_parse_meta(meta, ml, &code, &has, &err) == 0 &&
              code == 5 && has && err == 0, "status_parse_meta");
        CHECK(angrpc_status_message_from_meta(meta, ml, ov, sizeof ov, &on, &has) == 0 &&
              has && on == 9 && memcmp(ov, "not found", 9) == 0,
              "status_message_from_meta");
    }

    /* Call handle: unary with gzip response, deadline, cancel, RST. */
    {
        const char *rnames[] = {":method", ":scheme", ":path", ":authority",
                                "te", "content-type"};
        const char *rvals[] = {"POST", "http", "/benchmark.BenchmarkService/GetSum",
                               "localhost", "trailers", "application/grpc+proto"};
        uint8_t rmeta[512];
        size_t rml = pack_meta_n(rmeta, sizeof rmeta, rnames, rvals, 6);
        const char *hnames[] = {":status", "content-type", "grpc-encoding"};
        const char *hvals[] = {"200", "application/grpc+proto", "gzip"};
        uint8_t hmeta[256];
        size_t hml = pack_meta_n(hmeta, sizeof hmeta, hnames, hvals, 3);
        const char *tnames[] = {"grpc-status"};
        const char *tvals[] = {"0"};
        uint8_t tmeta[128];
        size_t tml = pack_meta_n(tmeta, sizeof tmeta, tnames, tvals, 1);

        angrpc_call c = angrpc_call_new(0, 0);
        CHECK(c > 0, "call_new");
        CHECK(angrpc_call_begin_request(c, rmeta, rml) == 0, "begin_request");
        size_t need = 0;
        CHECK(angrpc_call_send_message(c, (const uint8_t *)"\x08\x03\x10\x04", 4, 0,
                                       NULL, 0, &need, NULL) ==
              ANGRPC_ERR_BUFFER_TOO_SMALL && need == 9, "send size query");
        CHECK(angrpc_call_state(c) == 1, "size query no commit");
        uint8_t fr[64];
        size_t fl = 0;
        bool cmp = false;
        CHECK(angrpc_call_send_message(c, (const uint8_t *)"\x08\x03\x10\x04", 4, 0,
                                       fr, sizeof fr, &fl, &cmp) == 0 && fl == 9 && !cmp,
              "send identity");
        CHECK(angrpc_call_request_close(c) == 0, "request_close");

        angrpc_call s = angrpc_call_new(1, 0);
        CHECK(angrpc_call_on_headers(s, rmeta, rml) == 0, "server request headers");
        CHECK(angrpc_call_on_data(s, fr, fl, true) == 0, "server on_data");
        CHECK(angrpc_call_message_count(s) == 1, "server msg count");
        CHECK(angrpc_call_on_headers(s, hmeta, hml) == 0, "server response headers");
        uint8_t rfr[128];
        size_t rfl = 0;
        CHECK(angrpc_call_send_message(s, (const uint8_t *)"\x08\x07", 2, 1, rfr,
                                       sizeof rfr, &rfl, &cmp) == 0 && cmp &&
              rfl > 5 && rfr[0] == 1, "server gzip response");
        CHECK(angrpc_call_on_trailers(s, tmeta, tml) == 0 &&
              angrpc_call_status_code(s) == 0, "server trailers");
        angrpc_call_free(s);

        CHECK(angrpc_call_on_headers(c, hmeta, hml) == 0, "client response headers");
        CHECK(angrpc_call_on_data(c, rfr, rfl, false) == 0 &&
              angrpc_call_message_count(c) == 1, "client gzip decode");
        CHECK(angrpc_call_on_trailers(c, tmeta, tml) == 0 &&
              angrpc_call_status_code(c) == 0 &&
              angrpc_call_state(c) == 4, "client done");
        int64_t evc = angrpc_call_event_count(c);
        CHECK(evc >= 3, "client events");
        int saw_msg = 0, saw_comp = 0;
        for (int64_t i = 0; i < evc; i++) {
            if (angrpc_call_event_type(c, (uint64_t)i) == 3) {
                saw_msg = 1;
                saw_comp = angrpc_call_event_compressed(c, (uint64_t)i) == 1;
                uint8_t m[16];
                size_t mn = 0;
                CHECK(angrpc_call_event_data(c, (uint64_t)i, m, sizeof m, &mn) == 0 &&
                      mn == 2 && m[0] == 0x08 && m[1] == 0x07, "event payload");
            }
        }
        CHECK(saw_msg && saw_comp, "compressed message event");
        angrpc_call_free(c);

        /* Deadline -> DEADLINE_EXCEEDED + take_rst. */
        angrpc_call cd = angrpc_call_new(0, 0);
        angrpc_call_begin_request(cd, rmeta, rml);
        CHECK(angrpc_call_set_timeout(cd, 1000, 100) == 0, "set timeout");
        CHECK(angrpc_call_check_timeout(cd, 500) == 0, "not expired");
        CHECK(angrpc_call_check_timeout(cd, 1100) == 1, "expired");
        CHECK(angrpc_call_failed(cd) == 4 && angrpc_call_status_code(cd) == 4 &&
              angrpc_call_take_rst(cd) == 1 && angrpc_call_take_rst(cd) == 0,
              "deadline status/rst");
        angrpc_call_free(cd);

        /* Cancel and RST mapping. */
        angrpc_call cc = angrpc_call_new(0, 0);
        angrpc_call_begin_request(cc, rmeta, rml);
        CHECK(angrpc_call_cancel(cc) == 0 && angrpc_call_failed(cc) == 1 &&
              angrpc_call_status_code(cc) == 1, "cancel");
        angrpc_call_free(cc);
        angrpc_call cr = angrpc_call_new(0, 0);
        angrpc_call_begin_request(cr, rmeta, rml);
        CHECK(angrpc_call_on_rst(cr, 8) == 1 && angrpc_call_status_code(cr) == 1,
              "rst cancel");
        angrpc_call_free(cr);
        angrpc_call cr2 = angrpc_call_new(0, 0);
        angrpc_call_begin_request(cr2, rmeta, rml);
        CHECK(angrpc_call_on_rst(cr2, 7) == 14 && angrpc_call_status_code(cr2) == 14,
              "rst refused -> unavailable");
        angrpc_call_free(cr2);

        /* Client-streaming 2 messages -> 1 response. */
        angrpc_call cs = angrpc_call_new(0, 2);
        angrpc_call sv = angrpc_call_new(1, 2);
        angrpc_call_begin_request(cs, rmeta, rml);
        angrpc_call_on_headers(sv, rmeta, rml);
        uint8_t m1[64], m2[64];
        size_t l1 = 0, l2 = 0;
        CHECK(angrpc_call_send_message(cs, (const uint8_t *)"\x08\x01", 2, 0, m1,
                                       sizeof m1, &l1, NULL) == 0, "cs send1");
        CHECK(angrpc_call_send_message(cs, (const uint8_t *)"\x08\x02", 2, 0, m2,
                                       sizeof m2, &l2, NULL) == 0, "cs send2");
        angrpc_call_request_close(cs);
        CHECK(angrpc_call_on_data(sv, m1, l1, false) == 0 &&
              angrpc_call_on_data(sv, m2, l2, true) == 0 &&
              angrpc_call_message_count(sv) == 2, "cs server receives 2");
        angrpc_call_free(cs);
        angrpc_call_free(sv);
    }

    /* Schema and messages: nested/packed/unknown/proto2 required. */
    {
        size_t slen = 0, clen = 0, plen = 0;
        uint8_t *sdata = read_file("build/schemas/benchmark.pb", &slen);
        uint8_t *cdata = read_file("build/schemas/complex.pb", &clen);
        uint8_t *pdata = read_file("build/schemas/proto2.pb", &plen);
        CHECK(sdata && cdata && pdata, "read schema files");
        angrpc_schema sb = 0, sc = 0, sp = 0;
        CHECK(angrpc_schema_load(sdata, slen, &sb) == 0 && sb > 0, "load benchmark schema");
        CHECK(angrpc_schema_load(cdata, clen, &sc) == 0 && sc > 0, "load complex schema");
        CHECK(angrpc_schema_load(pdata, plen, &sp) == 0 && sp > 0, "load proto2 schema");
        uint64_t mid = 0;
        CHECK(angrpc_schema_find_msg(sb, (const uint8_t *)"benchmark.SumRequest", 20,
                                     &mid) == 0, "find SumRequest");
        angrpc_message sm = angrpc_message_new(sb, mid);
        CHECK(sm > 0, "message_new SumRequest");
        CHECK(angrpc_message_set_i64(sm, 1, 3) == 0 &&
              angrpc_message_set_i64(sm, 2, 4) == 0, "set SumRequest");
        uint8_t enc[64];
        size_t en = 0;
        CHECK(angrpc_message_encode(sm, enc, sizeof enc, &en) == 0 && en == 4 &&
              enc[0] == 0x08 && enc[1] == 3 && enc[2] == 0x10 && enc[3] == 4,
              "encode SumRequest");
        angrpc_message_free(sm);

        CHECK(angrpc_schema_find_msg(sc, (const uint8_t *)"test.Complex", 12, &mid) == 0,
              "find Complex");
        uint64_t cplx_mid = mid;
        uint64_t inner_mid = 0;
        CHECK(angrpc_schema_find_msg(sc, (const uint8_t *)"test.Inner", 10, &inner_mid) == 0,
              "find Inner");
        angrpc_message cp = angrpc_message_new(sc, cplx_mid);
        angrpc_message in = angrpc_message_new(sc, inner_mid);
        CHECK(cp > 0 && in > 0, "new Complex/Inner");
        CHECK(angrpc_message_set_i64(in, 1, 7) == 0 &&
              angrpc_message_set_string(in, 2, (const uint8_t *)"lbl", 3) == 0,
              "set Inner fields");
        CHECK(angrpc_message_set_msg(cp, 1, in) == 0, "set nested child");
        for (int i = 0; i < 3; i++) {
            CHECK(angrpc_message_add_i64(cp, 2, i + 1) == 0, "add packed int");
        }
        CHECK(angrpc_message_encode(cp, enc, sizeof enc, &en) == 0 && en > 0,
              "encode Complex");
        /* Check packed field 2 bytes 12 03 01 02 03. */
        CHECK(contains(enc, en, (const uint8_t *)"\x12\x03\x01\x02\x03", 5),
              "packed repeated encoded");
        /* Decode back and read nested child. */
        angrpc_message dp = angrpc_message_new(sc, cplx_mid);
        CHECK(angrpc_message_decode(dp, enc, en) == 0, "decode Complex");
        int64_t idx = -1;
        CHECK(angrpc_message_field_find(dp, 1, 0, &idx) == 0 && idx >= 0,
              "find nested field");
        angrpc_message child = angrpc_message_field_child(dp, (uint64_t)idx);
        CHECK(child > 0, "borrowed child");
        int64_t iidx = -1;
        int64_t iv = 0;
        CHECK(angrpc_message_field_find(child, 1, 0, &iidx) == 0 &&
              angrpc_message_field_i64(child, (uint64_t)iidx, &iv) == 0 && iv == 7,
              "read nested child field");
        angrpc_message_free(dp);

        /* Unknown field preserved and re-emitted. */
        static const uint8_t unknown[] = {0xa0, 0x06, 0x05}; /* field 100 varint 5 */
        uint8_t with_unk[128];
        memcpy(with_unk, enc, en);
        memcpy(with_unk + en, unknown, sizeof unknown);
        size_t wlen = en + sizeof unknown;
        angrpc_message up = angrpc_message_new(sc, cplx_mid);
        CHECK(angrpc_message_decode(up, with_unk, wlen) == 0, "decode with unknown");
        uint8_t enc2[256];
        size_t en2 = 0;
        CHECK(angrpc_message_encode(up, enc2, sizeof enc2, &en2) == 0 &&
              en2 >= sizeof unknown &&
              memcmp(enc2 + en2 - sizeof unknown, unknown, sizeof unknown) == 0,
              "unknown field re-emitted");
        angrpc_message_free(up);
        angrpc_message_free(cp);

        /* Proto2 required check. */
        CHECK(angrpc_schema_find_msg(sp, (const uint8_t *)"t2.P2", 5, &mid) == 0,
              "find P2");
        angrpc_message p2 = angrpc_message_new(sp, mid);
        CHECK(angrpc_message_validate_required(p2) == ANGRPC_ERR_INVALID,
              "missing required rejected");
        CHECK(angrpc_message_set_i64(p2, 1, 9) == 0 &&
              angrpc_message_validate_required(p2) == 0, "required set validates");
        angrpc_message_free(p2);

        angrpc_schema_free(sb);
        angrpc_schema_free(sc);
        angrpc_schema_free(sp);
        free(sdata); free(cdata); free(pdata);
    }

    printf("capi_full_c_smoke: %d checks, 0 failures\n", checks);
    return 0;
}
