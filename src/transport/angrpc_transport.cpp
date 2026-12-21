// Transport-neutral stream interface + anhttp2 C ABI adapter.
// Only the baseline anhttp2 driver API (453f55c) is used.

#include "angrpc_transport.h"

#include <anhttp2.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace {

struct OwnedHeader {
    std::string name;
    std::string value;
    uint8_t sensitive;
};

struct OwnedEvent {
    uint32_t type = 0;
    uint32_t flags = 0;
    uint64_t stream_id = 0;
    std::string data;
    std::vector<OwnedHeader> headers;
    uint64_t error_code = 0;
    uint64_t ping_opaque = 0;
};

struct Anhttp2Transport {
    anhttp2_conn conn = 0;
    uint32_t role = 0;
    bool preface_done = false;
    std::string rx;
    std::deque<OwnedEvent> events;
    OwnedEvent current;
    std::vector<angrpc_transport_header> current_headers;
};

int map_rc(int64_t rc) {
    if (rc >= 0) return ANGRPC_TRANSPORT_OK;
    if (rc == -1) return ANGRPC_TRANSPORT_ERR_INVALID;
    if (rc == -2) return ANGRPC_TRANSPORT_ERR_NO_MEMORY;
    if (rc == -107 || rc == -105 || rc == -104) return ANGRPC_TRANSPORT_ERR_CLOSED;
    return ANGRPC_TRANSPORT_ERR_PROTOCOL;
}

bool copy_event_bytes_anhttp2(anhttp2_conn conn, size_t idx, bool is_header,
                              size_t hdr_idx, bool is_value, std::string *out) {
    uint8_t stack[256];
    size_t need = 0;
    int64_t rc = 0;
    if (is_header) {
        rc = anhttp2_conn_event_header_name(conn, idx, hdr_idx, nullptr, 0, &need);
        if (rc == 0 && need == 0) { out->clear(); return true; }
        if (rc == ANHTTP2_ERR_BUFFER_TOO_SMALL) {
            std::vector<uint8_t> buf(need + 1);
            rc = anhttp2_conn_event_header_name(conn, idx, hdr_idx, buf.data(),
                                                buf.size(), &need);
            if (rc == 0) { out->assign((char *)buf.data(), need); return true; }
        } else if (rc == 0) {
            out->clear();
            return true;
        }
        (void)stack;
        return false;
    }
    rc = anhttp2_conn_event_header_value(conn, idx, hdr_idx, nullptr, 0, &need);
    if (rc == 0 && need == 0) { out->clear(); return true; }
    if (rc == ANHTTP2_ERR_BUFFER_TOO_SMALL) {
        std::vector<uint8_t> buf(need + 1);
        rc = anhttp2_conn_event_header_value(conn, idx, hdr_idx, buf.data(),
                                             buf.size(), &need);
        if (rc == 0) { out->assign((char *)buf.data(), need); return true; }
        return false;
    }
    if (rc == 0) { out->clear(); return true; }
    (void)is_value;
    return false;
}

bool copy_event_data_anhttp2(anhttp2_conn conn, size_t idx, std::string *out) {
    uint64_t len = anhttp2_conn_event_len(conn, idx);
    if (len == 0) { out->clear(); return true; }
    std::vector<uint8_t> buf((size_t)len);
    size_t got = 0;
    int64_t rc = anhttp2_conn_event_data(conn, idx, buf.data(), buf.size(), &got);
    if (rc != 0) return false;
    out->assign((char *)buf.data(), got);
    return true;
}

int tp_start(void *ctx) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t || t->conn <= 0) return ANGRPC_TRANSPORT_ERR_INVALID;
    return map_rc(anhttp2_conn_start(t->conn));
}

int tp_open_stream(void *ctx, const angrpc_transport_header *headers,
                   size_t header_count, bool end_stream,
                   uint64_t *out_stream_id) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t || !out_stream_id || (header_count > 0 && !headers))
        return ANGRPC_TRANSPORT_ERR_INVALID;
    std::vector<anhttp2_header> hs;
    hs.reserve(header_count);
    for (size_t i = 0; i < header_count; i++) {
        anhttp2_header h;
        h.name = headers[i].name;
        h.name_len = headers[i].name_len;
        h.value = headers[i].value;
        h.value_len = headers[i].value_len;
        h.flags = headers[i].sensitive ? ANHTTP2_HEADER_NEVER_INDEX : 0;
        h.reserved = 0;
        hs.push_back(h);
    }
    uint64_t sid = 0;
    int64_t rc = anhttp2_conn_submit_request(t->conn, hs.data(), hs.size(),
                                             end_stream, &sid);
    if (rc < 0) return map_rc(rc);
    *out_stream_id = sid;
    return ANGRPC_TRANSPORT_OK;
}

