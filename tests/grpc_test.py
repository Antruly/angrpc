#!/usr/bin/env python3
"""gRPC protocol-layer differential/spec tests for angrpc."""
from __future__ import annotations

import base64
import gzip
import math
import random
import re
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

from testutil import (BUILD_DIR, ROOT, anlang_env, build_anl, generate_schemas,
                      load_schema_pool, ensure_proto_importable, ensure_runtime_archive)

ensure_proto_importable()

DRIVER = BUILD_DIR / "grpc_driver"

GERR_OK = 0
GERR_FLAG = 1
GERR_FRAME_SIZE = 2
GERR_ENCODING = 3
GERR_COMPRESS_FLAG = 4
GERR_DECOMPRESS = 5
GERR_DECOMPRESSED_SIZE = 6
GERR_TRUNCATED = 7
GERR_META_NAME = 8
GERR_META_VALUE = 9
GERR_META_BASE64 = 10
GERR_META_DUP = 11
GERR_HTTP_STATUS = 12
GERR_CONTENT_TYPE = 13
GERR_STATE = 14
GERR_TRAILERS = 15
GERR_TIMEOUT = 16
GERR_MESSAGE_SIZE = 17
GERR_MISSING_TE = 18
GERR_PSEUDO = 19
GERR_STATUS_DETAILS = 20
GERR_ARG = 21

STATS = {"checks": 0, "failures": []}


def ok(cond, msg):
    STATS["checks"] += 1
    if not cond:
        STATS["failures"].append(msg)
        if len(STATS["failures"]) <= 25:
            print("FAIL:", msg)


def build_driver():
    srcs = [ROOT / "src" / n for n in ("grpc_frame.anl", "grpc_status.anl", "grpc_meta.anl",
                                       "grpc_headers.anl", "grpc_call.anl")]
    newest = max([(ROOT / "tests" / "grpc_driver.anl").stat().st_mtime] + [p.stat().st_mtime for p in srcs])
    if not DRIVER.exists() or DRIVER.stat().st_mtime < newest:
        build_anl(ROOT / "tests" / "grpc_driver.anl", DRIVER)


def run_driver(args, payload: bytes) -> str:
    build_driver()
    with tempfile.NamedTemporaryFile(prefix="grpc_case_", suffix=".bin", delete=False) as f:
        f.write(payload)
        path = Path(f.name)
    try:
        proc = subprocess.run([str(DRIVER)] + [str(a) for a in args] + [str(path)],
                              capture_output=True, text=True, env=anlang_env(), cwd=str(ROOT))
    finally:
        path.unlink(missing_ok=True)
    if proc.returncode != 0:
        raise RuntimeError(f"grpc_driver {args} failed ({proc.returncode}): {proc.stderr}\n{proc.stdout[:2000]}")
    return proc.stdout


def pack_meta(pairs) -> bytes:
    out = bytearray()
    for n, v in pairs:
        if isinstance(n, str):
            n = n.encode()
        if isinstance(v, str):
            v = v.encode()
        out += struct.pack("<I", len(n)) + n + struct.pack("<I", len(v)) + v
    return bytes(out)


def pack_cases(cases: list[bytes]) -> bytes:
    return struct.pack("<I", len(cases)) + b"".join(struct.pack("<I", len(c)) + c for c in cases)


def pack_raw_cases(cases: list[bytes]) -> bytes:
    return struct.pack("<I", len(cases)) + b"".join(cases)


def parse_status_line(line: str) -> dict:
    toks = line.split()
    # case <i> code <c> raw <...> ...
    d = {}
    for k in range(2, len(toks) - 1, 2):
        d[toks[k]] = toks[k + 1]
    def num(x): return int(x)
    def flag(x): return x == "1"
    def hx(x): return b"" if x == "-" else bytes.fromhex(x)
    return {
        "code": num(d["code"]), "raw": num(d["raw"]), "hs": flag(d["hs"]),
        "err": num(d["err"]), "hm": flag(d["hm"]), "msg": hx(d["msg"]),
        "hd": flag(d["hd"]), "dok": flag(d["dok"]), "dcode": num(d["dcode"]),
        "hdc": flag(d["hdc"]), "dmsg": hx(d["dmsg"]), "hdm": flag(d["hdm"]),
        "cons": flag(d["cons"]), "det": hx(d["det"]),
    }


# ---------------------------------------------------------------------------
# Framing
# ---------------------------------------------------------------------------

def ref_frame_flag(enc: int) -> int:
    return 0 if enc == 0 else 1


def make_frames(msgs: list[bytes], enc: int) -> bytes:
    out = bytearray()
    for m in msgs:
        if enc == 0:
            payload = m
            flag = 0
        elif enc == 1:
            payload = gzip.compress(m, mtime=0)
            flag = 1
        else:
            payload = zlib.compress(m)
            flag = 1
        out += bytes([flag]) + struct.pack(">I", len(payload)) + payload
    return bytes(out)


def parse_frames_output(out: str):
    cases = []
    cur = None
    for line in out.splitlines():
        if line.startswith("case "):
            cur = {"feeds": [], "events": [], "end": None, "bad_parser": False}
            cases.append(cur)
        elif line.startswith("feed "):
            t = line.split()
            cur["feeds"].append(int(t[3]))
        elif line.startswith("ev "):
            t = line.split()
            # ev type seq code comp decl len hex
            cur["events"].append((int(t[1]), int(t[2]), int(t[3]), int(t[4]), int(t[5]),
                                  int(t[6]), b"" if t[7] == "-" else bytes.fromhex(t[7])))
        elif line.startswith("end "):
            cur["end"] = int(line.split()[1])
        elif line == "bad_parser":
            cur["bad_parser"] = True
    return cases


def split_cases(streams: list[bytes], splits: list[int]) -> list[bytes]:
    cases = []
    for data in streams:
        if splits[0] == 0:  # whole
            cases.append(struct.pack("<I", 1) + struct.pack("<I", len(data)) + data)
        elif splits[0] == 1:  # byte-wise
            chunks = [data[i:i + 1] for i in range(len(data))]
            cases.append(struct.pack("<I", len(chunks)) + b"".join(struct.pack("<I", len(c)) + c for c in chunks))
        else:
            step = splits[0]
            chunks = [data[i:i + step] for i in range(0, len(data), step)]
            if not chunks:
                chunks = [b""]
            cases.append(struct.pack("<I", len(chunks)) + b"".join(struct.pack("<I", len(c)) + c for c in chunks))
    return cases


