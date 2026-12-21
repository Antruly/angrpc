// End-to-end gRPC over HTTP/2 tests over the transport-neutral adapter
// (libanhttp2) using an in-memory wire pump. A separate POSIX socket server
// harness in tests/h2/h2_server.cpp is checked against curl (nghttp2).

#include "angrpc.h"
#include "angrpc_h2.h"
#include "angrpc_transport.h"

#include <cstdint>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, what)                                                    \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_failures++;                                                    \
            std::fprintf(stderr, "FAIL: %s (line %d)\n", (what), __LINE__);  \
        }                                                                    \
    } while (0)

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

static bool meta_get(const std::string &meta, const std::string &name,
                     std::string *value) {
    size_t pos = 0;
    while (pos + 4 <= meta.size()) {
        uint32_t nl = 0;
        std::memcpy(&nl, meta.data() + pos, 4);
        pos += 4;
        if (nl > meta.size() - pos) return false;
        std::string n = meta.substr(pos, nl);
        pos += nl;
        if (pos + 4 > meta.size()) return false;
        uint32_t vl = 0;
        std::memcpy(&vl, meta.data() + pos, 4);
        pos += 4;
        if (vl > meta.size() - pos) return false;
        std::string v = meta.substr(pos, vl);
        pos += vl;
        if (n == name) {
            *value = v;
            return true;
        }
    }
    return false;
}

static std::string b64_encode(const std::string &in) {
    static const char *tab =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    while (i + 2 < in.size()) {
        uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8) |
                     (uint8_t)in[i + 2];
        out.push_back(tab[(v >> 18) & 63]);
        out.push_back(tab[(v >> 12) & 63]);
        out.push_back(tab[(v >> 6) & 63]);
        out.push_back(tab[v & 63]);
        i += 3;
    }
    if (i + 1 == in.size()) {
        uint32_t v = (uint8_t)in[i] << 16;
        out.push_back(tab[(v >> 18) & 63]);
        out.push_back(tab[(v >> 12) & 63]);
        out.push_back('=');
        out.push_back('=');
    } else if (i + 2 == in.size()) {
        uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8);
        out.push_back(tab[(v >> 18) & 63]);
        out.push_back(tab[(v >> 12) & 63]);
        out.push_back(tab[(v >> 6) & 63]);
        out.push_back('=');
    }
    return out;
}

static std::string call_event_data(int64_t call, uint64_t idx) {
    int64_t len = angrpc_call_event_len(call, idx);
    if (len <= 0) return std::string();
    std::string s((size_t)len, '\0');
    size_t n = 0;
    angrpc_call_event_data(call, idx, (uint8_t *)&s[0], (size_t)len, &n);
    s.resize(n);
    return s;
}

struct CallMsg {
    std::string data;
    bool compressed;
};

static std::vector<CallMsg> call_messages(int64_t call) {
    std::vector<CallMsg> out;
    int64_t ec = angrpc_call_event_count(call);
    for (int64_t i = 0; i < ec; i++) {
        if (angrpc_call_event_type(call, (uint64_t)i) == 3) {
            out.push_back({call_event_data(call, (uint64_t)i),
                           angrpc_call_event_compressed(call, (uint64_t)i) == 1});
        }
    }
    return out;
}

static std::vector<std::pair<int, std::string>> call_events(int64_t call) {
    std::vector<std::pair<int, std::string>> out;
    int64_t ec = angrpc_call_event_count(call);
    for (int64_t i = 0; i < ec; i++) {
        out.push_back({(int)angrpc_call_event_type(call, (uint64_t)i),
                       call_event_data(call, (uint64_t)i)});
    }
    return out;
}

static std::string status_message(int64_t call, bool *has = nullptr) {
    size_t need = 0;
    bool h = false;
    int64_t rc = angrpc_call_status_message(call, nullptr, 0, &need, &h);
    if (rc != ANGRPC_ERR_BUFFER_TOO_SMALL && rc != 0) return std::string();
    if (need == 0) {
        if (has) *has = h;
        return std::string();
    }
    std::string s(need, '\0');
    if (angrpc_call_status_message(call, (uint8_t *)&s[0], need, &need, &h) != 0)
        return std::string();
    s.resize(need);
    if (has) *has = h;
    return s;
}

static std::string status_details(int64_t call, bool *has = nullptr) {
    size_t need = 0;
    bool h = false;
    int64_t rc = angrpc_call_status_details(call, nullptr, 0, &need, &h);
    if (rc != ANGRPC_ERR_BUFFER_TOO_SMALL && rc != 0) return std::string();
    if (need == 0) {
        if (has) *has = h;
        return std::string();
    }
    std::string s(need, '\0');
    if (angrpc_call_status_details(call, (uint8_t *)&s[0], need, &need, &h) != 0)
        return std::string();
    s.resize(need);
    if (has) *has = h;
    return s;
}

static std::string status_details_message(int64_t call, bool *has = nullptr) {
    size_t need = 0;
    bool h = false;
    int64_t rc = angrpc_call_status_details_message(call, nullptr, 0, &need, &h);
    if (rc != ANGRPC_ERR_BUFFER_TOO_SMALL && rc != 0) return std::string();
    if (need == 0) {
        if (has) *has = h;
        return std::string();
    }
    std::string s(need, '\0');
    if (angrpc_call_status_details_message(call, (uint8_t *)&s[0], need, &need,
                                          &h) != 0)
        return std::string();
    s.resize(need);
    if (has) *has = h;
    return s;
}

static std::string call_trailers(int64_t call) {
    size_t need = 0;
    int64_t rc = angrpc_call_trailers(call, nullptr, 0, &need);
    if (rc != ANGRPC_ERR_BUFFER_TOO_SMALL && rc != 0) return std::string();
    if (need == 0) return std::string();
    std::string s(need, '\0');
    if (angrpc_call_trailers(call, (uint8_t *)&s[0], need, &need) != 0)
        return std::string();
    s.resize(need);
    return s;
}

static bool g_use_tls = false;

