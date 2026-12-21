#!/usr/bin/env python3
"""Independent HTTP/2 interop checks for the h2c gRPC server harness using
curl linked against nghttp2 (no independent gRPC implementation is installed
on this host; curl validates HTTP/2 framing/HPACK/DATA/trailers/flow control
against the raw gRPC wire format)."""
from __future__ import annotations

import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SERVER = ROOT / "build" / "h2_server"
STATS = {"checks": 0, "failures": []}


def ok(cond, msg):
    STATS["checks"] += 1
    if not cond:
        STATS["failures"].append(msg)
        print("FAIL:", msg)


def make_frame(payload: bytes) -> bytes:
    return b"\x00" + struct.pack(">I", len(payload)) + payload


def run_curl(port: int, path: str, body_path: Path):
    trace = tempfile.NamedTemporaryFile(prefix="curl_trace_", delete=False)
    trace.close()
    cmd = [
        "curl", "-sS", "--http2-prior-knowledge", "-D", "-", "-o",
        str(body_path) + ".out", "-X", "POST",
        "-H", "content-type: application/grpc", "-H", "te: trailers",
        "--data-binary", "@" + str(body_path),
        f"http://127.0.0.1:{port}{path}",
    ]
    proc = subprocess.run(cmd, capture_output=True, timeout=20)
    return proc, trace.name