def run_frames(enc: int, maxf: int, maxm: int, strict: int, cases: list[bytes]):
    out = run_driver(["frames", enc, maxf, maxm, strict], pack_raw_cases(cases))
    return parse_frames_output(out)


def test_frames():
    rng = random.Random(0xF4A3E)
    # --- encode ---
    msgs = [b"", b"hello", b"\x00\xff" * 17, bytes(rng.randrange(256) for _ in range(777))]
    enc_cases = []
    for enc in (0, 1, 2):
        for m in msgs:
            enc_cases.append(struct.pack("<II", enc, len(m)) + m)
    raw = struct.pack("<I", len(enc_cases)) + b"".join(enc_cases)
    out = run_driver(["encode"], raw)
    idx = 0
    for enc in (0, 1, 2):
        for m in msgs:
            mo = re.search(rf"^case {idx} enc (\S+) size (\d+)$", out, re.M)
            ok(mo is not None, f"encode missing case {idx}")
            if mo:
                enc_hex, size = mo.group(1), int(mo.group(2))
                b = b"" if enc_hex == "-" else bytes.fromhex(enc_hex)
                ok(len(b) == size, f"encode size mismatch case {idx}")
                ok(len(b) >= 5, f"encode too short case {idx}")
                flag = b[0]
                plen = struct.unpack(">I", b[1:5])[0]
                payload = b[5:]
                ok(plen == len(payload), f"encode length mismatch case {idx}")
                if enc == 0:
                    ok(flag == 0 and payload == m, f"identity encode mismatch case {idx}")
                elif enc == 1:
                    ok(flag == 1, f"gzip flag case {idx}")
                    ok(gzip.decompress(payload) == m, f"gzip payload mismatch case {idx}")
                else:
                    ok(flag == 1, f"deflate flag case {idx}")
                    ok(zlib.decompress(payload) == m, f"deflate payload mismatch case {idx}")
            idx += 1

    # --- valid incremental frames + split invariance ---
    for enc in (0, 1, 2):
        stream_msgs = [b"", b"a", b"hello world", bytes((i * 7) & 255 for i in range(3000)), b"end"]
        stream = make_frames(stream_msgs, enc)
        expected_events = []
        for seq, m in enumerate(stream_msgs):
            decl = len(m)  # compressed frames declare compressed size, not original!
            expected_events.append(("start", seq))
        splits_list = [[0], [1], [2], [3], [5], [7], [16], [64]]
        all_events = []
        for sp in splits_list:
            case = split_cases([stream], sp)[0]
            res = run_frames(enc, 1 << 20, 1 << 20, 1, [case])[0]
            ok(res["end"] == 0, f"frames enc={enc} split={sp} end={res['end']}")
            payloads = [e[6] for e in res["events"] if e[0] == 2]
            ok(payloads == stream_msgs, f"frames enc={enc} split={sp} payload mismatch")
            # Each message has a start and a complete event with matching seq.
            for seq, m in enumerate(stream_msgs):
                starts = [e for e in res["events"] if e[0] == 1 and e[1] == seq]
                comps = [e for e in res["events"] if e[0] == 2 and e[1] == seq]
                ok(len(starts) == 1 and len(comps) == 1, f"event pair enc={enc} seq={seq}")
                if comps:
                    ok(comps[0][2] == 0 and comps[0][3] == (0 if enc == 0 else 1),
                       f"complete flags enc={enc} seq={seq}")
                    ok(comps[0][5] == len(m), f"complete len enc={enc} seq={seq}")
            all_events.append(res["events"])
        ok(all(e == all_events[0] for e in all_events), f"split invariance events enc={enc}")

    # --- framing errors ---
    def frame(flag, payload):
        return bytes([flag]) + struct.pack(">I", len(payload)) + payload

    err_cases = [
        (0, frame(2, b"x"), 1),                        # invalid flag
        (0, frame(1, b"x"), GERR_COMPRESS_FLAG),       # compressed flag with identity
        (1, frame(0, b"x"), GERR_COMPRESS_FLAG),       # strict: encoding gzip but flag 0
        (1, frame(1, b"not gzip"), GERR_DECOMPRESS),   # corrupt gzip
        (0, frame(0, b"x" * 20), GERR_MESSAGE_SIZE),    # exceeds max_msg
        (0, b"\x00\x01", GERR_TRUNCATED),               # truncated header
        (0, b"\x00\x00\x00\x00\x05abc", GERR_TRUNCATED),  # truncated payload
        (1, frame(1, b""), GERR_DECOMPRESS),           # empty compressed payload
    ]
    for enc, data, expect in err_cases:
        maxf = 10 if expect == GERR_FRAME_SIZE else (1 << 20)
        maxm = 8 if expect in (GERR_MESSAGE_SIZE,) else (1 << 20)
        res = run_frames(enc, maxf, maxm, 1, [split_cases([data], [0])[0]])[0]
        ok(res["end"] == expect, f"error case enc={enc} expect={expect} got end={res['end']} events={res['events']}")
    # frame length limit
    data = frame(0, b"12345678901")
    res = run_frames(0, 10, 1 << 20, 1, [split_cases([data], [0])[0]])[0]
    ok(res["end"] == GERR_FRAME_SIZE, f"max_frame limit got {res['end']}")
    # compressed decompressed limit
    big = b"z" * 64
    data = frame(1, gzip.compress(big, mtime=0))
    res = run_frames(1, 1 << 20, 32, 1, [split_cases([data], [0])[0]])[0]
    ok(res["end"] == GERR_DECOMPRESSED_SIZE, f"decompressed limit got {res['end']}")
    # invalid encoding rejected at parser creation
    res = run_frames(3, 100, 100, 1, [split_cases([b""], [0])[0]])[0]
    ok(res["bad_parser"], "encoding=3 should fail parser creation")
    # non-strict mixed flags accepted
    mixed = frame(1, gzip.compress(b"abc", mtime=0)) + frame(0, b"def")
    res = run_frames(1, 1 << 20, 1 << 20, 0, [split_cases([mixed], [3])[0]])[0]
    ok(res["end"] == 0, f"non-strict mixed flags end={res['end']}")
    ok([e[6] for e in res["events"] if e[0] == 2] == [b"abc", b"def"], "non-strict mixed payloads")

    # --- fuzz against independent Python frame parser ---
    def ref_parse(data: bytes, enc: int, maxf: int, maxm: int, strict: int):
        pos = 0
        ev = []
        seq = 0
        while pos < len(data):
            if len(data) - pos < 5:
                ev.append((3, seq, GERR_TRUNCATED, 0, 0, 0, b""))
                return ev, GERR_TRUNCATED
            flag = data[pos]
            plen = struct.unpack(">I", data[pos + 1:pos + 5])[0]
            pos += 5
            if flag > 1:
                ev.append((3, seq, GERR_FLAG, 0, 0, 0, b""))
                return ev, GERR_FLAG
            if (flag == 1 and enc == 0) or (strict and flag == 0 and enc != 0):
                ev.append((3, seq, GERR_COMPRESS_FLAG, 0, 0, 0, b""))
                return ev, GERR_COMPRESS_FLAG
            if plen > maxf:
                ev.append((3, seq, GERR_FRAME_SIZE, 0, 0, 0, b""))
                return ev, GERR_FRAME_SIZE
            if flag == 0 and plen > maxm:
                ev.append((3, seq, GERR_MESSAGE_SIZE, 0, 0, 0, b""))
                return ev, GERR_MESSAGE_SIZE
            ev.append((1, seq, 0, flag, plen, 0, b""))
            if len(data) - pos < plen:
                ev.append((3, seq, GERR_TRUNCATED, flag, plen, 0, b""))
                return ev, GERR_TRUNCATED
            payload = data[pos:pos + plen]
            pos += plen
            if flag == 1:
                try:
                    if enc == 1:
                        out = gzip.decompress(payload)
                    else:
                        out = zlib.decompress(payload)
                except Exception:
                    ev.append((3, seq, GERR_DECOMPRESS, flag, plen, 0, b""))
                    return ev, GERR_DECOMPRESS
                if len(out) > maxm:
                    ev.append((3, seq, GERR_DECOMPRESSED_SIZE, flag, plen, 0, b""))
                    return ev, GERR_DECOMPRESSED_SIZE
            else:
                out = payload
            ev.append((2, seq, 0, flag, plen, len(out), out))
            seq += 1
        return ev, 0

    fuzz_cases = []
    fuzz_meta = []
    for _ in range(250):
        enc = rng.randrange(3)
        maxf = rng.choice([8, 32, 100, 1 << 16])
        maxm = rng.choice([4, 16, 64, 1 << 15])
        strict = rng.choice([0, 1])
        if rng.random() < 0.6:
            # Structured near-valid stream
            data = bytearray()
            for _ in range(rng.randrange(1, 4)):
                msg = bytes(rng.randrange(256) for _ in range(rng.randrange(0, 12)))
                if enc == 0:
                    pl = msg
                    fl = 0
                elif enc == 1:
                    pl = gzip.compress(msg, mtime=0)
                    fl = 1
                else:
                    pl = zlib.compress(msg)
                    fl = 1
                data += bytes([fl]) + struct.pack(">I", len(pl)) + pl
            data = bytearray(data)
            if rng.random() < 0.7:
                # mutate/truncate one byte
                k = rng.randrange(3)
                if k == 0 and data:
                    data[rng.randrange(len(data))] ^= 1 << rng.randrange(8)
                elif k == 1:
                    data = data[:rng.randrange(len(data) + 1)]
                else:
                    data.append(rng.randrange(256))
            data = bytes(data)
        else:
            data = bytes(rng.randrange(256) for _ in range(rng.randrange(0, 40)))
        chunks = []
        p = 0
        while p < len(data):
            n = rng.randrange(1, 8)
            chunks.append(data[p:p + n])
            p += n
        if not chunks:
            chunks = [b""]
        case = struct.pack("<I", len(chunks)) + b"".join(struct.pack("<I", len(c)) + c for c in chunks)
        fuzz_cases.append((enc, maxf, maxm, strict, case))
        fuzz_meta.append((data, enc, maxf, maxm, strict))
    # group by parser options for batch runs
    for opts in sorted(set((c[0], c[1], c[2], c[3]) for c in fuzz_cases)):
        sel = [i for i, c in enumerate(fuzz_cases) if (c[0], c[1], c[2], c[3]) == opts]
        res = run_frames(opts[0], opts[1], opts[2], opts[3], [fuzz_cases[i][4] for i in sel])
        for j, ci in enumerate(sel):
            data, enc, maxf, maxm, strict = fuzz_meta[ci]
            ref_ev, ref_end = ref_parse(data, enc, maxf, maxm, strict)
            got = res[j]
            if got["events"] != ref_ev or got["end"] != ref_end:
                ok(False, f"frame fuzz mismatch opts={opts} data={data.hex()} got={got} ref={(ref_ev, ref_end)}")
                break
            STATS["checks"] += 1


