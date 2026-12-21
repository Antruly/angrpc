// Full-feature C ABI + HTTP/2 adapter benchmarks (absolute/internal baselines;
// no independent gRPC implementation is installed on this host).
#include "angrpc.h"
#include "angrpc_h2.h"
#include "angrpc_transport.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <ctime>

static volatile uint64_t g_sink;

static uint64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void report(const char *name, uint64_t iters, uint64_t ns) {
    std::printf("entry %s iters %llu ns %llu\n", name,
                (unsigned long long)iters, (unsigned long long)ns);
    std::fflush(stdout);
}

static std::string pack_meta(
    std::initializer_list<std::pair<std::string, std::string>> pairs) {
    std::string out;
    for (const auto &kv : pairs) {
        uint32_t nl = (uint32_t)kv.first.size();
        uint32_t vl = (uint32_t)kv.second.size();
        out.append((const char *)&nl, 4);
        out.append(kv.first);
        out.append((const char *)&vl, 4);
        out.append(kv.second);
    }
    return out;
}

static const std::string kReqMeta = pack_meta({
    {":method", "POST"}, {":scheme", "http"},
    {":path", "/benchmark.BenchmarkService/GetSum"},
    {":authority", "localhost"}, {"te", "trailers"},
    {"content-type", "application/grpc+proto"},
    {"x-req", "hello"}, {"x-bin-bin", "AQID"},
});
static const std::string kRespMeta = pack_meta({
    {":status", "200"}, {"content-type", "application/grpc+proto"},
    {"x-resp", "yes"},
});
static const std::string kTrailers = pack_meta({
    {"grpc-status", "0"}, {"grpc-message", "ok"}, {"x-tail", "done"},
});