struct TlsPump {
    SSL_CTX *cctx = nullptr;
    SSL_CTX *sctx = nullptr;
    SSL *cssl = nullptr;
    SSL *sssl = nullptr;
    BIO *c_in = nullptr;
    BIO *c_out = nullptr;
    BIO *s_in = nullptr;
    BIO *s_out = nullptr;
    bool ok = false;
};

static int alpn_select_h2(SSL *, const unsigned char **out,
                          unsigned char *outlen, const unsigned char *in,
                          unsigned int inlen, void *) {
    unsigned int i = 0;
    while (i < inlen) {
        unsigned int len = in[i];
        if (i + 1 + len > inlen) break;
        if (len == 2 && in[i + 1] == 'h' && in[i + 2] == '2') {
            *out = in + i + 1;
            *outlen = 2;
            return SSL_TLSEXT_ERR_OK;
        }
        i += 1 + len;
    }
    return SSL_TLSEXT_ERR_NOACK;
}

static bool tls_flush(BIO *from_out, BIO *to_in) {
    char buf[16384];
    for (;;) {
        int n = BIO_read(from_out, buf, (int)sizeof buf);
        if (n <= 0) break;
        if (BIO_write(to_in, buf, n) != n) return false;
    }
    return true;
}

static void tls_pump_free(TlsPump *p) {
    if (!p) return;
    if (p->cssl) SSL_free(p->cssl);
    if (p->sssl) SSL_free(p->sssl);
    if (p->cctx) SSL_CTX_free(p->cctx);
    if (p->sctx) SSL_CTX_free(p->sctx);
    delete p;
}

