// gRPC-over-HTTP/2 client/server session helpers on top of angrpc_transport
// and the full angrpc C ABI call handle.

#include "angrpc_h2.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

struct MetaPair {
    std::string name;
    std::string value;
};

bool parse_meta(const uint8_t *p, size_t n, std::vector<MetaPair> *out) {
    out->clear();
    size_t pos = 0;
    while (pos < n) {
        if (pos + 4 > n) return false;
        uint32_t nl = 0;
        std::memcpy(&nl, p + pos, 4);
        pos += 4;
        if (nl > n - pos) return false;
        std::string name((const char *)p + pos, nl);
        pos += nl;
        if (pos + 4 > n) return false;
        uint32_t vl = 0;
        std::memcpy(&vl, p + pos, 4);
        pos += 4;
        if (vl > n - pos) return false;
        std::string value((const char *)p + pos, vl);
        pos += vl;
        out->push_back({std::move(name), std::move(value)});
    }
    return true;
}

std::vector<uint8_t> flatten_meta(const std::vector<MetaPair> &pairs) {
    std::vector<uint8_t> out;
    for (const auto &kv : pairs) {
        uint32_t nl = (uint32_t)kv.name.size();
        uint32_t vl = (uint32_t)kv.value.size();
        size_t off = out.size();
        out.resize(off + 8 + nl + vl);
        std::memcpy(out.data() + off, &nl, 4);
        std::memcpy(out.data() + off + 4, kv.name.data(), nl);
        std::memcpy(out.data() + off + 4 + nl, &vl, 4);
        std::memcpy(out.data() + off + 8 + nl, kv.value.data(), vl);
    }
    return out;
}

void build_header_views(const std::vector<MetaPair> &pairs,
                        std::vector<angrpc_transport_header> *views) {
    views->clear();
    views->reserve(pairs.size());
    for (const auto &kv : pairs) {
        angrpc_transport_header h;
        h.name = (const uint8_t *)kv.name.data();
        h.name_len = kv.name.size();
        h.value = (const uint8_t *)kv.value.data();
        h.value_len = kv.value.size();
        h.sensitive = 0;
        views->push_back(h);
    }
}

std::string find_header(const std::vector<MetaPair> &pairs,
                        const char *name) {
    for (const auto &kv : pairs) {
        if (kv.name == name) return kv.value;
    }
    return std::string();
}

bool has_header(const std::vector<MetaPair> &pairs, const char *name) {
    for (const auto &kv : pairs) {
        if (kv.name == name) return true;
    }
    return false;
}

std::vector<MetaPair> parse_transport_headers(
    const angrpc_transport_header *hdrs, size_t count) {
    std::vector<MetaPair> pairs;
    pairs.reserve(count);
    for (size_t i = 0; i < count; i++) {
        MetaPair kv;
        kv.name.assign((const char *)hdrs[i].name, hdrs[i].name_len);
        kv.value.assign((const char *)hdrs[i].value, hdrs[i].value_len);
        pairs.push_back(std::move(kv));
    }
    return pairs;
}

bool encoding_name(uint32_t enc, std::string *out) {
    if (enc == 0) { out->clear(); return true; }
    if (enc == ANGRPC_ENCODING_GZIP) { *out = "gzip"; return true; }
    if (enc == ANGRPC_ENCODING_DEFLATE) { *out = "deflate"; return true; }
    return false;
}

struct ClientCall {
    uint64_t stream_id = 0;
    int64_t call = 0;
    uint32_t rpc_type = 0;
    uint32_t encoding = 0;
};

struct GrpcClient {
    angrpc_transport *transport = nullptr;
    std::vector<ClientCall> calls;
    std::deque<std::pair<uint64_t, uint32_t>> pings; // (opaque, flags)
};

struct GrpcServer {
    angrpc_transport *transport = nullptr;
    std::vector<ClientCall> calls;
    std::deque<angrpc_grpc_server_event> events;
    std::unordered_map<std::string, uint32_t> method_types;
};

GrpcClient *client_from_handle(angrpc_grpc_client h) {
    if (h <= 0) return nullptr;
    return reinterpret_cast<GrpcClient *>((uintptr_t)h);
}