int tp_send_headers(void *ctx, uint64_t stream_id,
                    const angrpc_transport_header *headers,
                    size_t header_count, bool end_stream) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t || (header_count > 0 && !headers))
        return ANGRPC_TRANSPORT_ERR_INVALID;
    std::vector<anhttp2_header> hs;
    hs.reserve(header_count);
    for (size_t i = 0; i < header_count; i++) {
        anhttp2_header h;
        h.name = headers[i].name;
        h.name_len = headers[i].name_len;
        h.value = headers[i].value;
        h.value_len = headers[i].value_len;
        h.flags = headers[i].sensitive ? ANHTTP2_HEADER_NEVER_INDEX : 0;
        h.reserved = 0;
        hs.push_back(h);
    }
    return map_rc(anhttp2_conn_submit_headers(t->conn, stream_id, hs.data(),
                                              hs.size(), end_stream));
}

int tp_send_data(void *ctx, uint64_t stream_id, const uint8_t *data,
                 size_t len, bool end_stream) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t || (len > 0 && !data)) return ANGRPC_TRANSPORT_ERR_INVALID;
    static const uint8_t empty = 0;
    if (len == 0) data = &empty;
    int64_t rc = anhttp2_conn_submit_data(t->conn, stream_id, data, len,
                                          end_stream);
    return map_rc(rc);
}

int tp_reset_stream(void *ctx, uint64_t stream_id, uint64_t error_code) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t) return ANGRPC_TRANSPORT_ERR_INVALID;
    int64_t st = anhttp2_conn_stream_state(t->conn, stream_id);
    if (st < 0 || st == ANHTTP2_ST_CLOSED) return ANGRPC_TRANSPORT_ERR_CLOSED;
    return map_rc(anhttp2_conn_submit_rst_stream(t->conn, stream_id,
                                                 error_code));
}

int tp_ping(void *ctx, uint64_t opaque, bool ack) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t) return ANGRPC_TRANSPORT_ERR_INVALID;
    return map_rc(anhttp2_conn_submit_ping(t->conn, opaque, ack));
}

void materialize_events(Anhttp2Transport *t) {
    uint64_t count = anhttp2_conn_event_count(t->conn);
    for (size_t i = 0; i < (size_t)count; i++) {
        int64_t ty = anhttp2_conn_event_type(t->conn, i);
        OwnedEvent ev;
        ev.stream_id = anhttp2_conn_event_stream(t->conn, i);
        ev.flags = (uint32_t)anhttp2_conn_event_flags(t->conn, i);
        switch (ty) {
        case ANHTTP2_EV_DATA:
            ev.type = ANGRPC_TRANSPORT_EV_DATA;
            copy_event_data_anhttp2(t->conn, i, &ev.data);
            t->events.push_back(std::move(ev));
            break;
        case ANHTTP2_EV_HEADERS: {
            ev.type = ANGRPC_TRANSPORT_EV_HEADERS;
            uint64_t hc = anhttp2_conn_event_header_count(t->conn, i);
            ev.headers.reserve((size_t)hc);
            for (size_t j = 0; j < (size_t)hc; j++) {
                OwnedHeader h;
                copy_event_bytes_anhttp2(t->conn, i, true, j, false, &h.name);
                copy_event_bytes_anhttp2(t->conn, i, false, j, true, &h.value);
                h.sensitive = 0;
                ev.headers.push_back(std::move(h));
            }
            t->events.push_back(std::move(ev));
            break;
        }
        case ANHTTP2_EV_RST_STREAM:
        case ANHTTP2_EV_STREAM_ERROR:
            ev.type = ANGRPC_TRANSPORT_EV_RST_STREAM;
            ev.error_code = anhttp2_conn_event_aux1(t->conn, i);
            t->events.push_back(std::move(ev));
            break;
        case ANHTTP2_EV_PING:
            ev.type = ANGRPC_TRANSPORT_EV_PING;
            ev.ping_opaque = anhttp2_conn_event_ping_opaque(t->conn, i);
            t->events.push_back(std::move(ev));
            break;
        default:
            break;
        }
    }
}