static TlsPump *tls_pump_new() {
    TlsPump *p = new TlsPump();
    p->cctx = SSL_CTX_new(TLS_client_method());
    p->sctx = SSL_CTX_new(TLS_server_method());
    if (!p->cctx || !p->sctx) { tls_pump_free(p); return nullptr; }
    SSL_CTX_set_min_proto_version(p->cctx, TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(p->cctx, TLS1_3_VERSION);
    SSL_CTX_set_min_proto_version(p->sctx, TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(p->sctx, TLS1_3_VERSION);
    if (SSL_CTX_use_certificate_file(p->sctx, "tests/h2/tls_cert.pem",
                                     SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(p->sctx, "tests/h2/tls_key.pem",
                                    SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_check_private_key(p->sctx) != 1) {
        tls_pump_free(p);
        return nullptr;
    }
    if (SSL_CTX_load_verify_locations(p->cctx, "tests/h2/tls_cert.pem",
                                      nullptr) != 1) {
        tls_pump_free(p);
        return nullptr;
    }
    SSL_CTX_set_verify(p->cctx, SSL_VERIFY_PEER, nullptr);
    SSL_CTX_set_alpn_select_cb(p->sctx, alpn_select_h2, nullptr);
    static const unsigned char alpn[] = {2, 'h', '2'};
    SSL_CTX_set_alpn_protos(p->cctx, alpn, sizeof alpn);
    p->cssl = SSL_new(p->cctx);
    p->sssl = SSL_new(p->sctx);
    if (!p->cssl || !p->sssl) { tls_pump_free(p); return nullptr; }
    SSL_set1_host(p->cssl, "localhost");
    p->c_in = BIO_new(BIO_s_mem());
    p->c_out = BIO_new(BIO_s_mem());
    p->s_in = BIO_new(BIO_s_mem());
    p->s_out = BIO_new(BIO_s_mem());
    if (!p->c_in || !p->c_out || !p->s_in || !p->s_out) {
        tls_pump_free(p);
        return nullptr;
    }
    SSL_set_bio(p->cssl, p->c_in, p->c_out);
    SSL_set_bio(p->sssl, p->s_in, p->s_out);
    SSL_set_connect_state(p->cssl);
    SSL_set_accept_state(p->sssl);
    for (int i = 0; i < 64; i++) {
        int r1 = SSL_do_handshake(p->cssl);
        int e1 = r1 <= 0 ? SSL_get_error(p->cssl, r1) : SSL_ERROR_NONE;
        if (!tls_flush(p->c_out, p->s_in)) { tls_pump_free(p); return nullptr; }
        int r2 = SSL_do_handshake(p->sssl);
        int e2 = r2 <= 0 ? SSL_get_error(p->sssl, r2) : SSL_ERROR_NONE;
        if (!tls_flush(p->s_out, p->c_in)) { tls_pump_free(p); return nullptr; }
        if (r1 == 1 && r2 == 1) break;
        if ((r1 <= 0 && e1 != SSL_ERROR_WANT_READ && e1 != SSL_ERROR_WANT_WRITE) ||
            (r2 <= 0 && e2 != SSL_ERROR_WANT_READ && e2 != SSL_ERROR_WANT_WRITE)) {
            tls_pump_free(p);
            return nullptr;
        }
    }
    if (!SSL_is_init_finished(p->cssl) || !SSL_is_init_finished(p->sssl) ||
        SSL_get_verify_result(p->cssl) != X509_V_OK ||
        SSL_version(p->cssl) != TLS1_3_VERSION) {
        tls_pump_free(p);
        return nullptr;
    }
    const unsigned char *sel = nullptr;
    unsigned int sellen = 0;
    SSL_get0_alpn_selected(p->cssl, &sel, &sellen);
    if (!(sellen == 2 && sel && sel[0] == 'h' && sel[1] == '2')) {
        tls_pump_free(p);
        return nullptr;
    }
    p->ok = true;
    return p;
}

static bool tls_transfer(TlsPump *p, bool c2s, const std::vector<uint8_t> &plain,
                         std::vector<uint8_t> *out) {
    out->clear();
    if (plain.empty()) return true;
    SSL *from = c2s ? p->cssl : p->sssl;
    SSL *to = c2s ? p->sssl : p->cssl;
    BIO *from_out = c2s ? p->c_out : p->s_out;
    BIO *from_in = c2s ? p->c_in : p->s_in;
    BIO *to_in = c2s ? p->s_in : p->c_in;
    (void)from_in;
    size_t off = 0;
    while (off < plain.size()) {
        int w = SSL_write(from, plain.data() + off, (int)(plain.size() - off));
        if (w <= 0) {
            int e = SSL_get_error(from, w);
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) continue;
            return false;
        }
        off += (size_t)w;
        if (!tls_flush(from_out, to_in)) return false;
    }
    for (int guard = 0; guard < 1024 && out->size() < plain.size(); guard++) {
        uint8_t buf[16384];
        int r = SSL_read(to, buf, (int)sizeof buf);
        if (r > 0) {
            out->insert(out->end(), buf, buf + r);
            continue;
        }
        int e = SSL_get_error(to, r);
        if (e == SSL_ERROR_WANT_READ) {
            if (!tls_flush(from_out, to_in)) return false;
            if (BIO_ctrl_pending(to_in) == 0) break;
            continue;
        }
        return false;
    }
    return out->size() == plain.size() && memcmp(out->data(), plain.data(), plain.size()) == 0;
}

struct Endpoints {
    angrpc_transport *client_tp = nullptr;
    angrpc_transport *server_tp = nullptr;
    angrpc_grpc_client client = 0;
    angrpc_grpc_server server = 0;
    TlsPump *tls = nullptr;
    bool ok = false;
};

static Endpoints make_endpoints(uint64_t window = 0, uint64_t frame = 0,
                                uint64_t streams = 0) {
    Endpoints e;
    angrpc_transport_options opt{};
    opt.initial_window_size = window;
    opt.max_frame_size = frame;
    opt.max_concurrent_streams = streams;
    CHECK(angrpc_transport_anhttp2_create(0, &opt, &e.client_tp) == 0,
          "create client transport");
    CHECK(angrpc_transport_anhttp2_create(1, &opt, &e.server_tp) == 0,
          "create server transport");
    e.client = angrpc_grpc_client_new(e.client_tp);
    e.server = angrpc_grpc_server_new(e.server_tp);
    CHECK(e.client != 0 && e.server != 0, "create endpoints");
    const std::string m1 = "/benchmark.BenchmarkService/GetSum";
    const std::string m2 = "/benchmark.BenchmarkService/StreamSum";
    const std::string m3 = "/benchmark.BenchmarkService/CollectSum";
    const std::string m4 = "/benchmark.BenchmarkService/EchoSum";
    CHECK(angrpc_grpc_server_set_method_type(e.server, m1.c_str(), m1.size(), 0) == 0,
          "method type GetSum");
    CHECK(angrpc_grpc_server_set_method_type(e.server, m2.c_str(), m2.size(), 1) == 0,
          "method type StreamSum");
    CHECK(angrpc_grpc_server_set_method_type(e.server, m3.c_str(), m3.size(), 2) == 0,
          "method type CollectSum");
    CHECK(angrpc_grpc_server_set_method_type(e.server, m4.c_str(), m4.size(), 3) == 0,
          "method type EchoSum");
    CHECK(angrpc_grpc_client_start(e.client) == 0, "client start");
    CHECK(angrpc_grpc_server_start(e.server) == 0, "server start");
    if (g_use_tls) {
        e.tls = tls_pump_new();
        CHECK(e.tls != nullptr && e.tls->ok, "TLS 1.3 handshake + ALPN h2 + cert verify");
    }
    e.ok = true;
    return e;
}

static void destroy_endpoints(Endpoints *e) {
    if (e->client) angrpc_grpc_client_free(e->client);
    if (e->server) angrpc_grpc_server_free(e->server);
    if (e->client_tp) angrpc_transport_free(e->client_tp);
    if (e->server_tp) angrpc_transport_free(e->server_tp);
    if (e->tls) tls_pump_free(e->tls);
    e->client = 0;
    e->server = 0;
    e->client_tp = nullptr;
    e->server_tp = nullptr;
    e->tls = nullptr;
}

static int drain_all_client(Endpoints &e, std::vector<uint8_t> *out) {
    out->clear();
    for (;;) {
        size_t need = 0;
        int rc = angrpc_grpc_client_drain(e.client, nullptr, 0, &need);
        if (rc != 0 || need == 0) break;
        std::vector<uint8_t> tmp(need);
        size_t got = 0;
        rc = angrpc_grpc_client_drain(e.client, tmp.data(), tmp.size(), &got);
        if (rc != 0 || got == 0) break;
        out->insert(out->end(), tmp.begin(), tmp.begin() + got);
        if (got < need) break;
    }
    return 0;
}

static int drain_all_server(Endpoints &e, std::vector<uint8_t> *out) {
    out->clear();
    for (;;) {
        size_t need = 0;
        int rc = angrpc_grpc_server_drain(e.server, nullptr, 0, &need);
        if (rc != 0 || need == 0) break;
        std::vector<uint8_t> tmp(need);
        size_t got = 0;
        rc = angrpc_grpc_server_drain(e.server, tmp.data(), tmp.size(), &got);
        if (rc != 0 || got == 0) break;
        out->insert(out->end(), tmp.begin(), tmp.begin() + got);
        if (got < need) break;
    }
    return 0;
}

static bool exchange_once(Endpoints &e, uint8_t *buf) {
    bool moved = false;
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> wire;
    drain_all_client(e, &bytes);
    if (!bytes.empty() && e.tls) {
        CHECK(tls_transfer(e.tls, true, bytes, &wire), "TLS client->server records");
        bytes.swap(wire);
    }
    size_t pos = 0;
    while (pos < bytes.size()) {
        size_t take = std::min<size_t>(16384, bytes.size() - pos);
        size_t consumed = 0;
        angrpc_grpc_server_feed(e.server, bytes.data() + pos, take, &consumed);
        pos += consumed ? consumed : take;
        moved = true;
    }
    drain_all_server(e, &bytes);
    if (!bytes.empty() && e.tls) {
        CHECK(tls_transfer(e.tls, false, bytes, &wire), "TLS server->client records");
        bytes.swap(wire);
    }
    pos = 0;
    while (pos < bytes.size()) {
        size_t take = std::min<size_t>(16384, bytes.size() - pos);
        size_t consumed = 0;
        angrpc_grpc_client_feed(e.client, bytes.data() + pos, take, &consumed);
        pos += consumed ? consumed : take;
        moved = true;
    }
    (void)buf;
    return moved;
}

static bool pump_until(Endpoints &e, const std::function<bool()> &pred,
                       int max_rounds = 4000) {
    uint8_t buf[1];
    int idle = 0;
    for (int i = 0; i < max_rounds; i++) {
        if (pred()) return true;
        bool moved = exchange_once(e, buf);
        if (!moved) {
            idle++;
            if (idle > 2) return pred();
        } else {
            idle = 0;
        }
    }
    return pred();
}

static void pump_quiesce(Endpoints &e, int max_rounds = 200) {
    uint8_t buf[1];
    int idle = 0;
    for (int i = 0; i < max_rounds; i++) {
        bool moved = exchange_once(e, buf);
        if (!moved) {
            if (++idle > 1) break;
        } else {
            idle = 0;
        }
    }
}

static bool get_server_call(angrpc_grpc_server s, uint64_t sid, int64_t *out) {
    return angrpc_grpc_server_get_call(s, sid, out) == 0 && *out > 0;
}

static std::vector<int> drain_server_event_kinds(angrpc_grpc_server s,
                                                 uint64_t filter_stream = 0,
                                                 uint64_t *last_err = nullptr,
                                                 uint64_t *last_stream = nullptr) {
    std::vector<int> kinds;
    angrpc_grpc_server_event ev;
    while (angrpc_grpc_server_next_event(s, &ev) > 0) {
        if (filter_stream && ev.stream_id != filter_stream) continue;
        kinds.push_back((int)ev.kind);
        if (last_err) *last_err = ev.error_code;
        if (last_stream) *last_stream = ev.stream_id;
    }
    return kinds;
}

static void test_unary_metadata_compression() {
    Endpoints e = make_endpoints();
    pump_quiesce(e);
    const std::string path = "/benchmark.BenchmarkService/GetSum";
    std::string req_meta = pack_meta({{"x-req", "hello"},
                                      {"x-req-bin-bin", "AQID"}});
    uint64_t sid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, (const uint8_t *)req_meta.data(),
                                       req_meta.size(), 0, 0, 0, 0, &sid) == 0,
          "open unary call");
    CHECK(sid == 1, "first client stream id 1");
    const std::string req_msg("\x08\x03\x10\x04", 4);
    CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                          (const uint8_t *)req_msg.data(),
                                          req_msg.size()) == 0, "client send");
    CHECK(angrpc_grpc_client_close_send(e.client, sid) == 0, "client close_send");
    bool reached = pump_until(e, [&]() {
        int64_t sc = 0;
        if (!get_server_call(e.server, sid, &sc)) return false;
        return angrpc_call_state(sc) == 2 && angrpc_call_message_count(sc) >= 1;
    });
    CHECK(reached, "server received unary request");
    int64_t sc = 0;
    CHECK(get_server_call(e.server, sid, &sc), "get server call");
    auto smsgs = call_messages(sc);
    CHECK(smsgs.size() == 1 && smsgs[0].data == req_msg && !smsgs[0].compressed,
          "server message payload");
    auto sevents = call_events(sc);
    CHECK(!sevents.empty() && sevents[0].first == 1, "server request_headers event");
    std::string hv;
    CHECK(meta_get(sevents[0].second, "x-req", &hv) && hv == "hello",
          "server received x-req metadata");
    CHECK(meta_get(sevents[0].second, "x-req-bin-bin", &hv) && hv == "AQID",
          "server received binary metadata");
    CHECK(meta_get(sevents[0].second, "content-type", &hv) &&
              hv.find("application/grpc") == 0, "server content-type metadata");
    auto skinds = drain_server_event_kinds(e.server, sid);
    bool saw_new = false, saw_data = false, saw_end = false;
    for (int k : skinds) {
        if (k == ANGRPC_GRPC_SERVER_EV_NEW_CALL) saw_new = true;
        if (k == ANGRPC_GRPC_SERVER_EV_DATA) saw_data = true;
        if (k == ANGRPC_GRPC_SERVER_EV_REQUEST_END) saw_end = true;
    }
    CHECK(saw_new && saw_data && saw_end, "server event sequence NEW/DATA/END");

    std::string resp_meta = pack_meta({{"x-resp", "world"}});
    CHECK(angrpc_grpc_server_send_response_headers(
              e.server, sid, ANGRPC_ENCODING_GZIP,
              (const uint8_t *)resp_meta.data(), resp_meta.size()) == 0,
          "server response headers");
    const std::string rep_msg("\x08\x07", 2);
    CHECK(angrpc_grpc_server_send_message(e.server, sid,
                                          (const uint8_t *)rep_msg.data(),
                                          rep_msg.size(),
                                          ANGRPC_ENCODING_GZIP) == 0,
          "server gzip response message");
    std::string trailers = pack_meta({{"grpc-status", "0"},
                                      {"grpc-message", "ok"},
                                      {"x-tail", "done"}});
    CHECK(angrpc_grpc_server_send_trailers(
              e.server, sid, (const uint8_t *)trailers.data(), trailers.size()) == 0,
          "server trailers");
    bool done = pump_until(e, [&]() {
        int64_t cc = 0;
        return angrpc_grpc_client_get_call(e.client, sid, &cc) == 0 &&
               angrpc_call_state(cc) == 4;
    });
    CHECK(done, "client unary completed");
    int64_t cc = 0;
    CHECK(angrpc_grpc_client_get_call(e.client, sid, &cc) == 0, "get client call");
    CHECK(angrpc_call_status_code(cc) == 0, "client status 0");
    auto cmsgs = call_messages(cc);
    CHECK(cmsgs.size() == 1 && cmsgs[0].data == rep_msg && cmsgs[0].compressed,
          "client gzip response message decoded");
    auto cevents = call_events(cc);
    bool saw_resp_hdr = false, saw_trailers = false, saw_status = false;
    std::string hdr_meta;
    for (auto &ev : cevents) {
        if (ev.first == 2) {
            saw_resp_hdr = true;
            hdr_meta = ev.second;
        }
        if (ev.first == 4) saw_trailers = true;
        if (ev.first == 5) saw_status = true;
    }
    CHECK(saw_resp_hdr && saw_trailers && saw_status, "client event sequence");
    CHECK(meta_get(hdr_meta, "x-resp", &hv) && hv == "world",
          "client saw x-resp header");
    CHECK(meta_get(hdr_meta, "grpc-encoding", &hv) && hv == "gzip",
          "client saw grpc-encoding gzip");
    std::string trflat = call_trailers(cc);
    CHECK(meta_get(trflat, "x-tail", &hv) && hv == "done",
          "client trailers metadata x-tail");
    CHECK(angrpc_call_http_status(cc) == 200, "client http status 200");
    CHECK(angrpc_grpc_client_stream_count(e.client) == 1, "client stream count");
    destroy_endpoints(&e);
}