# ---------------------------------------------------------------------------
# Status / timeout / message codec
# ---------------------------------------------------------------------------

def run_status(cases: list[bytes], resolve=False):
    if resolve:
        payload = pack_raw_cases(cases)
    else:
        payload = struct.pack("<I", len(cases))
        for c in cases:
            payload += struct.pack("<I", len(c)) + c
    out = run_driver(["resolve" if resolve else "status"], payload)
    res = []
    for line in out.splitlines():
        if line.startswith("case "):
            res.append(parse_status_line(line))
    return res


def pb_varint(x: int) -> bytes:
    if x < 0:
        x &= (1 << 64) - 1
    out = bytearray()
    while x >= 0x80:
        out.append((x & 0x7F) | 0x80)
        x >>= 7
    out.append(x)
    return bytes(out)


def rpc_status_proto(code: int | None = None, msg: str | None = None) -> bytes:
    out = b""
    if code is not None:
        out += b"\x08" + pb_varint(code)
    if msg is not None:
        b = msg.encode()
        out += b"\x12" + pb_varint(len(b)) + b
    return out


def test_status():
    # statuses 0..16
    cases = [pack_meta([("grpc-status", str(i))]) for i in range(17)]
    res = run_status(cases)
    for i, r in enumerate(res):
        ok(r["code"] == i and r["raw"] == i and r["hs"] and r["err"] == 0, f"status {i}: {r}")
    # percent message
    cases = [
        pack_meta([("grpc-status", "3"), ("grpc-message", "hello%20world%21")]),
        pack_meta([("grpc-status", "5"), ("grpc-message", "%C3%A9")]),
        pack_meta([("grpc-status", "5"), ("grpc-message", "abc%zz%2")]),
        pack_meta([("grpc-status", "5"), ("grpc-message", "trail%")]),
    ]
    res = run_status(cases)
    ok(res[0]["msg"] == b"hello world!" and res[0]["hm"], f"percent msg: {res[0]}")
    ok(res[1]["msg"] == "é".encode(), f"percent utf8 msg: {res[1]}")
    ok(res[2]["msg"] == b"abc%zz%2", f"permissive invalid percent: {res[2]}")
    ok(res[3]["msg"] == b"trail%", f"trailing percent: {res[3]}")
    # missing / unknown / invalid status values
    cases = [
        pack_meta([("grpc-message", "only")]),
        pack_meta([("grpc-status", "17")]),
        pack_meta([("grpc-status", "99")]),
        pack_meta([("grpc-status", "abc")]),
        pack_meta([("grpc-status", "-1")]),
        pack_meta([("grpc-status", "00")]),
        pack_meta([("grpc-status", "0"), ("grpc-status", "5")]),
        pack_meta([("grpc-status", "0"), ("grpc-message", "a"), ("grpc-message", "b")]),
    ]
    res = run_status(cases)
    ok(not res[0]["hs"] and res[0]["code"] == 2 and res[0]["raw"] == -1 and res[0]["hm"], f"missing status: {res[0]}")
    ok(res[1]["hs"] and res[1]["raw"] == 17 and res[1]["code"] == 2 and res[1]["err"] == 0, f"unknown 17: {res[1]}")
    ok(res[2]["raw"] == 99 and res[2]["code"] == 2, f"unknown 99: {res[2]}")
    ok(res[3]["hs"] and res[3]["raw"] == -1 and res[3]["code"] == 2, f"invalid status: {res[3]}")
    ok(res[4]["raw"] == -1 and res[4]["code"] == 2, f"negative status: {res[4]}")
    ok(res[5]["code"] == 0 and res[5]["raw"] == 0, f"leading zero status: {res[5]}")
    ok(res[6]["err"] == GERR_META_DUP, f"duplicate status err: {res[6]}")
    ok(res[7]["err"] == GERR_META_DUP, f"duplicate message err: {res[7]}")
    # details-bin
    det_ok = base64.b64encode(rpc_status_proto(5, "not found")).decode()
    det_unpadded = det_ok.rstrip("=")
    det_badcode = base64.b64encode(rpc_status_proto(3, "x")).decode()
    cases = [
        pack_meta([("grpc-status", "5"), ("grpc-message", "nf"), ("grpc-status-details-bin", det_ok)]),
        pack_meta([("grpc-status", "5"), ("grpc-status-details-bin", det_unpadded)]),
        pack_meta([("grpc-status", "5"), ("grpc-status-details-bin", det_badcode)]),
        pack_meta([("grpc-status", "0"), ("grpc-status-details-bin", det_ok)]),
        pack_meta([("grpc-status", "5"), ("grpc-status-details-bin", "@@notbase64@@")]),
        pack_meta([("grpc-status", "5"), ("grpc-status-details-bin", base64.b64encode(b"\xff").decode())]),
        pack_meta([("grpc-status", "5"), ("grpc-status-details-bin", det_ok), ("grpc-status-details-bin", det_ok)]),
    ]
    res = run_status(cases)
    ok(res[0]["hd"] and res[0]["dok"] and res[0]["hdc"] and res[0]["dcode"] == 5 and
       res[0]["hdm"] and res[0]["dmsg"] == b"not found" and res[0]["cons"] and res[0]["err"] == 0, f"details ok: {res[0]}")
    ok(res[1]["dok"] and res[1]["cons"], f"details unpadded: {res[1]}")
    ok(res[2]["dok"] and not res[2]["cons"] and res[2]["err"] == GERR_STATUS_DETAILS, f"details contradict: {res[2]}")
    ok(res[3]["dok"] and not res[3]["cons"] and res[3]["err"] == GERR_STATUS_DETAILS, f"details with OK: {res[3]}")
    ok(res[4]["hd"] and not res[4]["dok"] and res[4]["err"] == GERR_META_BASE64, f"bad base64 details: {res[4]}")
    ok(not res[5]["dok"] and res[5]["err"] == GERR_STATUS_DETAILS, f"malformed details proto: {res[5]}")
    ok(res[6]["err"] == GERR_META_DUP, f"duplicate details: {res[6]}")

    # resolve: HTTP mapping and missing status rules
    def resolve_case(http_status, saw, meta):
        return struct.pack("<I", http_status) + bytes([1 if saw else 0]) + struct.pack("<I", len(meta)) + meta

    mapping = {400: 13, 401: 16, 403: 7, 404: 12, 429: 14, 502: 14, 503: 14, 504: 14,
               500: 2, 201: 2, 418: 2}
    rc = [resolve_case(200, True, pack_meta([("grpc-status", "0")])),
          resolve_case(200, True, pack_meta([("grpc-message", "x")])),
          resolve_case(200, False, b""),
          resolve_case(200, True, pack_meta([("grpc-status", "5"), ("grpc-message", "nope")]))]
    for hs, code in mapping.items():
        rc.append(resolve_case(hs, False, pack_meta([("grpc-status", "0")])))
    res = run_status(rc, resolve=True)
    ok(res[0]["code"] == 0 and res[0]["hs"], f"resolve ok: {res[0]}")
    ok(res[1]["code"] == 2 and not res[1]["hs"] and res[1]["hm"], f"resolve missing status w/ trailers: {res[1]}")
    ok(res[2]["code"] == 13 and not res[2]["hs"], f"resolve no trailers -> INTERNAL: {res[2]}")
    ok(res[3]["code"] == 5 and res[3]["msg"] == b"nope", f"resolve trailers code: {res[3]}")
    for k, (hs, code) in enumerate(mapping.items()):
        ok(res[4 + k]["code"] == code, f"http {hs} -> {code}, got {res[4+k]['code']}")