extern "C" __attribute__((noinline)) void
bench_cabi_call_unary(uint64_t iters) {
    uint8_t frame[64], rframe[64];
    uint64_t chk = 0;
    for (uint64_t i = 0; i < iters; i++) {
        int64_t c = angrpc_call_new(0, 0);
        int64_t s = angrpc_call_new(1, 0);
        size_t fl = 0, rfl = 0;
        angrpc_call_begin_request(c, (const uint8_t *)kReqMeta.data(),
                                  kReqMeta.size());
        angrpc_call_send_message(c, (const uint8_t *)"\x08\x03\x10\x04", 4, 0,
                                 frame, sizeof frame, &fl, nullptr);
        angrpc_call_request_close(c);
        angrpc_call_on_headers(s, (const uint8_t *)kReqMeta.data(),
                               kReqMeta.size());
        angrpc_call_on_data(s, frame, fl, true);
        angrpc_call_on_headers(s, (const uint8_t *)kRespMeta.data(),
                               kRespMeta.size());
        angrpc_call_send_message(s, (const uint8_t *)"\x08\x07", 2, 0, rframe,
                                 sizeof rframe, &rfl, nullptr);
        angrpc_call_on_trailers(s, (const uint8_t *)kTrailers.data(),
                                kTrailers.size());
        angrpc_call_on_headers(c, (const uint8_t *)kRespMeta.data(),
                               kRespMeta.size());
        angrpc_call_on_data(c, rframe, rfl, false);
        angrpc_call_on_trailers(c, (const uint8_t *)kTrailers.data(),
                                kTrailers.size());
        chk += (uint64_t)angrpc_call_status_code(c);
        chk += (uint64_t)angrpc_call_message_count(s);
        angrpc_call_free(c);
        angrpc_call_free(s);
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_stream_100(uint64_t iters) {
    uint8_t frame[64], rframe[64];
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        int64_t c = angrpc_call_new(0, 3);
        int64_t s = angrpc_call_new(1, 3);
        angrpc_call_begin_request(c, (const uint8_t *)kReqMeta.data(),
                                  kReqMeta.size());
        angrpc_call_on_headers(s, (const uint8_t *)kReqMeta.data(),
                               kReqMeta.size());
        angrpc_call_on_headers(s, (const uint8_t *)kRespMeta.data(),
                               kRespMeta.size());
        angrpc_call_on_headers(c, (const uint8_t *)kRespMeta.data(),
                               kRespMeta.size());
        for (int i = 0; i < 100; i++) {
            size_t fl = 0, rfl = 0;
            angrpc_call_send_message(c, (const uint8_t *)"\x08\x01", 2, 0,
                                     frame, sizeof frame, &fl, nullptr);
            angrpc_call_on_data(s, frame, fl, false);
            angrpc_call_send_message(s, (const uint8_t *)"\x08\x02", 2, 0,
                                     rframe, sizeof rframe, &rfl, nullptr);
            angrpc_call_on_data(c, rframe, rfl, false);
        }
        angrpc_call_request_close(c);
        angrpc_call_on_trailers(s, (const uint8_t *)kTrailers.data(),
                                kTrailers.size());
        angrpc_call_on_trailers(c, (const uint8_t *)kTrailers.data(),
                                kTrailers.size());
        chk += (uint64_t)angrpc_call_message_count(c) +
               (uint64_t)angrpc_call_message_count(s);
        angrpc_call_free(c);
        angrpc_call_free(s);
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_large64k(uint64_t iters) {
    static uint8_t msg[65536];
    static uint8_t frame[65536 + 16];
    for (size_t i = 0; i < sizeof msg; i++) msg[i] = (uint8_t)(i & 0xff);
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        int64_t s = angrpc_call_new(1, 3);
        angrpc_call_on_headers(s, (const uint8_t *)kReqMeta.data(),
                               kReqMeta.size());
        angrpc_call_on_headers(s, (const uint8_t *)kRespMeta.data(),
                               kRespMeta.size());
        size_t fl = 0;
        angrpc_call_send_message(s, msg, sizeof msg, 0, frame, sizeof frame,
                                 &fl, nullptr);
        chk += fl + frame[100];
        angrpc_call_free(s);
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_compress_gzip(uint64_t iters) {
    static uint8_t msg[4096];
    for (size_t i = 0; i < sizeof msg; i++) msg[i] = (uint8_t)(i & 0x3f);
    uint8_t out[8192];
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        size_t n = 0;
        angrpc_compress(ANGRPC_ENCODING_GZIP, msg, sizeof msg, out, sizeof out,
                        &n);
        chk += n;
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_decompress_gzip(uint64_t iters) {
    static uint8_t msg[4096];
    for (size_t i = 0; i < sizeof msg; i++) msg[i] = (uint8_t)(i & 0x3f);
    uint8_t comp[8192];
    size_t cn = 0;
    angrpc_compress(ANGRPC_ENCODING_GZIP, msg, sizeof msg, comp, sizeof comp,
                    &cn);
    uint8_t out[8192];
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        size_t n = 0;
        angrpc_decompress(ANGRPC_ENCODING_GZIP, comp, cn, sizeof msg, out,
                          sizeof out, &n);
        chk += n;
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_metadata(uint64_t iters) {
    uint8_t out[1024];
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        angrpc_meta h = angrpc_meta_new();
        angrpc_meta_add(h, (const uint8_t *)":method", 7, (const uint8_t *)"POST", 4);
        angrpc_meta_add(h, (const uint8_t *)":scheme", 7, (const uint8_t *)"http", 4);
        angrpc_meta_add(h, (const uint8_t *)":path", 5,
                        (const uint8_t *)"/benchmark.BenchmarkService/GetSum", 34);
        angrpc_meta_add(h, (const uint8_t *)":authority", 10,
                        (const uint8_t *)"localhost", 9);
        angrpc_meta_add(h, (const uint8_t *)"te", 2, (const uint8_t *)"trailers", 8);
        angrpc_meta_add(h, (const uint8_t *)"content-type", 12,
                        (const uint8_t *)"application/grpc+proto", 22);
        angrpc_meta_add(h, (const uint8_t *)"x-test", 6, (const uint8_t *)"value", 5);
        size_t n = 0;
        angrpc_meta_serialize(h, out, sizeof out, &n);
        uint32_t enc = 0;
        int64_t rc = angrpc_request_headers_validate(out, n, &enc);
        chk += n + (uint64_t)rc + enc;
        angrpc_meta_free(h);
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_cancel(uint64_t iters) {
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        int64_t c = angrpc_call_new(0, 0);
        angrpc_call_begin_request(c, (const uint8_t *)kReqMeta.data(),
                                  kReqMeta.size());
        angrpc_call_cancel(c);
        chk += (uint64_t)angrpc_call_take_rst(c) +
               (uint64_t)angrpc_call_status_code(c);
        angrpc_call_free(c);
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_deadline(uint64_t iters) {
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        int64_t c = angrpc_call_new(0, 0);
        angrpc_call_begin_request(c, (const uint8_t *)kReqMeta.data(),
                                  kReqMeta.size());
        angrpc_call_set_timeout(c, 1000, 0);
        chk += (uint64_t)angrpc_call_check_timeout(c, 1000) +
               (uint64_t)angrpc_call_take_rst(c) +
               (uint64_t)angrpc_call_status_code(c);
        angrpc_call_free(c);
    }
    g_sink ^= chk;
}

extern "C" __attribute__((noinline)) void
bench_cabi_status_details(uint64_t iters) {
    // google.rpc.Status{code=5,message="missing"} base64 = CAUSB21pc3Npbmc=
    std::string meta = pack_meta({
        {"grpc-status", "5"},
        {"grpc-message", "not%20found"},
        {"grpc-status-details-bin", "CAUSB21pc3Npbmc="},
    });
    uint8_t buf[128];
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        int64_t code = 0, err = 0;
        bool has = false;
        angrpc_status_parse_meta((const uint8_t *)meta.data(), meta.size(),
                                 &code, &has, &err);
        size_t n = 0;
        angrpc_status_message_from_meta((const uint8_t *)meta.data(),
                                        meta.size(), buf, sizeof buf, &n, &has);
        size_t dn = 0;
        angrpc_status_details_from_meta((const uint8_t *)meta.data(),
                                        meta.size(), buf, sizeof buf, &dn, &has);
        int64_t dcode = 0;
        angrpc_status_details_code_from_meta((const uint8_t *)meta.data(),
                                             meta.size(), &dcode, &has);
        chk += (uint64_t)code + n + dn + (uint64_t)dcode + (uint64_t)err;
    }
    g_sink ^= chk;
}

// --- HTTP/2 in-memory pump benchmarks -------------------------------------

struct H2Env {
    angrpc_transport *ct = nullptr;
    angrpc_transport *st = nullptr;
    angrpc_grpc_client client = 0;
    angrpc_grpc_server server = 0;
};

static H2Env h2_make() {
    H2Env e;
    angrpc_transport_options opt{};
    angrpc_transport_anhttp2_create(0, &opt, &e.ct);
    angrpc_transport_anhttp2_create(1, &opt, &e.st);
    e.client = angrpc_grpc_client_new(e.ct);
    e.server = angrpc_grpc_server_new(e.st);
    const char *p = "/benchmark.BenchmarkService/GetSum";
    angrpc_grpc_server_set_method_type(e.server, p, strlen(p), 0);
    const char *p2 = "/benchmark.BenchmarkService/StreamSum";
    angrpc_grpc_server_set_method_type(e.server, p2, strlen(p2), 1);
    angrpc_grpc_client_start(e.client);
    angrpc_grpc_server_start(e.server);
    return e;
}

static void h2_free(H2Env *e) {
    if (e->client) angrpc_grpc_client_free(e->client);
    if (e->server) angrpc_grpc_server_free(e->server);
    if (e->ct) angrpc_transport_free(e->ct);
    if (e->st) angrpc_transport_free(e->st);
    e->client = 0;
    e->server = 0;
    e->ct = nullptr;
    e->st = nullptr;
}

// Concrete pump that returns true when any byte moved in either direction.
static bool pump_once(H2Env &e) {
    bool moved = false;
    for (int dir = 0; dir < 2; dir++) {
        bool from_client = (dir == 0);
        for (;;) {
            size_t need = 0;
            int rc = from_client
                         ? angrpc_grpc_client_drain(e.client, nullptr, 0, &need)
                         : angrpc_grpc_server_drain(e.server, nullptr, 0, &need);
            if (rc != 0 || need == 0) break;
            std::vector<uint8_t> tmp(need);
            size_t got = 0;
            rc = from_client
                     ? angrpc_grpc_client_drain(e.client, tmp.data(), tmp.size(), &got)
                     : angrpc_grpc_server_drain(e.server, tmp.data(), tmp.size(), &got);
            if (rc != 0 || got == 0) break;
            size_t pos = 0;
            while (pos < got) {
                size_t use = std::min<size_t>(16384, got - pos);
                size_t consumed = 0;
                if (from_client)
                    angrpc_grpc_server_feed(e.server, tmp.data() + pos, use, &consumed);
                else
                    angrpc_grpc_client_feed(e.client, tmp.data() + pos, use, &consumed);
                pos += consumed ? consumed : use;
            }
            moved = true;
            if (got < need) break;
        }
    }
    return moved;
}

template <typename Pred>
static bool pump_until(H2Env &e, Pred pred, int max_rounds = 4000) {
    int idle = 0;
    for (int i = 0; i < max_rounds; i++) {
        if (pred()) return true;
        if (!pump_once(e)) {
            if (++idle > 2) return pred();
        } else {
            idle = 0;
        }
    }
    return pred();
}

static void pump_quiesce(H2Env &e) {
    int idle = 0;
    for (int i = 0; i < 200; i++) {
        if (!pump_once(e)) {
            if (++idle > 1) break;
        } else {
            idle = 0;
        }
    }
}

static void respond_echo(H2Env &e, uint64_t sid, int msgs, const std::string &payload) {
    angrpc_grpc_server_send_response_headers(e.server, sid, 0, nullptr, 0);
    for (int i = 0; i < msgs; i++) {
        angrpc_grpc_server_send_message(e.server, sid,
                                        (const uint8_t *)payload.data(),
                                        payload.size(), 0);
    }
    angrpc_grpc_server_send_trailers(e.server, sid,
                                     (const uint8_t *)kTrailers.data(),
                                     kTrailers.size());
}

// Service all pending server events; for REQUEST_END respond with msgs echoes.
static uint64_t service_server(H2Env &e, uint64_t *responded_mask,
                               int msgs, const std::string &payload) {
    uint64_t count = 0;
    angrpc_grpc_server_event ev;
    while (angrpc_grpc_server_next_event(e.server, &ev) > 0) {
        if (ev.kind != ANGRPC_GRPC_SERVER_EV_REQUEST_END) continue;
        if (responded_mask) {
            for (int k = 0; k < 8; k++) {
                if (ev.stream_id == responded_mask[k]) continue;
            }
            bool seen = false;
            for (int k = 0; k < 8; k++)
                if (responded_mask[k] == ev.stream_id) seen = true;
            if (seen) continue;
            for (int k = 0; k < 8; k++)
                if (responded_mask[k] == 0) { responded_mask[k] = ev.stream_id; break; }
        }
        respond_echo(e, ev.stream_id, msgs, payload);
        count++;
    }
    return count;
}

extern "C" __attribute__((noinline)) void
bench_h2_unary_echo(uint64_t iters) {
    H2Env e = h2_make();
    pump_quiesce(e);
    uint64_t chk = 0;
    const std::string msg("\x08\x03\x10\x04", 4);
    for (uint64_t it = 0; it < iters; it++) {
        uint64_t sid = 0;
        angrpc_grpc_client_open_call(e.client,
                                     "/benchmark.BenchmarkService/GetSum", 34,
                                     "localhost", 9, nullptr, 0, 0, 0, 0, 0,
                                     &sid);
        angrpc_grpc_client_send_message(e.client, sid,
                                        (const uint8_t *)msg.data(), msg.size());
        angrpc_grpc_client_close_send(e.client, sid);
        bool responded = false;
        for (int r = 0; r < 200000; r++) {
            angrpc_grpc_server_event ev;
            while (angrpc_grpc_server_next_event(e.server, &ev) > 0) {
                if (ev.kind == ANGRPC_GRPC_SERVER_EV_REQUEST_END &&
                    ev.stream_id == sid) {
                    respond_echo(e, sid, 1, msg);
                    responded = true;
                }
            }
            if (responded) break;
            pump_once(e);
        }
        pump_until(e, [&]() {
            int64_t c = 0;
            return angrpc_grpc_client_get_call(e.client, sid, &c) == 0 &&
                   angrpc_call_state(c) == 4;
        }, 20000);
        int64_t c = 0;
        angrpc_grpc_client_get_call(e.client, sid, &c);
        chk += (uint64_t)angrpc_call_status_code(c) +
               (uint64_t)angrpc_call_message_count(c);
    }
    g_sink ^= chk;
    h2_free(&e);
}

extern "C" __attribute__((noinline)) void
bench_h2_stream_10(uint64_t iters) {
    H2Env e = h2_make();
    pump_quiesce(e);
    uint64_t chk = 0;
    const std::string msg("\x08\x01", 2);
    for (uint64_t it = 0; it < iters; it++) {
        uint64_t sid = 0;
        angrpc_grpc_client_open_call(e.client,
                                     "/benchmark.BenchmarkService/StreamSum", 37,
                                     "localhost", 9, nullptr, 0, 1, 0, 0, 0,
                                     &sid);
        angrpc_grpc_client_send_message(e.client, sid,
                                        (const uint8_t *)msg.data(), msg.size());
        angrpc_grpc_client_close_send(e.client, sid);
        bool responded = false;
        for (int r = 0; r < 200000; r++) {
            angrpc_grpc_server_event ev;
            while (angrpc_grpc_server_next_event(e.server, &ev) > 0) {
                if (ev.kind == ANGRPC_GRPC_SERVER_EV_REQUEST_END &&
                    ev.stream_id == sid) {
                    respond_echo(e, sid, 10, msg);
                    responded = true;
                }
            }
            if (responded) break;
            pump_once(e);
        }
        pump_until(e, [&]() {
            int64_t c = 0;
            return angrpc_grpc_client_get_call(e.client, sid, &c) == 0 &&
                   angrpc_call_state(c) == 4;
        }, 20000);
        int64_t c = 0;
        angrpc_grpc_client_get_call(e.client, sid, &c);
        chk += (uint64_t)angrpc_call_status_code(c) +
               (uint64_t)angrpc_call_message_count(c);
    }
    g_sink ^= chk;
    h2_free(&e);
}

extern "C" __attribute__((noinline)) void
bench_h2_large64k(uint64_t iters) {
    H2Env e = h2_make();
    pump_quiesce(e);
    std::string msg(65536, 'x');
    for (size_t i = 0; i < msg.size(); i++) msg[i] = (char)(i & 0xff);
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        uint64_t sid = 0;
        angrpc_grpc_client_open_call(e.client,
                                     "/benchmark.BenchmarkService/GetSum", 34,
                                     "localhost", 9, nullptr, 0, 0, 0, 0, 0,
                                     &sid);
        angrpc_grpc_client_send_message(e.client, sid,
                                        (const uint8_t *)msg.data(), msg.size());
        angrpc_grpc_client_close_send(e.client, sid);
        bool responded = false;
        for (int r = 0; r < 500000; r++) {
            angrpc_grpc_server_event ev;
            while (angrpc_grpc_server_next_event(e.server, &ev) > 0) {
                if (ev.kind == ANGRPC_GRPC_SERVER_EV_REQUEST_END &&
                    ev.stream_id == sid) {
                    respond_echo(e, sid, 1, msg);
                    responded = true;
                }
            }
            if (responded) break;
            pump_once(e);
        }
        pump_until(e, [&]() {
            int64_t c = 0;
            return angrpc_grpc_client_get_call(e.client, sid, &c) == 0 &&
                   angrpc_call_state(c) == 4;
        }, 200000);
        int64_t c = 0;
        angrpc_grpc_client_get_call(e.client, sid, &c);
        chk += (uint64_t)angrpc_call_status_code(c) +
               (uint64_t)angrpc_call_message_count(c);
    }
    g_sink ^= chk;
    h2_free(&e);
}

extern "C" __attribute__((noinline)) void
bench_h2_multiplex_8(uint64_t iters) {
    H2Env e = h2_make();
    pump_quiesce(e);
    uint64_t chk = 0;
    const std::string msg("\x08\x05", 2);
    for (uint64_t it = 0; it < iters; it++) {
        uint64_t sids[8];
        for (int k = 0; k < 8; k++) {
            angrpc_grpc_client_open_call(e.client,
                                         "/benchmark.BenchmarkService/GetSum", 34,
                                         "localhost", 9, nullptr, 0, 0, 0, 0, 0,
                                         &sids[k]);
            angrpc_grpc_client_send_message(e.client, sids[k],
                                            (const uint8_t *)msg.data(), msg.size());
            angrpc_grpc_client_close_send(e.client, sids[k]);
        }
        uint64_t responded[8] = {0};
        for (int r = 0; r < 100000; r++) {
            angrpc_grpc_server_event ev;
            while (angrpc_grpc_server_next_event(e.server, &ev) > 0) {
                if (ev.kind != ANGRPC_GRPC_SERVER_EV_REQUEST_END) continue;
                bool seen = false;
                for (int k = 0; k < 8; k++)
                    if (responded[k] == ev.stream_id) seen = true;
                if (seen) continue;
                for (int k = 0; k < 8; k++)
                    if (responded[k] == 0) { responded[k] = ev.stream_id; break; }
                respond_echo(e, ev.stream_id, 1, msg);
            }
            bool all_done = true;
            for (int k = 0; k < 8; k++) {
                int64_t c = 0;
                if (angrpc_grpc_client_get_call(e.client, sids[k], &c) != 0 ||
                    angrpc_call_state(c) != 4)
                    all_done = false;
            }
            if (all_done) break;
            pump_once(e);
        }
        for (int k = 0; k < 8; k++) {
            int64_t c = 0;
            angrpc_grpc_client_get_call(e.client, sids[k], &c);
            chk += (uint64_t)angrpc_call_status_code(c) +
                   (uint64_t)angrpc_call_message_count(c);
        }
    }
    g_sink ^= chk;
    h2_free(&e);
}

extern "C" __attribute__((noinline)) void
bench_h2_ping(uint64_t iters) {
    H2Env e = h2_make();
    pump_quiesce(e);
    uint64_t chk = 0;
    for (uint64_t it = 0; it < iters; it++) {
        uint64_t opaque = it + 1;
        angrpc_grpc_client_ping(e.client, opaque);
        for (int r = 0; r < 1000; r++) {
            pump_once(e);
            uint64_t op = 0;
            uint32_t ack = 0;
            if (angrpc_grpc_client_poll_ping(e.client, &op, &ack) == 1) {
                chk += op + ack;
                break;
            }
        }
    }
    g_sink ^= chk;
    h2_free(&e);
}

template <typename Fn>
static void run_entry(const char *name, uint64_t iters, Fn fn) {
    uint64_t t0 = now_ns();
    fn(iters);
    uint64_t t1 = now_ns();
    report(name, iters, t1 - t0);
}

int main() {
    run_entry("cabi_call_unary", 20000, bench_cabi_call_unary);
    run_entry("cabi_stream_100", 500, bench_cabi_stream_100);
    run_entry("cabi_large64k", 300, bench_cabi_large64k);
    run_entry("cabi_compress_gzip_4k", 2000, bench_cabi_compress_gzip);
    run_entry("cabi_decompress_gzip_4k", 10000, bench_cabi_decompress_gzip);
    run_entry("cabi_metadata_build_validate", 20000, bench_cabi_metadata);
    run_entry("cabi_cancel", 20000, bench_cabi_cancel);
    run_entry("cabi_deadline", 20000, bench_cabi_deadline);
    run_entry("cabi_status_details", 50000, bench_cabi_status_details);
    run_entry("h2_unary_echo", 2000, bench_h2_unary_echo);
    run_entry("h2_stream_10", 300, bench_h2_stream_10);
    run_entry("h2_large64k_echo", 60, bench_h2_large64k);
    run_entry("h2_multiplex_8", 100, bench_h2_multiplex_8);
    run_entry("h2_ping", 2000, bench_h2_ping);
    std::printf("sink %llu\n", (unsigned long long)g_sink);
    return 0;
}
