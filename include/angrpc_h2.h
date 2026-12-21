#ifndef ANGRPC_H2_H
#define ANGRPC_H2_H

#include "angrpc.h"
#include "angrpc_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * gRPC-over-HTTP/2 session helpers on top of angrpc_transport + angrpc C ABI.
 *
 * Client:
 *   create transport (role 0) -> angrpc_grpc_client_new(transport) ->
 *   start -> open_call(...) -> send_message / close_send -> external pump
 *   exchanges wire bytes with feed/drain -> inspect the borrowed call handle.
 *   cancel()/check_deadlines() terminate the call and emit RST_STREAM(CANCEL).
 *
 * Server:
 *   create transport (role 1) -> angrpc_grpc_server_new(transport) ->
 *   start -> optional set_method_type(path, rpc_type) -> feed/drain pump ->
 *   next_event() yields NEW_CALL/DATA/REQUEST_END/RESET; respond with
 *   send_response_headers / send_message / send_trailers (or trailers-only).
 *
 * Flattened metadata is the same u32le-length record list used by angrpc.
 * Client request headers add :method POST, :scheme http, :path, :authority,
 * te: trailers, content-type: application/grpc+proto, optional
 * grpc-encoding and grpc-timeout, followed by caller metadata entries.
 * Server response headers add :status 200, content-type, optional
 * grpc-encoding, followed by caller metadata. Server trailers are the caller's
 * flattened metadata entries (normally including grpc-status/grpc-message).
 * The transport is borrowed by the client/server endpoint (free it separately).
 */

typedef int64_t angrpc_grpc_client;
typedef int64_t angrpc_grpc_server;

angrpc_grpc_client angrpc_grpc_client_new(angrpc_transport *transport);
void angrpc_grpc_client_free(angrpc_grpc_client h);
int angrpc_grpc_client_start(angrpc_grpc_client h);
int angrpc_grpc_client_feed(angrpc_grpc_client h, const uint8_t *wire,
                            size_t len, size_t *consumed);
int angrpc_grpc_client_drain(angrpc_grpc_client h, uint8_t *out, size_t cap,
                             size_t *out_len);
int angrpc_grpc_client_open_call(angrpc_grpc_client h, const char *path,
                                 size_t path_len, const char *authority,
                                 size_t authority_len, const uint8_t *meta,
                                 size_t meta_len, uint32_t rpc_type,
                                 uint32_t encoding, uint64_t timeout_ns,
                                 uint64_t now_ns, uint64_t *out_stream_id);
int angrpc_grpc_client_send_message(angrpc_grpc_client h, uint64_t stream_id,
                                    const uint8_t *msg, size_t len);
int angrpc_grpc_client_close_send(angrpc_grpc_client h, uint64_t stream_id);
int angrpc_grpc_client_cancel(angrpc_grpc_client h, uint64_t stream_id);
int angrpc_grpc_client_check_deadlines(angrpc_grpc_client h, uint64_t now_ns,
                                       uint64_t *out_expired);
int angrpc_grpc_client_ping(angrpc_grpc_client h, uint64_t opaque);
/* Returns 1 and pops one PING event, or 0 when the queue is empty. */
int angrpc_grpc_client_poll_ping(angrpc_grpc_client h, uint64_t *out_opaque,
                                 uint32_t *out_ack);
int angrpc_grpc_client_get_call(angrpc_grpc_client h, uint64_t stream_id,
                                int64_t *out_call);
uint64_t angrpc_grpc_client_stream_count(angrpc_grpc_client h);

enum angrpc_grpc_server_event_kind {
    ANGRPC_GRPC_SERVER_EV_NEW_CALL = 1,
    ANGRPC_GRPC_SERVER_EV_DATA = 2,
    ANGRPC_GRPC_SERVER_EV_REQUEST_END = 3,
    ANGRPC_GRPC_SERVER_EV_RESET = 4,
    ANGRPC_GRPC_SERVER_EV_ERROR = 5
};

typedef struct angrpc_grpc_server_event {
    uint32_t kind;
    uint32_t flags; /* bit0: end_stream (DATA) */
    uint64_t stream_id;
    uint64_t error_code;
    int64_t call; /* borrowed angrpc_call handle, or 0 */
} angrpc_grpc_server_event;

angrpc_grpc_server angrpc_grpc_server_new(angrpc_transport *transport);
void angrpc_grpc_server_free(angrpc_grpc_server h);
int angrpc_grpc_server_set_method_type(angrpc_grpc_server h, const char *path,
                                       size_t path_len, uint32_t rpc_type);
int angrpc_grpc_server_start(angrpc_grpc_server h);
int angrpc_grpc_server_feed(angrpc_grpc_server h, const uint8_t *wire,
                            size_t len, size_t *consumed);
int angrpc_grpc_server_drain(angrpc_grpc_server h, uint8_t *out, size_t cap,
                             size_t *out_len);
int angrpc_grpc_server_next_event(angrpc_grpc_server h,
                                  angrpc_grpc_server_event *out);
int angrpc_grpc_server_send_response_headers(angrpc_grpc_server h,
                                             uint64_t stream_id,
                                             uint32_t encoding,
                                             const uint8_t *meta,
                                             size_t meta_len);
int angrpc_grpc_server_send_trailers_only(angrpc_grpc_server h,
                                          uint64_t stream_id,
                                          const uint8_t *trailers_meta,
                                          size_t trailers_len);
int angrpc_grpc_server_send_message(angrpc_grpc_server h, uint64_t stream_id,
                                    const uint8_t *msg, size_t len,
                                    uint32_t encoding);
int angrpc_grpc_server_send_trailers(angrpc_grpc_server h, uint64_t stream_id,
                                     const uint8_t *trailers_meta,
                                     size_t trailers_len);
int angrpc_grpc_server_get_call(angrpc_grpc_server h, uint64_t stream_id,
                                int64_t *out_call);

#ifdef __cplusplus
}
#endif

#endif /* ANGRPC_H2_H */
