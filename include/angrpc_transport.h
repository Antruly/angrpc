#ifndef ANGRPC_TRANSPORT_H
#define ANGRPC_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Transport-neutral stream interface for angrpc.
 *
 * The protocol/call layer is sans-IO; a transport provides ordered byte
 * streams carrying HEADERS and DATA frames, RST_STREAM, PING and stream
 * events. The repository ships one implementation backed by the anhttp2 C ABI
 * (libanhttp2.so), used as the test/sample HTTP/2 transport; the same
 * interface can be backed by TLS/QUIC/other muxes.
 *
 * All header/data pointers are borrowed for the duration of the call.
 * Event pointers returned by poll_event are borrowed until the next
 * poll_event()/feed() on the same transport.
 */

typedef enum angrpc_transport_rc {
    ANGRPC_TRANSPORT_OK = 0,
    ANGRPC_TRANSPORT_ERR_INVALID = -1,
    ANGRPC_TRANSPORT_ERR_STATE = -2,
    ANGRPC_TRANSPORT_ERR_CLOSED = -3,
    ANGRPC_TRANSPORT_ERR_PROTOCOL = -4,
    ANGRPC_TRANSPORT_ERR_NO_MEMORY = -5
} angrpc_transport_rc;

typedef struct angrpc_transport_header {
    const uint8_t *name;
    size_t name_len;
    const uint8_t *value;
    size_t value_len;
    uint8_t sensitive;
} angrpc_transport_header;

enum angrpc_transport_event_type {
    ANGRPC_TRANSPORT_EV_HEADERS = 1,
    ANGRPC_TRANSPORT_EV_DATA = 2,
    ANGRPC_TRANSPORT_EV_RST_STREAM = 3,
    ANGRPC_TRANSPORT_EV_PING = 4,
    ANGRPC_TRANSPORT_EV_STREAM_CLOSED = 5
};

enum angrpc_transport_event_flags {
    ANGRPC_TRANSPORT_FLAG_END_STREAM = 1u,
    ANGRPC_TRANSPORT_FLAG_END_HEADERS = 4u,
    ANGRPC_TRANSPORT_FLAG_PING_ACK = 1u
};

typedef struct angrpc_transport_event {
    uint32_t type;
    uint32_t flags;
    uint64_t stream_id;
    const uint8_t *data;
    size_t data_len;
    const angrpc_transport_header *headers;
    size_t header_count;
    uint64_t error_code;
    uint64_t ping_opaque;
} angrpc_transport_event;

typedef struct angrpc_transport_ops {
    int (*start)(void *ctx);
    int (*open_stream)(void *ctx, const angrpc_transport_header *headers,
                       size_t header_count, bool end_stream,
                       uint64_t *out_stream_id);
    int (*send_headers)(void *ctx, uint64_t stream_id,
                        const angrpc_transport_header *headers,
                        size_t header_count, bool end_stream);
    int (*send_data)(void *ctx, uint64_t stream_id, const uint8_t *data,
                     size_t len, bool end_stream);
    int (*reset_stream)(void *ctx, uint64_t stream_id, uint64_t error_code);
    int (*ping)(void *ctx, uint64_t opaque, bool ack);
    int (*feed)(void *ctx, const uint8_t *data, size_t len, size_t *consumed);
    int (*drain)(void *ctx, uint8_t *out, size_t cap, size_t *out_len);
    int (*poll_event)(void *ctx, angrpc_transport_event *out);
    void (*destroy)(void *ctx);
} angrpc_transport_ops;

typedef struct angrpc_transport {
    const angrpc_transport_ops *ops;
    void *ctx;
} angrpc_transport;

typedef struct angrpc_transport_options {
    uint64_t initial_window_size;    /* 0 -> 1 MiB */
    uint64_t max_frame_size;         /* 0 -> 16384 */
    uint64_t max_header_list_size;   /* 0 -> 1 MiB */
    uint64_t max_concurrent_streams; /* 0 -> 256 */
} angrpc_transport_options;

/* Create/destroy an anhttp2-backed transport (role 0 client, 1 server). */
int angrpc_transport_anhttp2_create(uint32_t role,
                                    const angrpc_transport_options *options,
                                    angrpc_transport **out_transport);
void angrpc_transport_free(angrpc_transport *transport);

/* Thin dispatch helpers over the transport-neutral interface. */
int angrpc_transport_start(angrpc_transport *t);
int angrpc_transport_open_stream(angrpc_transport *t,
                                 const angrpc_transport_header *headers,
                                 size_t count, bool end_stream,
                                 uint64_t *out_stream_id);
int angrpc_transport_send_headers(angrpc_transport *t, uint64_t stream_id,
                                  const angrpc_transport_header *headers,
                                  size_t count, bool end_stream);
int angrpc_transport_send_data(angrpc_transport *t, uint64_t stream_id,
                               const uint8_t *data, size_t len,
                               bool end_stream);
int angrpc_transport_reset_stream(angrpc_transport *t, uint64_t stream_id,
                                  uint64_t error_code);
int angrpc_transport_ping(angrpc_transport *t, uint64_t opaque, bool ack);
int angrpc_transport_feed(angrpc_transport *t, const uint8_t *data, size_t len,
                          size_t *consumed);
int angrpc_transport_drain(angrpc_transport *t, uint8_t *out, size_t cap,
                           size_t *out_len);
int angrpc_transport_poll_event(angrpc_transport *t,
                                angrpc_transport_event *out);

#ifdef __cplusplus
}
#endif

#endif /* ANGRPC_TRANSPORT_H */