int feed_chunk(Anhttp2Transport *t, const uint8_t *data, size_t len) {
    uint64_t used = 0, err = 0, err_stream = 0;
    int64_t rc = anhttp2_conn_feed(t->conn, data, len, &used, &err, &err_stream);
    materialize_events(t);
    if (rc == ANHTTP2_FEED_CONN_ERROR) return ANGRPC_TRANSPORT_ERR_PROTOCOL;
    if (rc < 0) return map_rc(rc);
    return ANGRPC_TRANSPORT_OK;
}

int tp_feed(void *ctx, const uint8_t *data, size_t len, size_t *consumed) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t || !consumed || (len > 0 && !data))
        return ANGRPC_TRANSPORT_ERR_INVALID;
    // Buffer input and feed only complete HTTP/2 frames (and the 24-byte server
    // preface) so the baseline anhttp2 incremental leftover path is not relied
    // on across adapter-owned allocations.
    if (len > 0) t->rx.append((const char *)data, len);
    *consumed = len;
    const char *preface = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
    if (t->role == 1 && !t->preface_done) {
        if (t->rx.size() < 24) return ANGRPC_TRANSPORT_OK;
        int rc = feed_chunk(t, (const uint8_t *)t->rx.data(), 24);
        if (rc != 0) return rc;
        t->rx.erase(0, 24);
        t->preface_done = true;
    }
    while (t->rx.size() >= 9) {
        const uint8_t *p = (const uint8_t *)t->rx.data();
        size_t flen = ((size_t)p[0] << 16) | ((size_t)p[1] << 8) | (size_t)p[2];
        size_t total = 9 + flen;
        if (t->rx.size() < total) break;
        int rc = feed_chunk(t, p, total);
        if (rc != 0) return rc;
        t->rx.erase(0, total);
    }
    (void)preface;
    return ANGRPC_TRANSPORT_OK;
}

int tp_drain(void *ctx, uint8_t *out, size_t cap, size_t *out_len) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t || !out_len) return ANGRPC_TRANSPORT_ERR_INVALID;
    *out_len = 0;
    if (out == nullptr && cap == 0) {
        *out_len = (size_t)anhttp2_conn_outgoing_len(t->conn);
        return ANGRPC_TRANSPORT_OK;
    }
    if (out == nullptr) return ANGRPC_TRANSPORT_ERR_INVALID;
    size_t n = 0;
    int64_t rc = anhttp2_conn_poll(t->conn, out, cap, &n);
    *out_len = n;
    return map_rc(rc);
}

int tp_poll_event(void *ctx, angrpc_transport_event *out) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t || !out) return ANGRPC_TRANSPORT_ERR_INVALID;
    if (t->events.empty()) return 0;
    t->current = std::move(t->events.front());
    t->events.pop_front();
    t->current_headers.clear();
    t->current_headers.reserve(t->current.headers.size());
    for (const auto &h : t->current.headers) {
        angrpc_transport_header vh;
        vh.name = (const uint8_t *)h.name.data();
        vh.name_len = h.name.size();
        vh.value = (const uint8_t *)h.value.data();
        vh.value_len = h.value.size();
        vh.sensitive = h.sensitive;
        t->current_headers.push_back(vh);
    }
    out->type = t->current.type;
    out->flags = t->current.flags;
    out->stream_id = t->current.stream_id;
    out->data = t->current.data.empty() ? nullptr
                                        : (const uint8_t *)t->current.data.data();
    out->data_len = t->current.data.size();
    out->headers = t->current_headers.empty() ? nullptr
                                              : t->current_headers.data();
    out->header_count = t->current_headers.size();
    out->error_code = t->current.error_code;
    out->ping_opaque = t->current.ping_opaque;
    return 1;
}

void tp_destroy(void *ctx) {
    auto *t = static_cast<Anhttp2Transport *>(ctx);
    if (!t) return;
    if (t->conn > 0) anhttp2_conn_free(t->conn);
    delete t;
}

const angrpc_transport_ops kOps = {
    tp_start, tp_open_stream, tp_send_headers, tp_send_data,
    tp_reset_stream, tp_ping, tp_feed, tp_drain, tp_poll_event, tp_destroy,
};

} // namespace

