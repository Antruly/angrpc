// Minimal real-socket h2c gRPC server harness for external HTTP/2 client
// interop testing (curl --http2-prior-knowledge built with nghttp2).
// Uses the repository transport adapter (libanhttp2) + gRPC-over-H2 server
// helpers over POSIX sockets; not a production server.

#include "angrpc.h"
#include "angrpc_h2.h"
#include "angrpc_transport.h"

#include <arpa/inet.h>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <unordered_set>
#include <vector>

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

static std::string event_data(int64_t call, uint64_t idx) {
    int64_t len = angrpc_call_event_len(call, idx);
    if (len <= 0) return std::string();
    std::string s((size_t)len, '\0');
    size_t n = 0;
    angrpc_call_event_data(call, idx, (uint8_t *)&s[0], (size_t)len, &n);
    s.resize(n);
    return s;
}

struct Conn {
    int fd = -1;
    SSL *ssl = nullptr;
};

static bool write_all(Conn *c, const uint8_t *p, size_t n) {
    while (n > 0) {
        ssize_t w = c->ssl ? SSL_write(c->ssl, p, (int)n)
                           : ::write(c->fd, p, n);
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

static ssize_t read_some(Conn *c, uint8_t *buf, size_t cap) {
    if (c->ssl) {
        int r = SSL_read(c->ssl, buf, (int)cap);
        return r;
    }
    return ::read(c->fd, buf, cap);
}

static int handle_connection(Conn *conn) {
    int cfd = conn->fd;
    angrpc_transport_options opt{};
    angrpc_transport *tp = nullptr;
    if (angrpc_transport_anhttp2_create(1, &opt, &tp) != 0) return -1;
    angrpc_grpc_server srv = angrpc_grpc_server_new(tp);
    if (!srv) { angrpc_transport_free(tp); return -1; }
    const char *p1 = "/benchmark.BenchmarkService/GetSum";
    const char *p2 = "/test.Echo/Echo";
    const char *p3 = "/test.Error/Error";
    angrpc_grpc_server_set_method_type(srv, p1, strlen(p1), 0);
    angrpc_grpc_server_set_method_type(srv, p2, strlen(p2), 0);
    angrpc_grpc_server_set_method_type(srv, p3, strlen(p3), 0);
    angrpc_grpc_server_start(srv);

    auto drain = [&]() -> bool {
        uint8_t buf[32768];
        for (;;) {
            size_t need = 0;
            if (angrpc_grpc_server_drain(srv, nullptr, 0, &need) != 0 || need == 0)
                break;
            std::vector<uint8_t> tmp(need);
            size_t got = 0;
            if (angrpc_grpc_server_drain(srv, tmp.data(), tmp.size(), &got) != 0 ||
                got == 0)
                break;
            if (!write_all(conn, tmp.data(), got)) return false;
            if (got < need) break;
        }
        (void)buf;
        return true;
    };

    std::unordered_set<uint64_t> responded;
    dialog:
    while (true) {
        if (!drain()) break;
        angrpc_grpc_server_event ev;
        while (angrpc_grpc_server_next_event(srv, &ev) > 0) {
            if (ev.kind != ANGRPC_GRPC_SERVER_EV_REQUEST_END) continue;
            if (responded.count(ev.stream_id)) continue;
            int64_t call = ev.call;
            std::string path;
            for (int64_t i = 0; i < angrpc_call_event_count(call); i++) {
                if (angrpc_call_event_type(call, (uint64_t)i) == 1) {
                    std::string hm = event_data(call, (uint64_t)i);
                    meta_get(hm, ":path", &path);
                    break;
                }
            }
            std::string last;
            for (int64_t i = 0; i < angrpc_call_event_count(call); i++) {
                if (angrpc_call_event_type(call, (uint64_t)i) == 3)
                    last = event_data(call, (uint64_t)i);
            }
            std::string trailers =
                pack_meta({{"grpc-status", "0"}, {"x-tail", "ok"}});
            if (path == p1) {
                std::string hdr = pack_meta({{"x-server", "angrpc"}});
                int rc = angrpc_grpc_server_send_response_headers(
                    srv, ev.stream_id, 0, (const uint8_t *)hdr.data(), hdr.size());
                if (rc == 0) {
                    const uint8_t reply[] = {0x08, 0x07};
                    rc = angrpc_grpc_server_send_message(srv, ev.stream_id, reply,
                                                         sizeof reply, 0);
                }
                if (rc == 0)
                    rc = angrpc_grpc_server_send_trailers(
                        srv, ev.stream_id, (const uint8_t *)trailers.data(),
                        trailers.size());
                if (rc != 0)
                    std::fprintf(stderr, "server reply rc=%d\n", rc);
                responded.insert(ev.stream_id);
            } else if (path == p2) {
                std::string hdr = pack_meta({{"x-echo", "1"}});
                int rc = angrpc_grpc_server_send_response_headers(
                    srv, ev.stream_id, 0, (const uint8_t *)hdr.data(), hdr.size());
                if (rc == 0)
                    rc = angrpc_grpc_server_send_message(
                        srv, ev.stream_id, (const uint8_t *)last.data(),
                        last.size(), 0);
                if (rc == 0)
                    rc = angrpc_grpc_server_send_trailers(
                        srv, ev.stream_id, (const uint8_t *)trailers.data(),
                        trailers.size());
                if (rc != 0)
                    std::fprintf(stderr, "server echo rc=%d\n", rc);
                responded.insert(ev.stream_id);
            } else if (path == p3) {
                std::string det("\x08\x05\x12\x07missing", 11);
                std::string meta = pack_meta({
                    {"grpc-status", "5"},
                    {"grpc-message", "not%20found"},
                    {"grpc-status-details-bin", b64_encode(det)},
                });
                int rc = angrpc_grpc_server_send_trailers_only(
                    srv, ev.stream_id, (const uint8_t *)meta.data(), meta.size());
                if (rc != 0)
                    std::fprintf(stderr, "server error reply rc=%d\n", rc);
                responded.insert(ev.stream_id);
            } else {
                std::string meta = pack_meta({{"grpc-status", "12"},
                                              {"grpc-message", "unimplemented"}});
                angrpc_grpc_server_send_trailers_only(
                    srv, ev.stream_id, (const uint8_t *)meta.data(), meta.size());
                responded.insert(ev.stream_id);
            }
        }
        if (!drain()) break;
        struct pollfd pfd;
        pfd.fd = cfd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 10000);
        if (pr <= 0) break;
        if (pfd.revents & (POLLHUP | POLLERR)) {
            // drain remaining once before exit
            uint8_t tmp[4096];
            ssize_t n = read_some(conn, tmp, sizeof tmp);
            if (n <= 0) break;
            size_t used = 0;
            angrpc_grpc_server_feed(srv, tmp, (size_t)n, &used);
            continue;
        }
        uint8_t buf[16384];
        ssize_t n = read_some(conn, buf, sizeof buf);
        if (n <= 0) break;
        size_t pos = 0;
        while (pos < (size_t)n) {
            size_t used = 0;
            int frc = angrpc_grpc_server_feed(srv, buf + pos, (size_t)n - pos, &used);
            pos += used ? used : ((size_t)n - pos);
            if (frc != 0) {
                // keep pumping events; connection errors end the connection
                if (frc == ANGRPC_TRANSPORT_ERR_PROTOCOL) goto done_conn;
                break;
            }
        }
        if (!drain()) break;
    }
done_conn:
    (void)0;
    angrpc_grpc_server_free(srv);
    angrpc_transport_free(tp);
    return 0;
}

static int h2_alpn_select(SSL *, const unsigned char **out,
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

int main(int argc, char **argv) {
    uint16_t port = 0;
    if (argc > 1) port = (uint16_t)std::atoi(argv[1]);
    const char *cert_path = nullptr;
    const char *key_path = nullptr;
    for (int i = 2; i + 2 < argc; i++) {
        if (std::strcmp(argv[i], "--tls") == 0) {
            cert_path = argv[i + 1];
            key_path = argv[i + 2];
        }
    }
    SSL_CTX *sctx = nullptr;
    if (cert_path && key_path) {
        sctx = SSL_CTX_new(TLS_server_method());
        if (!sctx ||
            SSL_CTX_use_certificate_file(sctx, cert_path, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_use_PrivateKey_file(sctx, key_path, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(sctx) != 1) {
            std::fprintf(stderr, "tls setup failed\n");
            return 1;
        }
        SSL_CTX_set_alpn_select_cb(sctx, h2_alpn_select, nullptr);
    }
    std::signal(SIGPIPE, SIG_IGN);
    int lfd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { std::perror("socket"); return 1; }
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::bind(lfd, (sockaddr *)&addr, sizeof addr) != 0) {
        std::perror("bind");
        return 1;
    }
    socklen_t alen = sizeof addr;
    if (::getsockname(lfd, (sockaddr *)&addr, &alen) != 0) {
        std::perror("getsockname");
        return 1;
    }
    if (::listen(lfd, 8) != 0) { std::perror("listen"); return 1; }
    std::printf("PORT %u\n", (unsigned)ntohs(addr.sin_port));
    std::fflush(stdout);
    int handled = 0;
    while (handled < 16) {
        struct pollfd pfd;
        pfd.fd = lfd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 30000);
        if (pr <= 0) break;
        int cfd = ::accept(lfd, nullptr, nullptr);
        if (cfd < 0) break;
        Conn conn;
        conn.fd = cfd;
        if (sctx) {
            conn.ssl = SSL_new(sctx);
            if (!conn.ssl) { ::close(cfd); break; }
            SSL_set_fd(conn.ssl, cfd);
            if (SSL_accept(conn.ssl) != 1) {
                SSL_free(conn.ssl);
                ::close(cfd);
                continue;
            }
        }
        handle_connection(&conn);
        if (conn.ssl) {
            SSL_shutdown(conn.ssl);
            SSL_free(conn.ssl);
        }
        ::close(cfd);
        handled++;
    }
    ::close(lfd);
    if (sctx) SSL_CTX_free(sctx);
    return 0;
}