def run_timeout(cases: list[bytes]) -> list[dict]:
    out = run_driver(["timeout"], pack_raw_cases(cases))
    res = []
    for line in out.splitlines():
        if line.startswith("case "):
            t = line.split()
            d = {}
            if t[2] == "ok":
                d = {"ok": t[3] == "1", "ns": int(t[5]), "err": int(t[7]), "digits": int(t[9])}
            else:
                d = {"fmt": " ".join(t[3:])}
            res.append(d)
    return res


def test_timeout():
    parse_cases = [
        ("1S", 1_000_000_000), ("100m", 100_000_000), ("500u", 500_000),
        ("100n", 100), ("1H", 3_600_000_000_000), ("1M", 60_000_000_000),
        ("0n", 0), ("01S", 1_000_000_000), ("99999999n", 99_999_999),
        ("5124095H", 5124095 * 3_600_000_000_000),
    ]
    bad = ["", "S", "1s", "1.5S", "123456789n", "99999999H", "1X", "+1S", "-1S", " 1S"]
    cases = [b"\x00" + struct.pack("<I", len(s)) + s.encode() for s, _ in parse_cases]
    cases += [b"\x00" + struct.pack("<I", len(s)) + s.encode() for s in bad]
    res = run_timeout(cases)
    for i, (s, ns) in enumerate(parse_cases):
        ok(res[i]["ok"] and res[i]["ns"] == ns and res[i]["err"] == 0,
           f"timeout parse {s!r}: want {ns}, got {res[i]}")
    for j, s in enumerate(bad):
        r = res[len(parse_cases) + j]
        ok(not r["ok"] and r["err"] == GERR_TIMEOUT, f"timeout reject {s!r}: {r}")

    fmt_cases = [
        (0, "0n"), (1, "1n"), (999, "999n"), (1000, "1u"), (1500, "1u"),
        (999_999, "999u"), (1_000_000, "1m"), (123_456_789, "123m"),
        (1_000_000_000, "1S"), (60_000_000_000, "1M"),
        (3_600_000_000_000, "1H"), ((1 << 64) - 1, "5124095H"),
    ]
    cases = [b"\x01" + struct.pack("<Q", ns) for ns, _ in fmt_cases]
    res = run_timeout(cases)
    for i, (ns, s) in enumerate(fmt_cases):
        ok(res[i].get("fmt") == s, f"timeout format {ns}: want {s!r}, got {res[i]}")