static void test_trailers_only_error_details() {
    Endpoints e = make_endpoints();
    pump_quiesce(e);
    const std::string path = "/benchmark.BenchmarkService/GetSum";
    uint64_t sid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, nullptr, 0, 0, 0, 0, 0,
                                       &sid) == 0, "open trailers-only call");
    const std::string req_msg("\x08\x01\x10\x02", 4);
    CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                          (const uint8_t *)req_msg.data(),
                                          req_msg.size()) == 0, "send");
    CHECK(angrpc_grpc_client_close_send(e.client, sid) == 0, "close_send");
    CHECK(pump_until(e, [&]() {
              int64_t sc = 0;
              return get_server_call(e.server, sid, &sc) &&
                     angrpc_call_state(sc) == 2;
          }), "server received");
    std::string det("\x08\x05\x12\x07missing", 11);
    std::string meta = pack_meta({
        {"grpc-status", "5"},
        {"grpc-message", "not%20found"},
        {"grpc-status-details-bin", b64_encode(det)},
    });
    CHECK(angrpc_grpc_server_send_trailers_only(
              e.server, sid, (const uint8_t *)meta.data(), meta.size()) == 0,
          "server trailers-only");
    CHECK(pump_until(e, [&]() {
              int64_t cc = 0;
              return angrpc_grpc_client_get_call(e.client, sid, &cc) == 0 &&
                     angrpc_call_state(cc) == 4;
          }), "client finished trailers-only");
    int64_t cc = 0;
    angrpc_grpc_client_get_call(e.client, sid, &cc);
    CHECK(angrpc_call_status_code(cc) == 5, "trailers-only status 5");
    CHECK(status_message(cc) == "not found", "trailers-only message unescaped");
    bool has = false;
    CHECK(status_details(cc, &has) == det && has, "trailers-only details bytes");
    CHECK(status_details_message(cc, &has) == "missing" && has,
          "trailers-only details message");
    int64_t dcode = -1;
    CHECK(angrpc_call_status_details_code(cc, &dcode, &has) == 0 && has &&
              dcode == 5, "trailers-only details code");
    CHECK(call_messages(cc).empty(), "trailers-only no data messages");
    destroy_endpoints(&e);
}