GrpcServer *server_from_handle(angrpc_grpc_server h) {
    if (h <= 0) return nullptr;
    return reinterpret_cast<GrpcServer *>((uintptr_t)h);
}

ClientCall *find_call(std::vector<ClientCall> &calls, uint64_t stream_id) {
    for (auto &c : calls) {
        if (c.stream_id == stream_id) return &c;
    }
    return nullptr;
}

uint64_t call_state(int64_t call) {
    return (uint64_t)angrpc_call_state(call);
}

int process_client_event(GrpcClient *c, const angrpc_transport_event &ev) {
    if (ev.type == ANGRPC_TRANSPORT_EV_PING) {
        if (ev.flags & ANGRPC_TRANSPORT_FLAG_PING_ACK)
            c->pings.push_back({ev.ping_opaque, ev.flags});
        return 0;
    }
    ClientCall *cc = find_call(c->calls, ev.stream_id);
    if (!cc) return 0;
    switch (ev.type) {
    case ANGRPC_TRANSPORT_EV_HEADERS: {
        auto pairs = parse_transport_headers(ev.headers, ev.header_count);
        auto meta = flatten_meta(pairs);
        bool has_status = has_header(pairs, ":status");
        int rc = 0;
        if (has_status) {
            rc = (int)angrpc_call_on_headers(cc->call, meta.data(), meta.size());
            if (rc == 0 && (ev.flags & ANGRPC_TRANSPORT_FLAG_END_STREAM)) {
                int64_t st = angrpc_call_state(cc->call);
                if (st != 4 && st != 5 && angrpc_call_failed(cc->call) == 0)
                    angrpc_call_on_end_stream(cc->call);
            }
        } else {
            rc = (int)angrpc_call_on_trailers(cc->call, meta.data(), meta.size());
            if (rc == 0 && (ev.flags & ANGRPC_TRANSPORT_FLAG_END_STREAM)) {
                int64_t st = angrpc_call_state(cc->call);
                if (st != 4 && st != 5 && angrpc_call_failed(cc->call) == 0)
                    angrpc_call_on_end_stream(cc->call);
            }
        }
        return rc;
    }
    case ANGRPC_TRANSPORT_EV_DATA:
        return (int)angrpc_call_on_data(
            cc->call, ev.data ? ev.data : (const uint8_t *)"",
            ev.data_len, (ev.flags & ANGRPC_TRANSPORT_FLAG_END_STREAM) != 0);
    case ANGRPC_TRANSPORT_EV_RST_STREAM:
        return (int)angrpc_call_on_rst(cc->call, ev.error_code);
    default:
        return 0;
    }
}