def py_escape(b: bytes) -> bytes:
    out = bytearray()
    for c in b:
        if 0x20 <= c <= 0x24 or 0x26 <= c <= 0x7E:
            out.append(c)
        else:
            out += ("%%%02X" % c).encode()
    return bytes(out)


def test_msgcodec():
    rng = random.Random(123)
    samples = [b"", b"plain ascii", b"100% done", b"a%25b", b"line\nbreak\\quote\"",
               bytes(range(256)), bytes(rng.randrange(256) for _ in range(100))]
    cases = []
    for s in samples:
        cases.append(b"\x00" + struct.pack("<I", len(s)) + s)
    for s in samples:
        esc = py_escape(s)
        cases.append(b"\x01" + struct.pack("<I", len(esc)) + esc)
    # invalid escapes and raw bytes for unescape
    permissive = [b"%", b"%2", b"%zz", b"abc%20def", b"%ff%00", b"%4A%4a", b"%%41"]
    for s in permissive:
        cases.append(b"\x01" + struct.pack("<I", len(s)) + s)
    out = run_driver(["msgcodec"], pack_raw_cases(cases))
    res = []
    for line in out.splitlines():
        if line.startswith("case "):
            t = line.split()
            res.append(b"" if t[3] == "-" else bytes.fromhex(t[3]))
    for i, s in enumerate(samples):
        ok(res[i] == py_escape(s), f"escape {s!r}: {res[i]!r} != {py_escape(s)!r}")
    for i, s in enumerate(samples):
        ok(res[len(samples) + i] == s, f"unescape roundtrip {s!r}: {res[len(samples)+i]!r}")
    for j, s in enumerate(permissive):
        got = res[2 * len(samples) + j]
        # expected Python model
        exp = bytearray()
        k = 0
        while k < len(s):
            if s[k:k+1] == b"%" and k + 2 < len(s):
                try:
                    exp.append(int(s[k+1:k+3], 16))
                    k += 3
                    continue
                except ValueError:
                    pass
            exp.append(s[k]); k += 1
        ok(got == bytes(exp), f"permissive unescape {s!r}: {got!r} != {bytes(exp)!r}")


# ---------------------------------------------------------------------------
# Metadata
# ---------------------------------------------------------------------------

def run_meta(kind: str, cases: list[bytes]):
    out = run_driver(["meta", kind], pack_raw_cases(cases))
    return out.splitlines()