static void test_client_and_server_streaming() {
    Endpoints e = make_endpoints();
    pump_quiesce(e);
    // Client-streaming CollectSum.
    const std::string path = "/benchmark.BenchmarkService/CollectSum";
    uint64_t sid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, nullptr, 0, 2, 0, 0, 0,
                                       &sid) == 0, "open client-stream call");
    std::vector<std::string> reqs = {"\x08\x01", "\x08\x02", "\x08\x03"};
    for (auto &m : reqs) {
        CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                              (const uint8_t *)m.data(), m.size()) == 0,
              "client-stream send");
    }
    CHECK(angrpc_grpc_client_close_send(e.client, sid) == 0, "client-stream close");
    CHECK(pump_until(e, [&]() {
              int64_t sc = 0;
              return get_server_call(e.server, sid, &sc) &&
                     angrpc_call_state(sc) == 2 &&
                     angrpc_call_message_count(sc) == 3;
          }), "server got 3 client-stream messages");
    int64_t sc = 0;
    get_server_call(e.server, sid, &sc);
    auto smsgs = call_messages(sc);
    CHECK(smsgs.size() == 3 && smsgs[0].data == reqs[0] &&
              smsgs[1].data == reqs[1] && smsgs[2].data == reqs[2],
          "client-stream messages match");
    std::string trailers = pack_meta({{"grpc-status", "0"}});
    CHECK(angrpc_grpc_server_send_response_headers(
              e.server, sid, 0, nullptr, 0) == 0, "cs response headers");
    const std::string rep("\x08\x06", 2);
    CHECK(angrpc_grpc_server_send_message(e.server, sid,
                                          (const uint8_t *)rep.data(), rep.size(), 0) == 0,
          "cs response message");
    CHECK(angrpc_grpc_server_send_trailers(
              e.server, sid, (const uint8_t *)trailers.data(), trailers.size()) == 0,
          "cs trailers");
    CHECK(pump_until(e, [&]() {
              int64_t cc = 0;
              return angrpc_grpc_client_get_call(e.client, sid, &cc) == 0 &&
                     angrpc_call_state(cc) == 4;
          }), "cs client done");
    int64_t cc = 0;
    angrpc_grpc_client_get_call(e.client, sid, &cc);
    CHECK(angrpc_call_status_code(cc) == 0, "cs status");
    auto cmsgs = call_messages(cc);
    CHECK(cmsgs.size() == 1 && cmsgs[0].data == rep, "cs response payload");

    // Server-streaming StreamSum.
    const std::string spath = "/benchmark.BenchmarkService/StreamSum";
    uint64_t ssid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, spath.c_str(), spath.size(),
                                       "localhost", 9, nullptr, 0, 1, 0, 0, 0,
                                       &ssid) == 0, "open server-stream call");
    CHECK(angrpc_grpc_client_send_message(e.client, ssid,
                                          (const uint8_t *)"\x08\x01", 2) == 0,
          "ss request send");
    CHECK(angrpc_grpc_client_close_send(e.client, ssid) == 0, "ss close");
    CHECK(pump_until(e, [&]() {
              int64_t s = 0;
              return get_server_call(e.server, ssid, &s) &&
                     angrpc_call_state(s) == 2;
          }), "ss server got request");
    int64_t ssc = 0;
    get_server_call(e.server, ssid, &ssc);
    CHECK(angrpc_grpc_server_send_response_headers(e.server, ssid, 0, nullptr, 0) == 0,
          "ss response headers");
    for (int i = 1; i <= 3; i++) {
        uint8_t m[2] = {0x08, (uint8_t)i};
        CHECK(angrpc_grpc_server_send_message(e.server, ssid, m, 2, 0) == 0,
              "ss response message");
    }
    CHECK(angrpc_grpc_server_send_trailers(
              e.server, ssid, (const uint8_t *)trailers.data(), trailers.size()) == 0,
          "ss trailers");
    CHECK(pump_until(e, [&]() {
              int64_t c = 0;
              return angrpc_grpc_client_get_call(e.client, ssid, &c) == 0 &&
                     angrpc_call_state(c) == 4;
          }), "ss client done");
    int64_t scc = 0;
    angrpc_grpc_client_get_call(e.client, ssid, &scc);
    auto ssmsgs = call_messages(scc);
    CHECK(ssmsgs.size() == 3 && ssmsgs[0].data == "\x08\x01" &&
              ssmsgs[1].data == "\x08\x02" && ssmsgs[2].data == "\x08\x03",
          "server-stream 3 messages");
    CHECK(angrpc_call_status_code(scc) == 0, "ss status 0");
    destroy_endpoints(&e);
}

