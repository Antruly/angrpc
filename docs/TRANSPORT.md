# Transport-neutral interface and anhttp2 HTTP/2 adapter

angrpc's protocol and call layers remain sans-IO and do not open sockets, bind
ports, run an event loop, or perform TLS. This repository additionally ships a
small transport-neutral C ABI and one HTTP/2 implementation for end-to-end
verification:

- `include/angrpc_transport.h` — transport-neutral stream interface
  (`send_headers`, `send_data`, `reset_stream`, `ping`, `feed`/`drain` wire
  bytes, `poll_event` for HEADERS/DATA/RST_STREAM/PING), plus
  `angrpc_transport_anhttp2_create()` and dispatch helpers.
- `src/transport/angrpc_transport.cpp` — adapter backed by the baseline
  `libanhttp2.so` bidirectional connection driver (commit `453f55c`). It uses
  only the published anhttp2 C ABI (`anhttp2_conn_*`): SETTINGS handshake and
  ACK, HPACK via the driver, HEADERS/CONTINUATION, flow-controlled DATA,
  WINDOW_UPDATE replenishment, RST_STREAM, PING/ACK and event materialization.
  Incoming bytes are buffered in the adapter and fed to anhttp2 as the 24-byte
  server preface followed by complete HTTP/2 frames; this avoids relying on
  cross-feed partial-frame state in the baseline library.
- `include/angrpc_h2.h` + `src/transport/angrpc_grpc_h2.cpp` — reusable
  gRPC-over-H2 client and server session helpers on top of the transport
  interface and the full angrpc call handle:
  - client `open_call` emits `:method POST`, `:scheme http`, `:path`,
    `:authority`, `te: trailers`, `content-type: application/grpc+proto`,
    optional `grpc-encoding`/`grpc-timeout` and caller metadata, validates
    them through `angrpc_call_begin_request`, supports `send_message`,
    half-close (`close_send` sends an empty DATA with END_STREAM), `cancel` and
    `check_deadlines` (both emit RST_STREAM CANCEL), keepalive PING and PING
    ACK observation, and exposes the borrowable call handle for event/status
    inspection.
  - server creates a call per HTTP/2 stream using request-header validation and
    the configured method type (default bidi), feeds DATA/end-stream/RST into
    the call, emits NEW_CALL/DATA/REQUEST_END/RESET/ERROR events, and replies
    with `send_response_headers`, `send_message` (identity/gzip/deflate),
    `send_trailers` or `send_trailers_only`. Trailers are sent as a final
    HEADERS block with END_STREAM; a missing `grpc-status` is not invented.
- `tests/h2/h2_e2e.cpp` — in-memory wire pump covering all four RPC shapes,
  metadata (ASCII and `-bin`), gzip request + deflate response, trailers-only
  error with `grpc-status-details-bin`, deadline expiry and explicit cancel
  with RST_STREAM(CANCEL) propagation, a 300 KiB message with 32 KiB initial
  windows (multi-frame DATA + WINDOW_UPDATE flow control), 8 concurrently
  multiplexed streams, and keepalive PING/ACK. **276 checks, 0 failures.**
- `tests/h2/h2_server.cpp` + `tests/h2/curl_h2_test.py` — real POSIX socket
  h2c server harness (no libuv/libuvcpp) exercised by an independent HTTP/2
  client implementation: `curl 8.5.0` linked with `nghttp2/1.59.0`. It checks
  `HTTP/2 200`, decoded headers, trailers (`grpc-status`, `grpc-message`,
  `grpc-status-details-bin`), raw gRPC response framing bytes, a 130,000-byte
  echo frame over HTTP/2 flow control, and an unimplemented-method trailer
  status. **21 checks, 0 failures.**

## Running

```sh
make transport-lib   # build/libangrpc_transport.so (ANHTTP2_DIR=/home/zwy/projects/anhttp2)
make h2-test         # h2_e2e + curl_h2_test.py
```

`ANHTTP2_DIR` defaults to `/home/zwy/projects/anhttp2` and must contain
`include/anhttp2.h` and `build/libanhttp2.so` (`453f55c`, the revision whose
driver API is documented in that repository).

## Independent interop status

No independent gRPC implementation is installed on this host (`grpc_cpp_plugin`,
`grpc_python_plugin`, `go`, and Python `grpc` are absent). The end-to-end
verification therefore consists of:

1. the in-memory and socket loopback tests through libanhttp2 (above), and
2. independent HTTP/2 protocol interoperability with curl/nghttp2 against the
   raw gRPC framing bytes (headers, DATA, trailers, status/message/details,
   flow control >64 KiB).

It does **not** claim wire-level interoperability with a gRPC C++/Go/Python
implementation in this environment.

## Boundaries

- h2c only in the shipped adapter and harness; TLS is outside the library and
  would be supplied by a TLS socket/transport layer around `feed`/`drain`.
- No server push, retries/hedging, interceptors, load balancing, health
  checking, reflection or generated service stubs.
- `angrpc_transport_*` is a test/sample transport integration; the core
  AnLang library and `libangrpc.so` have no dependency on anhttp2 or sockets.