def test_meta():
    # validate whole metadata lists
    all_lists = [
        ([("foo", "bar")], 0),
        ([("content-type", "application/grpc")], 0),
        ([], 0),
        ([("a-b_c.d", "x y z")], 0),
        ([("trace-bin", "AQID")], 0),
        ([("trace-bin", "AQIDBA")], 0),
        ([("trace-bin", "")], 0),
        ([("Foo", "bar")], GERR_META_NAME),
        ([(":path", "/x")], GERR_META_NAME),
        ([("bad space", "x")], GERR_META_NAME),
        ([("key-bin", "not-base64!")], GERR_META_BASE64),
        ([("key-bin", "AQ=")], GERR_META_BASE64),
        ([("key-bin", "A===")], GERR_META_BASE64),
        ([("key-bin", "AQ=A")], GERR_META_BASE64),
        ([("foo", "bad\x01")], GERR_META_VALUE),
        ([("foo", "café")], GERR_META_VALUE),
    ]
    cases = []
    for pairs, _ in all_lists:
        m = pack_meta(pairs)
        cases.append(struct.pack("<I", len(m)) + m)
    badmeta = b"\x05\x00\x00\x00ab"
    cases.append(struct.pack("<I", len(badmeta)) + badmeta)
    lines = run_meta("validate", cases)
    for i, (pairs, exp) in enumerate(all_lists):
        mo = re.match(r"case (\d+) val (-?\d+) count (\d+)", lines[i])
        ok(mo and int(mo.group(2)) == exp, f"meta validate {pairs}: got {lines[i]} want {exp}")
    ok("val 9" in lines[-1], f"malformed meta list: {lines[-1]}")

    # name validation
    names = ["foo", "a-b_c.d", "0", ":path", ":method", ":status", ":x", ":",
             "Foo", "with space", "x!", "", "grpc-timeout", "x-bin"]
    cases = []
    for nm in names:
        for ap in (0, 1):
            cases.append(bytes([ap]) + struct.pack("<I", len(nm)) + nm.encode())
    lines = run_meta("name", cases)
    for idx, nm in enumerate(names):
        for j, ap in enumerate((0, 1)):
            mo = re.match(r"case (\d+) val ([01])", lines[idx * 2 + j])
            exp = bool(nm) and all(c.islower() or c.isdigit() or c in "_-." for c in (nm[1:] if nm.startswith(":") else nm)) and (not nm.startswith(":") or bool(ap))
            if nm == ":":
                exp = False
            got = mo and mo.group(2) == "1"
            ok(got == exp, f"meta name {nm!r} pseudo={ap}: got {got} want {exp}")

    # base64 / -bin
    b64_cases = [
        ("", True, b""), ("AQID", True, b"\x01\x02\x03"), ("AQIDBA==", True, b"\x01\x02\x03\x04"),
        ("AQIDBA", True, b"\x01\x02\x03\x04"), ("AQIDBA=", False, None),
        ("A===", False, None), ("AQ=A", False, None), ("!!!!", False, None),
        ("AQID,BA==", True, b"\x01\x02\x03\x04"), ("AQID,", True, b"\x01\x02\x03"),
        (",AQID", True, b"\x01\x02\x03"), ("A", False, None),
    ]
    cases = [struct.pack("<I", len(v)) + v.encode() for v, _, _ in b64_cases]
    lines = run_meta("b64", cases)
    for i, (v, exp_ok, exp_dec) in enumerate(b64_cases):
        mo = re.match(r"case (\d+) valid ([01]) dec (\S+)", lines[i])
        ok(mo and (mo.group(2) == "1") == exp_ok, f"b64 valid {v!r}: {lines[i]}")
        if mo and exp_ok:
            got = b"" if mo.group(3) == "-" else bytes.fromhex(mo.group(3))
            ok(got == exp_dec, f"b64 dec {v!r}: {got!r} != {exp_dec!r}")

    # get/join/count
    meta = pack_meta([("a", "1"), ("b", "22"), ("a", "3"), ("trace-bin", "AQID")])
    cases = []
    for name in ["a", "b", "missing", "trace-bin"]:
        cases.append(struct.pack("<I", len(meta)) + meta + struct.pack("<I", len(name)) + name.encode())
    lines = run_meta("get", cases)
    ok("cnt 2 get 31 join 312c33" in lines[0], f"meta get/join a: {lines[0]}")
    ok("cnt 1 get 3232 join 3232" in lines[1], f"meta get b: {lines[1]}")
    ok("cnt 0 get - join -" in lines[2], f"meta get miss: {lines[2]}")
    ok("cnt 1 get 41514944" in lines[3], f"meta get bin: {lines[3]}")

    # builder
    pairs = [("k", "v"), ("empty", ""), ("a-bin", "AQID")]
    payload = struct.pack("<I", 1) + struct.pack("<I", len(pairs)) + b"".join(
        struct.pack("<I", len(k)) + k.encode() + struct.pack("<I", len(v)) + v.encode() for k, v in pairs)
    out = run_driver(["buildmeta"], payload)
    mo = re.search(r"case 0 meta (\S+)", out)
    ok(mo and bytes.fromhex(mo.group(1)) == pack_meta(pairs), f"meta builder mismatch: {out}")


# ---------------------------------------------------------------------------
# Call state machine
# ---------------------------------------------------------------------------

def meta(*pairs) -> bytes:
    return pack_meta(pairs)


REQ_HDR = [
    (":method", "POST"), (":scheme", "http"), (":authority", "localhost"),
    (":path", "/benchmark.BenchmarkService/GetSum"), ("te", "trailers"),
    ("content-type", "application/grpc+proto"),
]
RESP_HDR = [(":status", "200"), ("content-type", "application/grpc+proto")]


def op_headers(m: bytes) -> bytes:
    return b"\x00" + struct.pack("<I", len(m)) + m


def op_trailers(m: bytes) -> bytes:
    return b"\x01" + struct.pack("<I", len(m)) + m


def op_message(m: bytes) -> bytes:
    return b"\x02" + struct.pack("<I", len(m)) + m


def op_data(b: bytes, end: bool = False) -> bytes:
    return b"\x03" + struct.pack("<I", len(b)) + b + bytes([1 if end else 0])


def op_end() -> bytes:
    return b"\x04"


def op_set_request(m: bytes) -> bytes:
    return b"\x05" + struct.pack("<I", len(m)) + m


def op_request_close() -> bytes:
    return b"\x06"


def op_limits(maxf: int, maxm: int) -> bytes:
    return b"\x07" + struct.pack("<II", maxf, maxm)


def call_case(role: int, rtype: int, ops: list[bytes]) -> bytes:
    return bytes([role, rtype]) + struct.pack("<I", len(ops)) + b"".join(ops)


def parse_call_output(out: str):
    cases = []
    cur = None
    for line in out.splitlines():
        if line.startswith("case "):
            cur = {"oprets": [], "events": [], "state": None, "failed": None, "http": None,
                   "msgs": None, "final": None}
            cases.append(cur)
        elif line.startswith("op "):
            t = line.split()
            cur["oprets"].append(int(t[3]))
        elif line.startswith("ev "):
            t = line.split()
            cur["events"].append((int(t[1]), int(t[2]), int(t[3]), int(t[4]), int(t[5]),
                                  b"" if t[6] == "-" else bytes.fromhex(t[6])))
        elif line.startswith("state "):
            t = line.split()
            cur["state"] = int(t[1]); cur["failed"] = int(t[3]); cur["http"] = int(t[5]); cur["msgs"] = int(t[7])
        elif line.startswith("final "):
            cur["final"] = parse_status_line("case 0 " + line[len("final "):])
    return cases


def run_calls(cases: list[bytes]):
    out = run_driver(["call"], pack_raw_cases(cases))
    return parse_call_output(out)


def frame_msg(msg: bytes, enc: int = 0) -> bytes:
    if enc == 0:
        return b"\x00" + struct.pack(">I", len(msg)) + msg
    if enc == 1:
        pl = gzip.compress(msg, mtime=0)
    else:
        pl = zlib.compress(msg)
    return b"\x01" + struct.pack(">I", len(pl)) + pl