static void test_bidi_interleaving() {
    Endpoints e = make_endpoints();
    pump_quiesce(e);
    const std::string path = "/benchmark.BenchmarkService/EchoSum";
    uint64_t sid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, nullptr, 0, 3, 0, 0, 0,
                                       &sid) == 0, "open bidi call");
    const std::string a("\x08\x0a", 2);
    const std::string b("\x08\x14", 2);
    const std::string c("\x08\x1e", 2);
    const std::string d("\x08\x28", 2);
    CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                          (const uint8_t *)a.data(), a.size()) == 0,
          "bidi send A");
    CHECK(pump_until(e, [&]() {
              int64_t s = 0;
              return get_server_call(e.server, sid, &s) &&
                     angrpc_call_message_count(s) == 1;
          }), "bidi server got A");
    int64_t sc = 0;
    get_server_call(e.server, sid, &sc);
    // Server starts response headers and sends B before request half-close.
    CHECK(angrpc_grpc_server_send_response_headers(e.server, sid, 0, nullptr, 0) == 0,
          "bidi response headers before request end");
    CHECK(angrpc_grpc_server_send_message(e.server, sid,
                                          (const uint8_t *)b.data(), b.size(), 0) == 0,
          "bidi server send B");
    CHECK(pump_until(e, [&]() {
              int64_t cc = 0;
              return angrpc_grpc_client_get_call(e.client, sid, &cc) == 0 &&
                     angrpc_call_state(cc) == 3 &&
                     angrpc_call_message_count(cc) == 1;
          }), "bidi client got B while request open");
    int64_t cc = 0;
    angrpc_grpc_client_get_call(e.client, sid, &cc);
    CHECK(angrpc_call_state(cc) == 3, "client still active after response headers");
    CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                          (const uint8_t *)c.data(), c.size()) == 0,
          "bidi client send C after response headers");
    CHECK(angrpc_grpc_client_close_send(e.client, sid) == 0, "bidi client half-close");
    CHECK(pump_until(e, [&]() {
              int64_t s2 = 0;
              return get_server_call(e.server, sid, &s2) &&
                     angrpc_call_message_count(s2) == 2;
          }), "bidi server got C and end");
    CHECK(angrpc_grpc_server_send_message(e.server, sid,
                                          (const uint8_t *)d.data(), d.size(), 0) == 0,
          "bidi server send D");
    std::string trailers = pack_meta({{"grpc-status", "0"}});
    CHECK(angrpc_grpc_server_send_trailers(
              e.server, sid, (const uint8_t *)trailers.data(), trailers.size()) == 0,
          "bidi server trailers");
    CHECK(pump_until(e, [&]() {
              int64_t c2 = 0;
              return angrpc_grpc_client_get_call(e.client, sid, &c2) == 0 &&
                     angrpc_call_state(c2) == 4;
          }), "bidi client done");
    angrpc_grpc_client_get_call(e.client, sid, &cc);
    auto cmsgs = call_messages(cc);
    CHECK(cmsgs.size() == 2 && cmsgs[0].data == b && cmsgs[1].data == d,
          "bidi client got B and D");
    get_server_call(e.server, sid, &sc);
    auto smsgs = call_messages(sc);
    CHECK(smsgs.size() == 2 && smsgs[0].data == a && smsgs[1].data == c,
          "bidi server got A and C");
    CHECK(angrpc_call_status_code(cc) == 0, "bidi status 0");
    CHECK(angrpc_call_state(sc) == 4, "bidi server done after trailers");
    destroy_endpoints(&e);
}