int process_server_event(GrpcServer *s, const angrpc_transport_event &ev) {
    switch (ev.type) {
    case ANGRPC_TRANSPORT_EV_HEADERS: {
        auto pairs = parse_transport_headers(ev.headers, ev.header_count);
        auto meta = flatten_meta(pairs);
        ClientCall *existing = find_call(s->calls, ev.stream_id);
        if (!existing) {
            std::string path = find_header(pairs, ":path");
            uint32_t rpc_type = 3;
            auto it = s->method_types.find(path);
            if (it != s->method_types.end()) rpc_type = it->second;
            int64_t call = angrpc_call_new(1, rpc_type);
            if (call <= 0) return -1;
            ClientCall sc;
            sc.stream_id = ev.stream_id;
            sc.call = call;
            sc.rpc_type = rpc_type;
            s->calls.push_back(sc);
            int rc = (int)angrpc_call_on_headers(call, meta.data(), meta.size());
            angrpc_grpc_server_event out{};
            out.stream_id = ev.stream_id;
            out.call = call;
            if (rc == 0) {
                out.kind = ANGRPC_GRPC_SERVER_EV_NEW_CALL;
            } else {
                out.kind = ANGRPC_GRPC_SERVER_EV_ERROR;
                out.error_code = (uint64_t)rc;
            }
            s->events.push_back(out);
            if (rc == 0 && (ev.flags & ANGRPC_TRANSPORT_FLAG_END_STREAM)) {
                angrpc_grpc_server_event end{};
                end.kind = ANGRPC_GRPC_SERVER_EV_REQUEST_END;
                end.stream_id = ev.stream_id;
                end.call = call;
                s->events.push_back(end);
            }
        } else {
            // Request trailers are not part of gRPC; treat as end of request.
            int rc = (int)angrpc_call_on_trailers(existing->call, meta.data(),
                                                  meta.size());
            angrpc_grpc_server_event out{};
            out.stream_id = ev.stream_id;
            out.call = existing->call;
            out.kind = rc == 0 ? ANGRPC_GRPC_SERVER_EV_REQUEST_END
                               : ANGRPC_GRPC_SERVER_EV_ERROR;
            out.error_code = rc == 0 ? 0 : (uint64_t)rc;
            s->events.push_back(out);
        }
        return 0;
    }
    case ANGRPC_TRANSPORT_EV_DATA: {
        ClientCall *sc = find_call(s->calls, ev.stream_id);
        if (!sc) return 0;
        bool end = (ev.flags & ANGRPC_TRANSPORT_FLAG_END_STREAM) != 0;
        int rc = (int)angrpc_call_on_data(
            sc->call, ev.data ? ev.data : (const uint8_t *)"", ev.data_len, end);
        angrpc_grpc_server_event out{};
        out.stream_id = ev.stream_id;
        out.call = sc->call;
        if (rc != 0) {
            out.kind = ANGRPC_GRPC_SERVER_EV_ERROR;
            out.error_code = (uint64_t)rc;
            s->events.push_back(out);
        } else {
            out.kind = ANGRPC_GRPC_SERVER_EV_DATA;
            out.flags = end ? 1u : 0u;
            s->events.push_back(out);
            if (end) {
                angrpc_grpc_server_event endev{};
                endev.kind = ANGRPC_GRPC_SERVER_EV_REQUEST_END;
                endev.stream_id = ev.stream_id;
                endev.call = sc->call;
                s->events.push_back(endev);
            }
        }
        return rc;
    }
    case ANGRPC_TRANSPORT_EV_RST_STREAM: {
        ClientCall *sc = find_call(s->calls, ev.stream_id);
        if (!sc) return 0;
        angrpc_call_on_rst(sc->call, ev.error_code);
        angrpc_grpc_server_event out{};
        out.kind = ANGRPC_GRPC_SERVER_EV_RESET;
        out.stream_id = ev.stream_id;
        out.call = sc->call;
        out.error_code = ev.error_code;
        s->events.push_back(out);
        return 0;
    }
    default:
        return 0;
    }
}

int find_and_build_response_headers(GrpcServer *s, uint64_t stream_id,
                                    uint32_t encoding, const uint8_t *meta,
                                    size_t meta_len, bool trailers_only,
                                    std::vector<MetaPair> *pairs,
                                    std::vector<uint8_t> *flat) {
    ClientCall *sc = find_call(s->calls, stream_id);
    if (!sc) return ANGRPC_TRANSPORT_ERR_INVALID;
    std::string enc_name;
    if (!encoding_name(encoding, &enc_name)) return ANGRPC_TRANSPORT_ERR_INVALID;
    std::vector<MetaPair> custom;
    if (meta_len > 0) {
        if (!meta) return ANGRPC_TRANSPORT_ERR_INVALID;
        if (!parse_meta(meta, meta_len, &custom))
            return ANGRPC_TRANSPORT_ERR_INVALID;
    }
    pairs->clear();
    pairs->push_back({":status", "200"});
    pairs->push_back({"content-type", "application/grpc+proto"});
    if (!trailers_only && !enc_name.empty())
        pairs->push_back({"grpc-encoding", enc_name});
    for (auto &kv : custom) pairs->push_back(std::move(kv));
    *flat = flatten_meta(*pairs);
    return 0;
}

} // namespace