def test_call():
    pool, factory = load_schema_pool("benchmark")
    SumReq = factory.GetPrototype(pool.FindMessageTypeByName("benchmark.SumRequest"))
    SumRep = factory.GetPrototype(pool.FindMessageTypeByName("benchmark.SumReply"))
    req = SumReq(a=150, b=1).SerializeToString()
    rep = SumRep(result=151).SerializeToString()

    trailers_ok = meta(("grpc-status", "0"))

    # 1) client unary compressed gzip response
    hdr_gz = meta((":status", "200"), ("content-type", "application/grpc"), ("grpc-encoding", "gzip"))
    c = call_case(0, 0, [op_headers(hdr_gz), op_data(frame_msg(rep, 1)), op_trailers(trailers_ok), op_end()])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, 0, 0, 0], f"client gzip oprets {res['oprets']}")
    ok([e[0] for e in res["events"]] == [2, 3, 4, 5], f"client gzip events {res['events']}")
    ok([e for e in res["events"] if e[0] == 3][0][5] == rep, "client gzip payload")
    ok([e for e in res["events"] if e[0] == 3][0][3] == 1, "client gzip compressed flag")
    ok(res["state"] == 4 and res["final"]["code"] == 0 and res["final"]["hs"], f"client gzip final {res}")

    # 2) trailers-only response in HEADERS
    th_only = meta((":status", "200"), ("content-type", "application/grpc"),
                   ("grpc-status", "5"), ("grpc-message", "not%20found"))
    c = call_case(0, 0, [op_headers(th_only), op_end()])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, 0], f"trailers-only oprets {res['oprets']}")
    ok([e[0] for e in res["events"]] == [2, 5], f"trailers-only events {res['events']}")
    ok(res["final"]["code"] == 5 and res["final"]["msg"] == b"not found" and res["state"] == 4,
       f"trailers-only final {res['final']}")

    # 3) trailers-only via on_trailers before headers
    c = call_case(0, 0, [op_trailers(meta(("grpc-status", "3"), ("grpc-message", "bad"))), op_end()])
    res = run_calls([c])[0]
    ok(res["final"]["code"] == 3 and res["final"]["msg"] == b"bad" and res["state"] == 4,
       f"trailers-only direct {res}")

    # 4) missing grpc-status with trailers -> UNKNOWN
    c = call_case(0, 0, [op_headers(meta(*RESP_HDR)), op_data(frame_msg(rep)), op_trailers(meta(("x", "y"))), op_end()])
    res = run_calls([c])[0]
    ok(res["final"]["code"] == 2 and not res["final"]["hs"] and res["state"] == 4, f"missing status trailers {res['final']}")

    # 5) END_STREAM without trailers -> INTERNAL
    c = call_case(0, 0, [op_headers(meta(*RESP_HDR)), op_data(frame_msg(rep), True)])
    res = run_calls([c])[0]
    ok(res["final"]["code"] == 13 and res["state"] == 4, f"no trailers INTERNAL {res['final']}")
    ok([e[0] for e in res["events"]] == [2, 3, 5], f"no trailers events {res['events']}")

    # 6) HTTP non-200 mapping
    c = call_case(0, 0, [op_headers(meta((":status", "503"), ("content-type", "text/html"))), op_end()])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, 0] and res["final"]["code"] == 14 and res["state"] == 4, f"http 503 mapping {res}")

    # 7) server unary full flow with HttpArena Sum messages
    req_frame = frame_msg(req)
    rep_frame = frame_msg(rep)
    c = call_case(1, 0, [op_headers(meta(*REQ_HDR)), op_data(req_frame, True),
                         op_headers(meta(*RESP_HDR)), op_data(rep_frame),
                         op_trailers(trailers_ok), op_end()])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, 0, 0, 0, 0, 0], f"server unary oprets {res['oprets']}")
    ok([e[0] for e in res["events"]] == [1, 3, 2, 3, 4, 5], f"server unary events {res['events']}")
    ok(res["events"][1][5] == req and res["events"][3][5] == rep, "server unary payloads")
    ok(res["state"] == 4 and res["final"]["code"] == 0, f"server unary final {res['final']}")

    # 8) header validation failures
    bad_req = [
        ([(":method", "GET")] + REQ_HDR[1:], GERR_PSEUDO),
        ([(":method", "POST"), (":scheme", "ftp"), (":authority", "a"), (":path", "/a/b"), ("te", "trailers"), ("content-type", "application/grpc")], GERR_PSEUDO),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/noslash"), ("te", "trailers"), ("content-type", "application/grpc")], GERR_PSEUDO),
        ([(":method", "POST"), (":scheme", "http"), (":authority", ""), (":path", "/a/b"), ("te", "trailers"), ("content-type", "application/grpc")], GERR_PSEUDO),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/a/b"), ("content-type", "application/grpc")], GERR_MISSING_TE),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/a/b"), ("te", "gzip"), ("content-type", "application/grpc")], GERR_MISSING_TE),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/a/b"), ("te", "trailers"), ("content-type", "text/plain")], GERR_CONTENT_TYPE),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/a/b"), ("te", "trailers"), ("content-type", "application/grpc")] + [("Bad", "x")], GERR_META_NAME),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/a/b"), ("te", "trailers"), ("content-type", "application/grpc"), ("x", "a\x01b")], GERR_META_VALUE),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/a/b"), ("te", "trailers"), ("content-type", "application/grpc"), ("grpc-encoding", "snappy")], GERR_ENCODING),
        ([(":method", "POST"), (":scheme", "http"), (":authority", "a"), (":path", "/a/b"), ("te", "trailers"), ("content-type", "application/grpc"), ("grpc-timeout", "1X")], GERR_TIMEOUT),
        (REQ_HDR + [(":path", "/a/b")], GERR_PSEUDO),  # pseudo after regular
        ([(":method", "POST"), (":method", "POST")] + REQ_HDR[1:], GERR_META_DUP),
        (REQ_HDR + [("x-bin", "notb64!")], GERR_META_BASE64),
    ]
    cases = [call_case(1, 3, [op_headers(meta(*p))]) for p, _ in bad_req]
    res = run_calls(cases)
    for i, (pairs, exp) in enumerate(bad_req):
        ok(res[i]["oprets"] == [exp] and res[i]["failed"] == exp and res[i]["state"] == 5,
           f"bad req hdr {i} {pairs}: got {res[i]['oprets']} want {exp}")

    # 9) transition errors
    c1 = call_case(0, 3, [op_message(b"x")])
    r1 = run_calls([c1])[0]
    ok(r1["oprets"] == [GERR_STATE], f"client msg before headers {r1['oprets']}")
    c2 = call_case(0, 3, [op_headers(meta(*RESP_HDR)), op_headers(meta(*RESP_HDR))])
    r2 = run_calls([c2])[0]
    ok(r2["oprets"] == [0, GERR_STATE], f"duplicate response headers {r2['oprets']}")
    c3 = call_case(1, 3, [op_headers(meta(*REQ_HDR)), op_end(), op_message(b"late")])
    r3 = run_calls([c3])[0]
    ok(r3["oprets"] == [0, 0, GERR_STATE], f"server msg after half-close {r3['oprets']}")
    c4 = call_case(1, 3, [op_headers(meta(*REQ_HDR)), op_end(), op_trailers(meta(("grpc-status", "0")))])
    r4 = run_calls([c4])[0]
    ok(r4["oprets"] == [0, 0, GERR_STATE], f"server trailers before response headers {r4['oprets']}")
    c5 = call_case(1, 3, [op_headers(meta(*REQ_HDR)), op_data(b"\x00\x00\x00\x00\x05ab", True)])
    r5 = run_calls([c5])[0]
    ok(r5["oprets"] == [0, GERR_TRUNCATED], f"server truncated frame {r5['oprets']}")
    c6 = call_case(0, 0, [op_headers(meta(*RESP_HDR)), op_data(frame_msg(rep), False),
                          op_data(frame_msg(rep), False)])
    r6 = run_calls([c6])[0]
    ok(r6["oprets"] == [0, 0, GERR_STATE], f"unary second response message {r6['oprets']}")
    c7 = call_case(1, 0, [op_headers(meta(*REQ_HDR)), op_data(frame_msg(req) + frame_msg(req), True)])
    r7 = run_calls([c7])[0]
    ok(r7["oprets"] == [0, GERR_STATE], f"unary second request message {r7['oprets']}")
    c8 = call_case(1, 1, [op_headers(meta(*REQ_HDR)), op_end(), op_headers(meta(*RESP_HDR)),
                          op_data(frame_msg(rep) + frame_msg(rep) + frame_msg(rep)),
                          op_trailers(trailers_ok)])
    r8 = run_calls([c8])[0]
    ok(r8["oprets"] == [0, 0, 0, 0, 0] and len([e for e in r8["events"] if e[0] == 3]) == 3,
       f"server-streaming events {r8['oprets']} {r8['events']}")
    c9 = call_case(0, 2, [op_headers(meta(*RESP_HDR)),
                          op_data(frame_msg(rep) + frame_msg(rep))])
    r9 = run_calls([c9])[0]
    ok(r9["oprets"] == [0, GERR_STATE], f"client-streaming server max1 {r9['oprets']}")

    # 10) client request helpers
    c = call_case(0, 0, [op_set_request(meta(*REQ_HDR)), op_request_close(),
                         op_headers(meta(*RESP_HDR)), op_data(frame_msg(rep)),
                         op_trailers(trailers_ok), op_end()])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, 0, 0, 0, 0, 0] and res["final"]["code"] == 0, f"client request flow {res['oprets']}")

    # 11) compression mismatch in call data
    c = call_case(1, 3, [op_headers(meta(*REQ_HDR)), op_data(frame_msg(req, 1), True)])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, GERR_COMPRESS_FLAG], f"call compression mismatch {res['oprets']}")

    # 12) limits
    c = call_case(1, 3, [op_limits(100, 4), op_headers(meta(*REQ_HDR)), op_data(frame_msg(req), True)])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, 0, GERR_MESSAGE_SIZE], f"call limits {res['oprets']}")

    # 13) split invariance for call on_data request stream
    data_all = frame_msg(req) + frame_msg(b"\x08\x02", 1) if False else frame_msg(req)
    chunks = [data_all[:i] for i in range(1, len(data_all))] + [data_all[i:j] for i in range(0, len(data_all), 3) for j in [min(len(data_all), i + 3)]]
    # build split cases: feed one chunk per op_data, end on last
    base_events = None
    for split_mode in ["whole", "bytes", "triplet"]:
        if split_mode == "whole":
            parts = [data_all]
        elif split_mode == "bytes":
            parts = [data_all[i:i+1] for i in range(len(data_all))]
        else:
            parts = [data_all[i:i+3] for i in range(0, len(data_all), 3)]
        ops = [op_headers(meta(*REQ_HDR))]
        for k, p in enumerate(parts):
            ops.append(op_data(p, end=(k == len(parts) - 1)))
        res = run_calls([call_case(1, 3, ops)])[0]
        evs = [e for e in res["events"]]
        if base_events is None:
            base_events = (evs, res["state"], res["final"]["code"])
        else:
            ok((evs, res["state"], res["final"]["code"]) == base_events, f"call split invariance {split_mode}")

    # 14) gzip request body in server call
    hdr_gz_req = meta(*([(k, v) for k, v in REQ_HDR if k != "content-type"] +
                        [("content-type", "application/grpc"), ("grpc-encoding", "gzip")]))
    c = call_case(1, 0, [op_headers(hdr_gz_req), op_data(frame_msg(req, 1), True),
                         op_headers(meta(*RESP_HDR)), op_data(frame_msg(rep)),
                         op_trailers(trailers_ok)])
    res = run_calls([c])[0]
    ok(res["oprets"] == [0, 0, 0, 0, 0] and res["events"][1][5] == req and res["events"][1][3] == 1,
       f"server gzip request {res['oprets']} {res['events']}")

    # 15) deferred details in trailers
    det = base64.b64encode(rpc_status_proto(5, "missing")).decode()
    tr = meta(("grpc-status", "5"), ("grpc-message", "missing"), ("grpc-status-details-bin", det))
    c = call_case(0, 0, [op_headers(meta(*RESP_HDR)), op_data(frame_msg(rep)), op_trailers(tr), op_end()])
    res = run_calls([c])[0]
    ok(res["final"]["code"] == 5 and res["final"]["dok"] and res["final"]["dmsg"] == b"missing",
       f"trailers details {res['final']}")


def main() -> int:
    generate_schemas()
    ensure_runtime_archive()
    test_frames()
    test_status()
    test_timeout()
    test_msgcodec()
    test_meta()
    test_call()
    print(f"grpc_test: checks={STATS['checks']} failures={len(STATS['failures'])}")
    if STATS["failures"]:
        for f in STATS["failures"][:40]:
            print("  -", f)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