static void test_request_gzip_response_deflate() {
    Endpoints e = make_endpoints();
    pump_quiesce(e);
    const std::string path = "/benchmark.BenchmarkService/GetSum";
    uint64_t sid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, nullptr, 0, 0,
                                       ANGRPC_ENCODING_GZIP, 0, 0, &sid) == 0,
          "open gzip request call");
    std::string msg;
    for (int i = 0; i < 200; i++) msg.push_back((char)(i * 3));
    CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                          (const uint8_t *)msg.data(), msg.size()) == 0,
          "send gzip request");
    CHECK(angrpc_grpc_client_close_send(e.client, sid) == 0, "close gzip request");
    CHECK(pump_until(e, [&]() {
              int64_t s = 0;
              return get_server_call(e.server, sid, &s) &&
                     angrpc_call_state(s) == 2 && angrpc_call_message_count(s) == 1;
          }), "server got gzip request");
    int64_t sc = 0;
    get_server_call(e.server, sid, &sc);
    auto smsgs = call_messages(sc);
    CHECK(smsgs.size() == 1 && smsgs[0].data == msg && smsgs[0].compressed,
          "server decompressed gzip request");
    auto sev = call_events(sc);
    std::string hv;
    CHECK(!sev.empty() && meta_get(sev[0].second, "grpc-encoding", &hv) &&
              hv == "gzip", "server saw request grpc-encoding gzip");
    std::string rep = msg;
    rep += "resp";
    CHECK(angrpc_grpc_server_send_response_headers(
              e.server, sid, ANGRPC_ENCODING_DEFLATE, nullptr, 0) == 0,
          "deflate response headers");
    CHECK(angrpc_grpc_server_send_message(e.server, sid,
                                          (const uint8_t *)rep.data(), rep.size(),
                                          ANGRPC_ENCODING_DEFLATE) == 0,
          "deflate response message");
    std::string trailers = pack_meta({{"grpc-status", "0"}});
    CHECK(angrpc_grpc_server_send_trailers(
              e.server, sid, (const uint8_t *)trailers.data(), trailers.size()) == 0,
          "deflate trailers");
    CHECK(pump_until(e, [&]() {
              int64_t c = 0;
              return angrpc_grpc_client_get_call(e.client, sid, &c) == 0 &&
                     angrpc_call_state(c) == 4;
          }), "client deflate response done");
    int64_t cc = 0;
    angrpc_grpc_client_get_call(e.client, sid, &cc);
    auto cmsgs = call_messages(cc);
    CHECK(cmsgs.size() == 1 && cmsgs[0].data == rep && cmsgs[0].compressed,
          "client decompressed deflate response");
    auto cev = call_events(cc);
    bool saw_deflate = false;
    for (auto &ev : cev) {
        if (ev.first == 2 && meta_get(ev.second, "grpc-encoding", &hv) &&
            hv == "deflate")
            saw_deflate = true;
    }
    CHECK(saw_deflate, "client saw response grpc-encoding deflate");
    CHECK(angrpc_call_status_code(cc) == 0, "gzip/deflate status 0");
    destroy_endpoints(&e);
}

static void test_deadline_and_cancel() {
    Endpoints e = make_endpoints();
    pump_quiesce(e);
    const std::string path = "/benchmark.BenchmarkService/EchoSum";
    // Deadline expiry with RST_STREAM(CANCEL) propagation to server.
    uint64_t sid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, nullptr, 0, 3, 0,
                                       1000000, 0, &sid) == 0,
          "open deadline call");
    CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                          (const uint8_t *)"\x08\x01", 2) == 0,
          "send deadline call");
    uint64_t expired = 99;
    CHECK(angrpc_grpc_client_check_deadlines(e.client, 500000, &expired) == 0 &&
              expired == 0, "deadline not yet expired");
    CHECK(angrpc_grpc_client_check_deadlines(e.client, 1000000, &expired) == 0 &&
              expired == 1, "deadline expired count 1");
    int64_t cc = 0;
    angrpc_grpc_client_get_call(e.client, sid, &cc);
    CHECK(angrpc_call_failed(cc) == 4 && angrpc_call_status_code(cc) == 4,
          "client deadline status 4");
    CHECK(status_message(cc) == "deadline exceeded",
          "client deadline message");
    CHECK(pump_until(e, [&]() {
              int64_t s = 0;
              return get_server_call(e.server, sid, &s) &&
                     angrpc_call_failed(s) == 1;
          }), "server saw RST_STREAM for deadline");
    int64_t sc = 0;
    get_server_call(e.server, sid, &sc);
    CHECK(angrpc_call_status_code(sc) == 1, "server call cancelled status 1");
    uint64_t last_err = 0, last_stream = 0;
    auto kinds = drain_server_event_kinds(e.server, sid, &last_err, &last_stream);
    bool saw_reset = false;
    for (int k : kinds)
        if (k == ANGRPC_GRPC_SERVER_EV_RESET) saw_reset = true;
    CHECK(saw_reset && last_err == 8 && last_stream == sid,
          "server RESET event CANCEL code 8");

    // Explicit client cancel.
    uint64_t sid2 = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, nullptr, 0, 3, 0, 0, 0,
                                       &sid2) == 0, "open cancel call");
    CHECK(angrpc_grpc_client_send_message(e.client, sid2,
                                          (const uint8_t *)"\x08\x02", 2) == 0,
          "send cancel call");
    CHECK(pump_until(e, [&]() {
              int64_t s = 0;
              return get_server_call(e.server, sid2, &s) &&
                     angrpc_call_message_count(s) == 1;
          }), "server got cancel call message");
    CHECK(angrpc_grpc_client_cancel(e.client, sid2) == 0, "client cancel");
    int64_t cc2 = 0;
    angrpc_grpc_client_get_call(e.client, sid2, &cc2);
    CHECK(angrpc_call_failed(cc2) == 1 && angrpc_call_status_code(cc2) == 1,
          "client cancel status 1");
    CHECK(angrpc_call_take_rst(cc2) == 0, "cancel rst already consumed");
    CHECK(pump_until(e, [&]() {
              int64_t s = 0;
              return get_server_call(e.server, sid2, &s) &&
                     angrpc_call_failed(s) == 1;
          }), "server saw explicit cancel RST");
    destroy_endpoints(&e);
}