extern "C" {

angrpc_grpc_client angrpc_grpc_client_new(angrpc_transport *transport) {
    if (!transport) return 0;
    auto *c = new (std::nothrow) GrpcClient();
    if (!c) return 0;
    c->transport = transport;
    return (angrpc_grpc_client)((uintptr_t)c);
}

void angrpc_grpc_client_free(angrpc_grpc_client h) {
    GrpcClient *c = client_from_handle(h);
    if (!c) return;
    for (auto &cc : c->calls) {
        if (cc.call > 0) angrpc_call_free(cc.call);
    }
    delete c;
}

int angrpc_grpc_client_start(angrpc_grpc_client h) {
    GrpcClient *c = client_from_handle(h);
    if (!c) return ANGRPC_TRANSPORT_ERR_INVALID;
    return angrpc_transport_start(c->transport);
}

int angrpc_grpc_client_feed(angrpc_grpc_client h, const uint8_t *wire,
                            size_t len, size_t *consumed) {
    GrpcClient *c = client_from_handle(h);
    if (!c || !consumed) return ANGRPC_TRANSPORT_ERR_INVALID;
    size_t used = 0;
    int rc = angrpc_transport_feed(c->transport, wire, len, &used);
    *consumed = used;
    angrpc_transport_event ev;
    int last_err = 0;
    for (;;) {
        int got = angrpc_transport_poll_event(c->transport, &ev);
        if (got <= 0) break;
        int prc = process_client_event(c, ev);
        if (prc != 0 && last_err == 0) last_err = prc;
    }
    if (rc != 0) return rc;
    if (last_err != 0) return last_err;
    return 0;
}

int angrpc_grpc_client_drain(angrpc_grpc_client h, uint8_t *out, size_t cap,
                             size_t *out_len) {
    GrpcClient *c = client_from_handle(h);
    if (!c || !out_len) return ANGRPC_TRANSPORT_ERR_INVALID;
    return angrpc_transport_drain(c->transport, out, cap, out_len);
}

int angrpc_grpc_client_open_call(angrpc_grpc_client h, const char *path,
                                 size_t path_len, const char *authority,
                                 size_t authority_len, const uint8_t *meta,
                                 size_t meta_len, uint32_t rpc_type,
                                 uint32_t encoding, uint64_t timeout_ns,
                                 uint64_t now_ns, uint64_t *out_stream_id) {
    GrpcClient *c = client_from_handle(h);
    if (!c || !path || path_len == 0 || !out_stream_id || rpc_type > 3)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    std::string enc_name;
    if (!encoding_name(encoding, &enc_name)) return ANGRPC_TRANSPORT_ERR_INVALID;
    std::vector<MetaPair> custom;
    if (meta_len > 0) {
        if (!meta) return ANGRPC_TRANSPORT_ERR_INVALID;
        if (!parse_meta(meta, meta_len, &custom))
            return ANGRPC_TRANSPORT_ERR_INVALID;
    }
    std::vector<MetaPair> pairs;
    pairs.push_back({":method", "POST"});
    pairs.push_back({":scheme", "http"});
    pairs.push_back({":path", std::string(path, path_len)});
    pairs.push_back({":authority",
                     std::string(authority ? authority : "localhost",
                                 authority ? authority_len : 9)});
    pairs.push_back({"te", "trailers"});
    pairs.push_back({"content-type", "application/grpc+proto"});
    if (!enc_name.empty()) pairs.push_back({"grpc-encoding", enc_name});
    if (timeout_ns > 0) {
        uint8_t tbuf[32];
        size_t tlen = 0;
        if (angrpc_timeout_format(timeout_ns, tbuf, sizeof tbuf, &tlen) != 0)
            return ANGRPC_TRANSPORT_ERR_INVALID;
        pairs.push_back({"grpc-timeout", std::string((char *)tbuf, tlen)});
    }
    for (auto &kv : custom) pairs.push_back(std::move(kv));
    std::vector<uint8_t> flat = flatten_meta(pairs);
    int64_t call = angrpc_call_new(0, rpc_type);
    if (call <= 0) return ANGRPC_TRANSPORT_ERR_NO_MEMORY;
    int64_t rc = angrpc_call_begin_request(call, flat.data(), flat.size());
    if (rc < 0) {
        angrpc_call_free(call);
        return (int)rc;
    }
    if (rc != 0) { // positive grpc_err_* validation code
        angrpc_call_free(call);
        return (int)rc;
    }
    if (timeout_ns > 0) angrpc_call_set_timeout(call, timeout_ns, now_ns);
    std::vector<angrpc_transport_header> hv;
    build_header_views(pairs, &hv);
    uint64_t sid = 0;
    int trc = angrpc_transport_open_stream(c->transport, hv.data(), hv.size(),
                                           false, &sid);
    if (trc != 0) {
        angrpc_call_free(call);
        return trc;
    }
    ClientCall cc;
    cc.stream_id = sid;
    cc.call = call;
    cc.rpc_type = rpc_type;
    cc.encoding = encoding;
    c->calls.push_back(cc);
    *out_stream_id = sid;
    return 0;
}

int angrpc_grpc_client_send_message(angrpc_grpc_client h, uint64_t stream_id,
                                    const uint8_t *msg, size_t len) {
    GrpcClient *c = client_from_handle(h);
    if (!c || (len > 0 && !msg)) return ANGRPC_TRANSPORT_ERR_INVALID;
    ClientCall *cc = find_call(c->calls, stream_id);
    if (!cc) return ANGRPC_TRANSPORT_ERR_INVALID;
    const uint8_t *mptr = msg ? msg : (const uint8_t *)"";
    size_t need = 0;
    int64_t rc = angrpc_call_send_message(cc->call, mptr, len, cc->encoding,
                                          nullptr, 0, &need, nullptr);
    if (rc != ANGRPC_ERR_BUFFER_TOO_SMALL && rc != 0) return (int)rc;
    std::vector<uint8_t> frame(need);
    bool compressed = false;
    rc = angrpc_call_send_message(cc->call, mptr, len, cc->encoding,
                                  frame.data(), frame.size(), &need, &compressed);
    if (rc != 0) return (int)rc;
    (void)compressed;
    return angrpc_transport_send_data(c->transport, stream_id, frame.data(),
                                      need, false);
}

int angrpc_grpc_client_close_send(angrpc_grpc_client h, uint64_t stream_id) {
    GrpcClient *c = client_from_handle(h);
    if (!c) return ANGRPC_TRANSPORT_ERR_INVALID;
    ClientCall *cc = find_call(c->calls, stream_id);
    if (!cc) return ANGRPC_TRANSPORT_ERR_INVALID;
    int64_t rc = angrpc_call_request_close(cc->call);
    if (rc != 0) return (int)rc;
    static const uint8_t empty = 0;
    return angrpc_transport_send_data(c->transport, stream_id, &empty, 0, true);
}

int angrpc_grpc_client_cancel(angrpc_grpc_client h, uint64_t stream_id) {
    GrpcClient *c = client_from_handle(h);
    if (!c) return ANGRPC_TRANSPORT_ERR_INVALID;
    ClientCall *cc = find_call(c->calls, stream_id);
    if (!cc) return ANGRPC_TRANSPORT_ERR_INVALID;
    angrpc_call_cancel(cc->call);
    if (angrpc_call_take_rst(cc->call)) {
        int rc = angrpc_transport_reset_stream(c->transport, stream_id, 8);
        if (rc != ANGRPC_TRANSPORT_OK && rc != ANGRPC_TRANSPORT_ERR_CLOSED)
            return rc;
    }
    return 0;
}

int angrpc_grpc_client_check_deadlines(angrpc_grpc_client h, uint64_t now_ns,
                                       uint64_t *out_expired) {
    GrpcClient *c = client_from_handle(h);
    if (!c) return ANGRPC_TRANSPORT_ERR_INVALID;
    uint64_t expired = 0;
    for (auto &cc : c->calls) {
        if (angrpc_call_failed(cc.call) != 0) continue;
        int64_t st = angrpc_call_state(cc.call);
        if (st == 4) continue;
        if (angrpc_call_check_timeout(cc.call, now_ns) == 1) {
            expired++;
            if (angrpc_call_take_rst(cc.call)) {
                int rc = angrpc_transport_reset_stream(c->transport,
                                                       cc.stream_id, 8);
                if (rc != ANGRPC_TRANSPORT_OK &&
                    rc != ANGRPC_TRANSPORT_ERR_CLOSED)
                    return rc;
            }
        }
    }
    if (out_expired) *out_expired = expired;
    return 0;
}

int angrpc_grpc_client_ping(angrpc_grpc_client h, uint64_t opaque) {
    GrpcClient *c = client_from_handle(h);
    if (!c) return ANGRPC_TRANSPORT_ERR_INVALID;
    return angrpc_transport_ping(c->transport, opaque, false);
}

int angrpc_grpc_client_poll_ping(angrpc_grpc_client h, uint64_t *out_opaque,
                                 uint32_t *out_ack) {
    GrpcClient *c = client_from_handle(h);
    if (!c) return ANGRPC_TRANSPORT_ERR_INVALID;
    if (c->pings.empty()) return 0;
    auto p = c->pings.front();
    c->pings.pop_front();
    if (out_opaque) *out_opaque = p.first;
    if (out_ack) *out_ack = (p.second & ANGRPC_TRANSPORT_FLAG_PING_ACK) ? 1 : 0;
    return 1;
}

int angrpc_grpc_client_get_call(angrpc_grpc_client h, uint64_t stream_id,
                                int64_t *out_call) {
    GrpcClient *c = client_from_handle(h);
    if (!c || !out_call) return ANGRPC_TRANSPORT_ERR_INVALID;
    ClientCall *cc = find_call(c->calls, stream_id);
    if (!cc) return ANGRPC_TRANSPORT_ERR_INVALID;
    *out_call = cc->call;
    return 0;
}

uint64_t angrpc_grpc_client_stream_count(angrpc_grpc_client h) {
    GrpcClient *c = client_from_handle(h);
    return c ? (uint64_t)c->calls.size() : 0;
}

angrpc_grpc_server angrpc_grpc_server_new(angrpc_transport *transport) {
    if (!transport) return 0;
    auto *s = new (std::nothrow) GrpcServer();
    if (!s) return 0;
    s->transport = transport;
    return (angrpc_grpc_server)((uintptr_t)s);
}

void angrpc_grpc_server_free(angrpc_grpc_server h) {
    GrpcServer *s = server_from_handle(h);
    if (!s) return;
    for (auto &sc : s->calls) {
        if (sc.call > 0) angrpc_call_free(sc.call);
    }
    delete s;
}

int angrpc_grpc_server_set_method_type(angrpc_grpc_server h, const char *path,
                                       size_t path_len, uint32_t rpc_type) {
    GrpcServer *s = server_from_handle(h);
    if (!s || !path || path_len == 0 || rpc_type > 3)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    s->method_types[std::string(path, path_len)] = rpc_type;
    return 0;
}

int angrpc_grpc_server_start(angrpc_grpc_server h) {
    GrpcServer *s = server_from_handle(h);
    if (!s) return ANGRPC_TRANSPORT_ERR_INVALID;
    return angrpc_transport_start(s->transport);
}

int angrpc_grpc_server_feed(angrpc_grpc_server h, const uint8_t *wire,
                            size_t len, size_t *consumed) {
    GrpcServer *s = server_from_handle(h);
    if (!s || !consumed) return ANGRPC_TRANSPORT_ERR_INVALID;
    size_t used = 0;
    int rc = angrpc_transport_feed(s->transport, wire, len, &used);
    *consumed = used;
    angrpc_transport_event ev;
    for (;;) {
        int got = angrpc_transport_poll_event(s->transport, &ev);
        if (got <= 0) break;
        process_server_event(s, ev);
    }
    return rc;
}

int angrpc_grpc_server_drain(angrpc_grpc_server h, uint8_t *out, size_t cap,
                             size_t *out_len) {
    GrpcServer *s = server_from_handle(h);
    if (!s || !out_len) return ANGRPC_TRANSPORT_ERR_INVALID;
    return angrpc_transport_drain(s->transport, out, cap, out_len);
}

int angrpc_grpc_server_next_event(angrpc_grpc_server h,
                                  angrpc_grpc_server_event *out) {
    GrpcServer *s = server_from_handle(h);
    if (!s || !out) return ANGRPC_TRANSPORT_ERR_INVALID;
    if (s->events.empty()) return 0;
    *out = s->events.front();
    s->events.pop_front();
    return 1;
}

int angrpc_grpc_server_send_response_headers(angrpc_grpc_server h,
                                             uint64_t stream_id,
                                             uint32_t encoding,
                                             const uint8_t *meta,
                                             size_t meta_len) {
    GrpcServer *s = server_from_handle(h);
    if (!s) return ANGRPC_TRANSPORT_ERR_INVALID;
    std::vector<MetaPair> pairs;
    std::vector<uint8_t> flat;
    int rc = find_and_build_response_headers(s, stream_id, encoding, meta,
                                             meta_len, false, &pairs, &flat);
    if (rc != 0) return rc;
    ClientCall *sc = find_call(s->calls, stream_id);
    int64_t crc = angrpc_call_on_headers(sc->call, flat.data(), flat.size());
    if (crc != 0) return (int)crc;
    std::vector<angrpc_transport_header> hv;
    build_header_views(pairs, &hv);
    return angrpc_transport_send_headers(s->transport, stream_id, hv.data(),
                                         hv.size(), false);
}

int angrpc_grpc_server_send_trailers_only(angrpc_grpc_server h,
                                          uint64_t stream_id,
                                          const uint8_t *trailers_meta,
                                          size_t trailers_len) {
    GrpcServer *s = server_from_handle(h);
    if (!s) return ANGRPC_TRANSPORT_ERR_INVALID;
    std::vector<MetaPair> pairs;
    std::vector<uint8_t> flat;
    int rc = find_and_build_response_headers(s, stream_id, 0, trailers_meta,
                                             trailers_len, true, &pairs, &flat);
    if (rc != 0) return rc;
    ClientCall *sc = find_call(s->calls, stream_id);
    int64_t crc = angrpc_call_on_headers(sc->call, flat.data(), flat.size());
    if (crc != 0) return (int)crc;
    std::vector<angrpc_transport_header> hv;
    build_header_views(pairs, &hv);
    return angrpc_transport_send_headers(s->transport, stream_id, hv.data(),
                                         hv.size(), true);
}

int angrpc_grpc_server_send_message(angrpc_grpc_server h, uint64_t stream_id,
                                    const uint8_t *msg, size_t len,
                                    uint32_t encoding) {
    GrpcServer *s = server_from_handle(h);
    if (!s || (len > 0 && !msg)) return ANGRPC_TRANSPORT_ERR_INVALID;
    ClientCall *sc = find_call(s->calls, stream_id);
    if (!sc) return ANGRPC_TRANSPORT_ERR_INVALID;
    const uint8_t *mptr = msg ? msg : (const uint8_t *)"";
    size_t need = 0;
    int64_t rc = angrpc_call_send_message(sc->call, mptr, len, encoding,
                                          nullptr, 0, &need, nullptr);
    if (rc != ANGRPC_ERR_BUFFER_TOO_SMALL && rc != 0) return (int)rc;
    std::vector<uint8_t> frame(need);
    bool compressed = false;
    rc = angrpc_call_send_message(sc->call, mptr, len, encoding, frame.data(),
                                  frame.size(), &need, &compressed);
    if (rc != 0) return (int)rc;
    (void)compressed;
    return angrpc_transport_send_data(s->transport, stream_id, frame.data(),
                                      need, false);
}

int angrpc_grpc_server_send_trailers(angrpc_grpc_server h, uint64_t stream_id,
                                     const uint8_t *trailers_meta,
                                     size_t trailers_len) {
    GrpcServer *s = server_from_handle(h);
    if (!s) return ANGRPC_TRANSPORT_ERR_INVALID;
    ClientCall *sc = find_call(s->calls, stream_id);
    if (!sc) return ANGRPC_TRANSPORT_ERR_INVALID;
    std::vector<MetaPair> pairs;
    if (trailers_len > 0) {
        if (!trailers_meta) return ANGRPC_TRANSPORT_ERR_INVALID;
        if (!parse_meta(trailers_meta, trailers_len, &pairs))
            return ANGRPC_TRANSPORT_ERR_INVALID;
    }
    int64_t crc = angrpc_call_on_trailers(sc->call, trailers_meta,
                                          trailers_len);
    if (crc != 0) return (int)crc;
    std::vector<angrpc_transport_header> hv;
    build_header_views(pairs, &hv);
    return angrpc_transport_send_headers(s->transport, stream_id, hv.data(),
                                         hv.size(), true);
}

int angrpc_grpc_server_get_call(angrpc_grpc_server h, uint64_t stream_id,
                                int64_t *out_call) {
    GrpcServer *s = server_from_handle(h);
    if (!s || !out_call) return ANGRPC_TRANSPORT_ERR_INVALID;
    ClientCall *sc = find_call(s->calls, stream_id);
    if (!sc) return ANGRPC_TRANSPORT_ERR_INVALID;
    *out_call = sc->call;
    return 0;
}

} // extern "C"