def main():
    if not SERVER.exists():
        sys.exit(f"missing {SERVER}; run `make build/h2_server`")
    srv = subprocess.Popen([str(SERVER)], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, text=True)
    try:
        line = srv.stdout.readline().strip()
        if not line.startswith("PORT "):
            sys.exit(f"server did not report PORT: {line!r} stderr={srv.stderr.read()}")
        port = int(line.split()[1])
        ver = subprocess.run(["curl", "--version"], capture_output=True,
                             text=True).stdout.splitlines()[0]
        print("independent peer:", ver)

        def headers_of(raw: bytes) -> list[str]:
            text = raw.decode("latin1").replace("\r\n", "\n")
            return [ln.strip().lower() for ln in text.split("\n") if ln.strip()]

        with tempfile.TemporaryDirectory(prefix="curl_h2_") as td:
            tdir = Path(td)
            # 1. Unary GetSum with headers/trailers/status.
            req = tdir / "getsum.bin"
            out = tdir / "getsum.out"
            req.write_bytes(make_frame(b"\x08\x03\x10\x04"))
            proc = subprocess.run([
                "curl", "-sS", "--http2-prior-knowledge", "-D", "-", "-o", str(out),
                "-X", "POST", "-H", "content-type: application/grpc",
                "-H", "te: trailers", "--data-binary", "@" + str(req),
                f"http://127.0.0.1:{port}/benchmark.BenchmarkService/GetSum",
            ], capture_output=True, timeout=20)
            ok(proc.returncode == 0, f"curl GetSum exit {proc.returncode}: {proc.stderr[:200]!r}")
            hdrs = headers_of(proc.stdout)
            ok(any(h.startswith("http/2 200") for h in hdrs),
               f"GetSum HTTP/2 200: {hdrs[:3]}")
            ok("content-type: application/grpc+proto" in hdrs, "GetSum content-type")
            ok("x-server: angrpc" in hdrs, "GetSum x-server header")
            ok("grpc-status: 0" in hdrs, "GetSum grpc-status trailer")
            ok("x-tail: ok" in hdrs, "GetSum x-tail trailer")
            body = out.read_bytes()
            ok(body == make_frame(b"\x08\x07"),
               f"GetSum raw gRPC response frame {body.hex()}")

            # 2. Large echo (>64 KiB HTTP/2 flow control) raw frame equality.
            payload = bytes((i * 37) & 0xFF for i in range(130000))
            frm = make_frame(payload)
            req2 = tdir / "echo.bin"
            out2 = tdir / "echo.out"
            req2.write_bytes(frm)
            proc = subprocess.run([
                "curl", "-sS", "--http2-prior-knowledge", "-D", "-", "-o", str(out2),
                "-X", "POST", "-H", "content-type: application/grpc",
                "-H", "te: trailers", "--data-binary", "@" + str(req2),
                f"http://127.0.0.1:{port}/test.Echo/Echo",
            ], capture_output=True, timeout=30)
            ok(proc.returncode == 0, f"curl Echo exit {proc.returncode}: {proc.stderr[:200]!r}")
            hdrs2 = headers_of(proc.stdout)
            ok(any(h.startswith("http/2 200") for h in hdrs2), "Echo HTTP/2 200")
            ok("x-echo: 1" in hdrs2, "Echo x-echo header")
            ok("grpc-status: 0" in hdrs2, "Echo grpc-status trailer")
            got = out2.read_bytes()
            ok(len(got) == len(frm) and got == frm,
               f"Echo 130000-byte raw frame equality ({len(got)} vs {len(frm)})")

            # 3. Trailers-Only error with grpc-message/details.
            req3 = tdir / "err.bin"
            out3 = tdir / "err.out"
            req3.write_bytes(make_frame(b"\x08\x01\x10\x02"))
            proc = subprocess.run([
                "curl", "-sS", "--http2-prior-knowledge", "-D", "-", "-o", str(out3),
                "-X", "POST", "-H", "content-type: application/grpc",
                "-H", "te: trailers", "--data-binary", "@" + str(req3),
                f"http://127.0.0.1:{port}/test.Error/Error",
            ], capture_output=True, timeout=20)
            ok(proc.returncode == 0, f"curl Error exit {proc.returncode}")
            hdrs3 = headers_of(proc.stdout)
            ok(any(h.startswith("http/2 200") for h in hdrs3), "Error HTTP/2 200")
            ok("grpc-status: 5" in hdrs3, "Error grpc-status 5")
            ok("grpc-message: not%20found" in hdrs3, "Error grpc-message")
            ok(any(h.startswith("grpc-status-details-bin:") for h in hdrs3),
               "Error details-bin trailer")
            ok(out3.read_bytes() == b"", "Error trailers-only empty body")

            # 4. Unknown method -> UNIMPLEMENTED trailers.
            req4 = tdir / "unimpl.bin"
            out4 = tdir / "unimpl.out"
            req4.write_bytes(make_frame(b"\x08\x01"))
            proc = subprocess.run([
                "curl", "-sS", "--http2-prior-knowledge", "-D", "-", "-o", str(out4),
                "-X", "POST", "-H", "content-type: application/grpc",
                "-H", "te: trailers", "--data-binary", "@" + str(req4),
                f"http://127.0.0.1:{port}/unknown.Service/Nope",
            ], capture_output=True, timeout=20)
            ok(proc.returncode == 0, f"curl Unknown exit {proc.returncode}")
            hdrs4 = headers_of(proc.stdout)
            ok("grpc-status: 12" in hdrs4, "Unknown method grpc-status 12")
            ok("grpc-message: unimplemented" in hdrs4,
               "Unknown method grpc-message")
    finally:
        srv.terminate()
        try:
            _, err = srv.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()
            _, err = srv.communicate()
        if err.strip():
            print("server stderr:", err.strip()[:500])

    # TLS 1.2/1.3 + ALPN h2 over a real loopback TCP socket (self-signed test
    # certificate; curl verifies HTTP/2 negotiation over TLS). Independent peer
    # remains curl/nghttp2, not a gRPC implementation.
    tls_srv = subprocess.Popen([
        str(SERVER), "0", "--tls", str(ROOT / "tests" / "h2" / "tls_cert.pem"),
        str(ROOT / "tests" / "h2" / "tls_key.pem"),
    ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        line = tls_srv.stdout.readline().strip()
        if not line.startswith("PORT "):
            sys.exit(f"TLS server did not report PORT: {line!r} "
                     f"stderr={tls_srv.stderr.read()}")
        tport = int(line.split()[1])
        with tempfile.TemporaryDirectory(prefix="curl_h2_tls_") as td:
            tdir = Path(td)
            req = tdir / "getsum.bin"
            out = tdir / "getsum.out"
            req.write_bytes(make_frame(b"\x08\x03\x10\x04"))
            proc = subprocess.run([
                "curl", "-sS", "-k", "--http2", "-D", "-", "-o", str(out),
                "-X", "POST", "-H", "content-type: application/grpc",
                "-H", "te: trailers", "--data-binary", "@" + str(req),
                f"https://127.0.0.1:{tport}/benchmark.BenchmarkService/GetSum",
            ], capture_output=True, timeout=20)
            ok(proc.returncode == 0, f"curl TLS GetSum exit {proc.returncode}: {proc.stderr[:200]!r}")
            hdrs = headers_of(proc.stdout)
            ok(any(h.startswith("http/2 200") for h in hdrs),
               f"TLS GetSum HTTP/2 200: {hdrs[:3]}")
            ok("content-type: application/grpc+proto" in hdrs, "TLS GetSum content-type")
            ok("x-server: angrpc" in hdrs, "TLS GetSum x-server header")
            ok("grpc-status: 0" in hdrs, "TLS GetSum grpc-status trailer")
            ok("x-tail: ok" in hdrs, "TLS GetSum x-tail trailer")
            ok(out.read_bytes() == make_frame(b"\x08\x07"),
               f"TLS GetSum raw frame {out.read_bytes().hex()}")

            payload = bytes((i * 41) & 0xFF for i in range(100000))
            frm = make_frame(payload)
            req2 = tdir / "echo.bin"
            out2 = tdir / "echo.out"
            req2.write_bytes(frm)
            proc = subprocess.run([
                "curl", "-sS", "-k", "--http2", "-D", "-", "-o", str(out2),
                "-X", "POST", "-H", "content-type: application/grpc",
                "-H", "te: trailers", "--data-binary", "@" + str(req2),
                f"https://127.0.0.1:{tport}/test.Echo/Echo",
            ], capture_output=True, timeout=30)
            ok(proc.returncode == 0, f"curl TLS Echo exit {proc.returncode}: {proc.stderr[:200]!r}")
            hdrs2 = headers_of(proc.stdout)
            ok(any(h.startswith("http/2 200") for h in hdrs2), "TLS Echo HTTP/2 200")
            ok("grpc-status: 0" in hdrs2, "TLS Echo grpc-status trailer")
            got = out2.read_bytes()
            ok(len(got) == len(frm) and got == frm,
               f"TLS Echo 100000-byte frame equality ({len(got)} vs {len(frm)})")

            req3 = tdir / "err.bin"
            out3 = tdir / "err.out"
            req3.write_bytes(make_frame(b"\x08\x01\x10\x02"))
            proc = subprocess.run([
                "curl", "-sS", "-k", "--http2", "-D", "-", "-o", str(out3),
                "-X", "POST", "-H", "content-type: application/grpc",
                "-H", "te: trailers", "--data-binary", "@" + str(req3),
                f"https://127.0.0.1:{tport}/test.Error/Error",
            ], capture_output=True, timeout=20)
            ok(proc.returncode == 0, f"curl TLS Error exit {proc.returncode}")
            hdrs3 = headers_of(proc.stdout)
            ok(any(h.startswith("http/2 200") for h in hdrs3), "TLS Error HTTP/2 200")
            ok("grpc-status: 5" in hdrs3, "TLS Error grpc-status 5")
            ok(out3.read_bytes() == b"", "TLS Error trailers-only empty body")
    finally:
        tls_srv.terminate()
        try:
            _, err = tls_srv.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            tls_srv.kill()
            _, err = tls_srv.communicate()
        if err.strip():
            print("TLS server stderr:", err.strip()[:500])
    print(f"curl_h2_test: {STATS['checks']} checks, {len(STATS['failures'])} failures")
    return 1 if STATS["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