static void test_large_message_flow_control() {
    Endpoints e = make_endpoints(32768, 16384, 64);
    pump_quiesce(e);
    const std::string path = "/benchmark.BenchmarkService/GetSum";
    uint64_t sid = 0;
    CHECK(angrpc_grpc_client_open_call(e.client, path.c_str(), path.size(),
                                       "localhost", 9, nullptr, 0, 0, 0, 0, 0,
                                       &sid) == 0, "open large call");
    std::string big;
    big.resize(300000);
    for (size_t i = 0; i < big.size(); i++) big[i] = (char)((i * 31) & 0xff);
    CHECK(angrpc_grpc_client_send_message(e.client, sid,
                                          (const uint8_t *)big.data(), big.size()) == 0,
          "send 300 KiB message");
    CHECK(angrpc_grpc_client_close_send(e.client, sid) == 0, "close large send");
    CHECK(pump_until(e, [&]() {
              int64_t s = 0;
              return get_server_call(e.server, sid, &s) &&
                     angrpc_call_state(s) == 2 && angrpc_call_message_count(s) == 1;
          }, 20000), "server received 300 KiB message over flow control");
    int64_t sc = 0;
    get_server_call(e.server, sid, &sc);
    auto smsgs = call_messages(sc);
    CHECK(smsgs.size() == 1 && smsgs[0].data == big, "large payload intact server");
    CHECK(angrpc_grpc_server_send_response_headers(e.server, sid, 0, nullptr, 0) == 0,
          "large response headers");
    CHECK(angrpc_grpc_server_send_message(e.server, sid,
                                          (const uint8_t *)big.data(), big.size(), 0) == 0,
          "send 300 KiB response");
    std::string trailers = pack_meta({{"grpc-status", "0"}});
    CHECK(angrpc_grpc_server_send_trailers(
              e.server, sid, (const uint8_t *)trailers.data(), trailers.size()) == 0,
          "large trailers");
    CHECK(pump_until(e, [&]() {
              int64_t c = 0;
              return angrpc_grpc_client_get_call(e.client, sid, &c) == 0 &&
                     angrpc_call_state(c) == 4;
          }, 20000), "client received 300 KiB response over flow control");
    int64_t cc = 0;
    angrpc_grpc_client_get_call(e.client, sid, &cc);
    auto cmsgs = call_messages(cc);
    CHECK(cmsgs.size() == 1 && cmsgs[0].data == big, "large payload intact client");
    CHECK(angrpc_call_status_code(cc) == 0, "large status 0");
    destroy_endpoints(&e);
}

static void test_multiplexing_and_ping_fixed() {
    // Re-run multiplexing with explicit response headers per stream.
    Endpoints e = make_endpoints(65535, 16384, 32);
    pump_quiesce(e);
    const std::string path = "/benchmark.BenchmarkService/GetSum";
    const int N = 8;
    uint64_t sids[N];
    std::string msgs[N];
    for (int i = 0; i < N; i++) {
        std::string meta = pack_meta({{"x-id", std::to_string(i + 1)}});
        CHECK(angrpc_grpc_client_open_call(
                  e.client, path.c_str(), path.size(), "localhost", 9,
                  (const uint8_t *)meta.data(), meta.size(), 0, 0, 0, 0,
                  &sids[i]) == 0, "multiplex open");
        msgs[i] = std::string("\x08", 1) + std::string(1, (char)(i + 1));
        CHECK(angrpc_grpc_client_send_message(
                  e.client, sids[i], (const uint8_t *)msgs[i].data(),
                  msgs[i].size()) == 0, "multiplex send");
        CHECK(angrpc_grpc_client_close_send(e.client, sids[i]) == 0,
              "multiplex close");
    }
    CHECK(angrpc_grpc_client_stream_count(e.client) == (uint64_t)N,
          "multiplex stream count");
    CHECK(pump_until(e, [&]() {
              for (int i = 0; i < N; i++) {
                  int64_t s = 0;
                  if (!get_server_call(e.server, sids[i], &s)) return false;
                  if (angrpc_call_state(s) != 2 ||
                      angrpc_call_message_count(s) != 1)
                      return false;
              }
              return true;
          }, 8000), "server received all multiplexed requests");
    for (int i = 0; i < N; i++) {
        int64_t sc = 0;
        get_server_call(e.server, sids[i], &sc);
        auto sm = call_messages(sc);
        CHECK(sm.size() == 1 && sm[0].data == msgs[i], "multiplex request payload");
        auto sev = call_events(sc);
        std::string hv;
        CHECK(!sev.empty() && meta_get(sev[0].second, "x-id", &hv) &&
                  hv == std::to_string(i + 1), "multiplex metadata isolation");
        CHECK(angrpc_grpc_server_send_response_headers(e.server, sids[i], 0,
                                                       nullptr, 0) == 0,
              "multiplex response headers");
        CHECK(angrpc_grpc_server_send_message(
                  e.server, sids[i], (const uint8_t *)msgs[i].data(),
                  msgs[i].size(), 0) == 0, "multiplex server response message");
        std::string trailers = pack_meta({{"grpc-status", "0"}});
        CHECK(angrpc_grpc_server_send_trailers(
                  e.server, sids[i], (const uint8_t *)trailers.data(),
                  trailers.size()) == 0, "multiplex trailers");
    }
    CHECK(pump_until(e, [&]() {
              for (int i = 0; i < N; i++) {
                  int64_t c = 0;
                  if (angrpc_grpc_client_get_call(e.client, sids[i], &c) != 0)
                      return false;
                  if (angrpc_call_state(c) != 4) return false;
              }
              return true;
          }, 8000), "all multiplexed clients completed");
    for (int i = 0; i < N; i++) {
        int64_t cc = 0;
        angrpc_grpc_client_get_call(e.client, sids[i], &cc);
        auto cm = call_messages(cc);
        CHECK(cm.size() == 1 && cm[0].data == msgs[i],
              "multiplex response matched stream");
        CHECK(angrpc_call_status_code(cc) == 0, "multiplex status 0");
    }
    // Keepalive PING.
    const uint64_t opaque = 0x123456789abcdef0ull;
    CHECK(angrpc_grpc_client_ping(e.client, opaque) == 0, "client ping");
    pump_quiesce(e);
    uint64_t got_opaque = 0;
    uint32_t ack = 0;
    int polled = angrpc_grpc_client_poll_ping(e.client, &got_opaque, &ack);
    CHECK(polled == 1 && got_opaque == opaque && ack == 1,
          "client received PING ACK");
    destroy_endpoints(&e);
}

int main() {
    for (int pass = 0; pass < 2; pass++) {
        g_use_tls = (pass == 1);
        test_unary_metadata_compression();
        test_trailers_only_error_details();
        test_client_and_server_streaming();
        test_bidi_interleaving();
        test_request_gzip_response_deflate();
        test_deadline_and_cancel();
        test_large_message_flow_control();
        test_multiplexing_and_ping_fixed();
    }
    std::printf("h2_e2e: %d checks, %d failures (in-memory h2c + TLS 1.3/ALPN h2 pump)\n",
                g_checks, g_failures);
    return g_failures ? 1 : 0;
}