extern "C" {

int angrpc_transport_anhttp2_create(uint32_t role,
                                    const angrpc_transport_options *options,
                                    angrpc_transport **out_transport) {
    if (out_transport == nullptr || role > 1) return ANGRPC_TRANSPORT_ERR_INVALID;
    *out_transport = nullptr;
    angrpc_transport_options opt;
    if (options) opt = *options;
    else opt = {0, 0, 0, 0};
    if (opt.initial_window_size == 0) opt.initial_window_size = 1u << 20;
    if (opt.max_frame_size == 0) opt.max_frame_size = 16384;
    if (opt.max_header_list_size == 0) opt.max_header_list_size = 1u << 20;
    if (opt.max_concurrent_streams == 0) opt.max_concurrent_streams = 256;
    if (opt.max_frame_size < 16384 || opt.max_frame_size > 16777215)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    if (opt.initial_window_size > 0x7fffffffu ||
        opt.max_header_list_size > 0xffffffffu ||
        opt.max_concurrent_streams > 0xffffffffu)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    anhttp2_conn conn = anhttp2_conn_new(role, opt.max_frame_size,
                                         opt.max_header_list_size,
                                         opt.max_concurrent_streams,
                                         opt.initial_window_size);
    if (conn <= 0) return ANGRPC_TRANSPORT_ERR_NO_MEMORY;
    int64_t rc = anhttp2_conn_set_local_settings_ex(
        conn, 4096, 0, opt.max_concurrent_streams, opt.initial_window_size,
        opt.max_frame_size, opt.max_header_list_size);
    if (rc < 0) {
        anhttp2_conn_free(conn);
        return map_rc(rc);
    }
    auto *impl = new (std::nothrow) Anhttp2Transport();
    if (!impl) {
        anhttp2_conn_free(conn);
        return ANGRPC_TRANSPORT_ERR_NO_MEMORY;
    }
    impl->conn = conn;
    impl->role = role;
    auto *t = new (std::nothrow) angrpc_transport();
    if (!t) {
        tp_destroy(impl);
        return ANGRPC_TRANSPORT_ERR_NO_MEMORY;
    }
    t->ops = &kOps;
    t->ctx = impl;
    *out_transport = t;
    return ANGRPC_TRANSPORT_OK;
}

void angrpc_transport_free(angrpc_transport *transport) {
    if (!transport) return;
    if (transport->ops && transport->ops->destroy && transport->ctx)
        transport->ops->destroy(transport->ctx);
    delete transport;
}

int angrpc_transport_start(angrpc_transport *t) {
    if (!t || !t->ops || !t->ops->start) return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->start(t->ctx);
}

int angrpc_transport_open_stream(angrpc_transport *t,
                                 const angrpc_transport_header *headers,
                                 size_t count, bool end_stream,
                                 uint64_t *out_stream_id) {
    if (!t || !t->ops || !t->ops->open_stream)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->open_stream(t->ctx, headers, count, end_stream, out_stream_id);
}

int angrpc_transport_send_headers(angrpc_transport *t, uint64_t stream_id,
                                  const angrpc_transport_header *headers,
                                  size_t count, bool end_stream) {
    if (!t || !t->ops || !t->ops->send_headers)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->send_headers(t->ctx, stream_id, headers, count, end_stream);
}

int angrpc_transport_send_data(angrpc_transport *t, uint64_t stream_id,
                               const uint8_t *data, size_t len,
                               bool end_stream) {
    if (!t || !t->ops || !t->ops->send_data)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->send_data(t->ctx, stream_id, data, len, end_stream);
}

int angrpc_transport_reset_stream(angrpc_transport *t, uint64_t stream_id,
                                  uint64_t error_code) {
    if (!t || !t->ops || !t->ops->reset_stream)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->reset_stream(t->ctx, stream_id, error_code);
}

int angrpc_transport_ping(angrpc_transport *t, uint64_t opaque, bool ack) {
    if (!t || !t->ops || !t->ops->ping) return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->ping(t->ctx, opaque, ack);
}

int angrpc_transport_feed(angrpc_transport *t, const uint8_t *data, size_t len,
                          size_t *consumed) {
    if (!t || !t->ops || !t->ops->feed) return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->feed(t->ctx, data, len, consumed);
}

int angrpc_transport_drain(angrpc_transport *t, uint8_t *out, size_t cap,
                           size_t *out_len) {
    if (!t || !t->ops || !t->ops->drain) return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->drain(t->ctx, out, cap, out_len);
}

int angrpc_transport_poll_event(angrpc_transport *t,
                                angrpc_transport_event *out) {
    if (!t || !t->ops || !t->ops->poll_event)
        return ANGRPC_TRANSPORT_ERR_INVALID;
    return t->ops->poll_event(t->ctx, out);
}

} // extern "C"
