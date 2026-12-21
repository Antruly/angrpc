#!/usr/bin/env python3
"""ctypes smoke tests for the angrpc C ABI shared library."""
from __future__ import annotations

import ctypes
import random
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LIB_PATH = ROOT / "build" / "libangrpc.so"

OK = 0
ERR_INVALID_ARGUMENT = -1
ERR_NO_MEMORY = -2
ERR_BUFFER_TOO_SMALL = -3
ERR_TRUNCATED = -4
ERR_INVALID = -5
ERR_TOO_LARGE = -6
ERR_FLAG = -7
ERR_UTF8 = -8

GERR_META_NAME = 8
GERR_META_VALUE = 9
GERR_META_BASE64 = 10
GERR_META_DUP = 11
GERR_ENCODING = 3
GERR_CONTENT_TYPE = 13
GERR_TIMEOUT = 16
GERR_MISSING_TE = 18
GERR_PSEUDO = 19

P_U8 = ctypes.POINTER(ctypes.c_uint8)
P_U32 = ctypes.POINTER(ctypes.c_uint32)
P_U64 = ctypes.POINTER(ctypes.c_uint64)
P_I64 = ctypes.POINTER(ctypes.c_int64)
P_I32 = ctypes.POINTER(ctypes.c_int32)
P_BOOL = ctypes.POINTER(ctypes.c_bool)

STATS = {"checks": 0, "failures": []}


def ok(cond, msg):
    STATS["checks"] += 1
    if not cond:
        STATS["failures"].append(msg)
        if len(STATS["failures"]) <= 30:
            print("FAIL:", msg)


def load_lib():
    if not LIB_PATH.exists():
        sys.exit(f"missing {LIB_PATH}; run `make lib`")
    lib = ctypes.CDLL(str(LIB_PATH))

    def sig(name, restype, *argtypes):
        fn = getattr(lib, name)
        fn.restype = restype
        fn.argtypes = list(argtypes)
        return fn

    c_i64, c_u64, c_u32, c_i32 = (ctypes.c_int64, ctypes.c_uint64,
                                  ctypes.c_uint32, ctypes.c_int32)
    sig("angrpc_varint_get", c_i64, P_U8, ctypes.c_size_t, P_U64, P_U64)
    sig("angrpc_varint_put", c_i64, c_u64, P_U8, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_field_get_int32", c_i64, P_U8, ctypes.c_size_t, c_u32, P_I32, P_BOOL)
    sig("angrpc_field_get_int64", c_i64, P_U8, ctypes.c_size_t, c_u32, P_I64, P_BOOL)
    sig("angrpc_field_get_uint64", c_i64, P_U8, ctypes.c_size_t, c_u32, P_U64, P_BOOL)
    sig("angrpc_field_get_string", c_i64, P_U8, ctypes.c_size_t, c_u32, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t), P_BOOL)
    sig("angrpc_field_get_bytes", c_i64, P_U8, ctypes.c_size_t, c_u32, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t), P_BOOL)
    sig("angrpc_field_put_int32", c_i64, P_U8, ctypes.c_size_t, c_u32, c_i32,
        ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_field_put_int64", c_i64, P_U8, ctypes.c_size_t, c_u32, c_i64,
        ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_field_put_uint64", c_i64, P_U8, ctypes.c_size_t, c_u32, c_u64,
        ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_field_put_string", c_i64, P_U8, ctypes.c_size_t, c_u32, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_field_put_bytes", c_i64, P_U8, ctypes.c_size_t, c_u32, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_frame_encode", c_i64, P_U8, ctypes.c_size_t, c_u64, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_frame_peek", c_i64, P_U8, ctypes.c_size_t, c_u64, P_U32, P_U64, P_U64)
    sig("angrpc_frame_decode", c_i64, P_U8, ctypes.c_size_t, c_u64, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t), P_U64)
    sig("angrpc_frame_decode_exact", c_i64, P_U8, ctypes.c_size_t, c_u64, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_parse_unary_body", c_i64, P_U8, ctypes.c_size_t, c_u64, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t), P_I64)
    sig("angrpc_status_name", c_i64, c_i64, P_U8, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_message_escape", c_i64, P_U8, ctypes.c_size_t, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_message_unescape", c_i64, P_U8, ctypes.c_size_t, P_U8,
        ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_timeout_parse", c_i64, P_U8, ctypes.c_size_t, P_U64)
    sig("angrpc_timeout_format", c_i64, c_u64, P_U8, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_http_status_to_code", c_i64, c_u64)
    sig("angrpc_status_resolve", c_i64, c_u64, ctypes.c_bool, P_U8, ctypes.c_size_t)
    sig("angrpc_request_headers_validate", c_i64, P_U8, ctypes.c_size_t, P_U32)
    sig("angrpc_response_headers_validate", c_i64, P_U8, ctypes.c_size_t, P_U32, P_U64)
    sig("angrpc_meta_new", c_i64)
    sig("angrpc_meta_add", c_i64, c_i64, P_U8, ctypes.c_size_t, P_U8, ctypes.c_size_t)
    sig("angrpc_meta_serialize", c_i64, c_i64, P_U8, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t))
    sig("angrpc_meta_validate", c_i64, c_i64)
    sig("angrpc_meta_free", None, c_i64)
    return lib


def in_buf(data: bytes | None):
    if data is None:
        return None
    if not data:
        return (ctypes.c_uint8 * 1)()
    return (ctypes.c_uint8 * len(data)).from_buffer_copy(data)


def out_buf(cap: int, sentinel: int = 0xAA):
    arr = (ctypes.c_uint8 * max(cap, 1))()
    for i in range(max(cap, 1)):
        arr[i] = sentinel
    return arr


def bytes_of(arr, n: int) -> bytes:
    return bytes(arr[i] for i in range(n))


def sz(n: int = 0):
    return ctypes.c_size_t(n)


def pb_varint(x: int) -> bytes:
    if x < 0:
        x &= (1 << 64) - 1
    out = bytearray()
    while x >= 0x80:
        out.append((x & 0x7F) | 0x80)
        x >>= 7
    out.append(x)
    return bytes(out)


def pack_meta(pairs) -> bytes:
    out = bytearray()
    for n, v in pairs:
        if isinstance(n, str):
            n = n.encode()
        if isinstance(v, str):
            v = v.encode()
        out += struct.pack("<I", len(n)) + n + struct.pack("<I", len(v)) + v
    return bytes(out)


# ---------------------------------------------------------------------------
# Varints
# ---------------------------------------------------------------------------

def test_varint(lib):
    vals = [0, 1, 127, 128, 300, 16383, 16384, 2**32 - 1, 2**63 - 1,
            (1 << 64) - 1, (1 << 64) - 2]
    for v in vals:
        want = pb_varint(v)
        out = out_buf(16)
        n = sz()
        rc = lib.angrpc_varint_put(v, out, 16, ctypes.byref(n))
        ok(rc == OK and n.value == len(want) and bytes_of(out, n.value) == want,
           f"varint_put {v}: rc={rc} n={n.value} got={bytes_of(out, n.value).hex()}")
        if len(want) < 16:
            ok(out[len(want)] == 0, f"varint_put NUL {v}")
        n = sz(0xDEAD)
        rc = lib.angrpc_varint_put(v, None, 0, ctypes.byref(n))
        ok(rc == ERR_BUFFER_TOO_SMALL and n.value == len(want),
           f"varint_put size query {v}: rc={rc} n={n.value}")
        small = out_buf(len(want) - 1)
        n = sz(0xDEAD)
        rc = lib.angrpc_varint_put(v, small, len(want) - 1, ctypes.byref(n))
        ok(rc == ERR_BUFFER_TOO_SMALL and n.value == len(want),
           f"varint_put too small {v}: rc={rc} n={n.value}")
        data = in_buf(want)
        val = ctypes.c_uint64(0xDEAD)
        used = ctypes.c_uint64(0xDEAD)
        rc = lib.angrpc_varint_get(data, len(want), ctypes.byref(val), ctypes.byref(used))
        ok(rc == OK and val.value == v and used.value == len(want),
           f"varint_get {v}: rc={rc} val={val.value} used={used.value}")
    # Non-canonical varint and trailing data.
    data = in_buf(b"\x80\x00\x07")
    val, used = ctypes.c_uint64(), ctypes.c_uint64()
    rc = lib.angrpc_varint_get(data, 3, ctypes.byref(val), ctypes.byref(used))
    ok(rc == OK and val.value == 0 and used.value == 2, "varint_get noncanonical+trailing")
    # 10-byte max and malformed varints.
    maxbuf = b"\xff" * 9 + b"\x01"
    data = in_buf(maxbuf)
    rc = lib.angrpc_varint_get(data, len(maxbuf), ctypes.byref(val), ctypes.byref(used))
    ok(rc == OK and val.value == (1 << 64) - 1 and used.value == 10, "varint_get 10-byte max")
    for raw, want_rc in [(b"", ERR_TRUNCATED), (b"\x80", ERR_TRUNCATED),
                         (b"\xff" * 9 + b"\x00", OK), (b"\xff" * 9 + b"\x02", ERR_INVALID),
                         (b"\xff" * 9 + b"\x80", ERR_INVALID),
                         (b"\x80" * 10 + b"\x01", ERR_INVALID)]:
        data = in_buf(raw) if raw else None
        rc = lib.angrpc_varint_get(data, len(raw), ctypes.byref(val), ctypes.byref(used))
        ok(rc == want_rc, f"varint_get malformed {raw.hex()}: rc={rc} want={want_rc}")
        if rc != OK:
            ok(val.value == 0 and used.value == 0, f"varint_get malformed zeros {raw.hex()}")
    # Argument validation.
    rc = lib.angrpc_varint_get(None, 1, ctypes.byref(val), ctypes.byref(used))
    ok(rc == ERR_INVALID_ARGUMENT, "varint_get null data len>0")
    rc = lib.angrpc_varint_get(in_buf(b"\x01"), 1, None, ctypes.byref(used))
    ok(rc == ERR_INVALID_ARGUMENT, "varint_get null out_value")
    rc = lib.angrpc_varint_get(in_buf(b"\x01"), 1, ctypes.byref(val), None)
    ok(rc == ERR_INVALID_ARGUMENT, "varint_get null out_consumed")
    rc = lib.angrpc_varint_put(1, None, 4, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "varint_put null out cap>0")
    rc = lib.angrpc_varint_put(1, out_buf(4), 4, None)
    ok(rc == ERR_INVALID_ARGUMENT, "varint_put null out_len")
    rc = lib.angrpc_varint_put(1, out_buf(1), 1, ctypes.byref(n))
    ok(rc == OK and n.value == 1, "varint_put exact cap")
    # Packed 7/8-byte path: exact cap, trailing NUL, and unaligned destination.
    for v in [(1 << 47) + 9, (1 << 55) + 5]:
        want = pb_varint(v)
        for off in (0, 1):
            raw = out_buf(len(want) + 2, 0xAA)
            # Make cap leave the sentinel after the payload untouched.
            ptr = ctypes.cast(ctypes.byref(raw, off), P_U8)
            cap = len(want)
            n = sz(0xDEAD)
            rc = lib.angrpc_varint_put(v, ptr, cap, ctypes.byref(n))
            got = bytes(raw[off:off + n.value])
            ok(rc == OK and n.value == len(want) and got == want and
               raw[off + len(want)] == 0xAA,
               f"varint_put packed exact-cap off={off} v={v}")
            raw2 = out_buf(len(want) + 2, 0xAA)
            ptr2 = ctypes.cast(ctypes.byref(raw2, off), P_U8)
            n = sz(0xDEAD)
            rc = lib.angrpc_varint_put(v, ptr2, len(want) + 2, ctypes.byref(n))
            got2 = bytes(raw2[off:off + n.value])
            ok(rc == OK and got2 == want and raw2[off + len(want)] == 0,
               f"varint_put packed NUL off={off} v={v}")


# ---------------------------------------------------------------------------
# Protobuf fields
# ---------------------------------------------------------------------------

def put_field_i32(lib, field, value, cap=32):
    out = out_buf(cap)
    n = sz(0xDEAD)
    rc = lib.angrpc_field_put_int32(out, cap, field, value, ctypes.byref(n))
    return rc, n.value, bytes_of(out, n.value)


def get_field_i32(lib, data, field):
    data = data or b""
    arr = in_buf(data)
    val = ctypes.c_int32(0x12345678)
    found = ctypes.c_bool(True)
    rc = lib.angrpc_field_get_int32(arr, len(data), field, ctypes.byref(val),
                                    ctypes.byref(found))
    return rc, val.value, found.value


def test_fields(lib):
    for v in [0, 1, 127, 128, 150, 2147483647, -1, -2, -150, -2147483648]:
        want = pb_varint(1 << 3) + pb_varint(v & ((1 << 64) - 1) if v < 0 else v)
        rc, n, got = put_field_i32(lib, 1, v)
        ok(rc == OK and n == len(want) and got == want,
           f"put_int32 {v}: rc={rc} got={got.hex()} want={want.hex()}")
        rc, gv, found = get_field_i32(lib, want, 1)
        ok(rc == OK and found and gv == v, f"get_int32 {v}: rc={rc} val={gv} found={found}")
    # Negative int32 is always a 10-byte sign-extended varint.
    rc, n, got = put_field_i32(lib, 2, -1)
    ok(rc == OK and n == 11 and got == b"\x10" + b"\xff" * 9 + b"\x01",
       f"put_int32 -1 10-byte varint: {got.hex()}")
    # 0 is encoded, not elided.
    rc, n, got = put_field_i32(lib, 1, 0)
    ok(rc == OK and got == b"\x08\x00", "put_int32 zero is not elided")
    # Size query, too-small, NUL semantics.
    out = out_buf(4)
    n = sz(0xDEAD)
    rc = lib.angrpc_field_put_int32(None, 0, 1, 3, ctypes.byref(n))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 2, "put_int32 size query")
    small = out_buf(1)
    rc = lib.angrpc_field_put_int32(small, 1, 1, 3, ctypes.byref(n))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 2 and small[0] == 0xAA,
       "put_int32 too small untouched")
    out = out_buf(3)
    rc = lib.angrpc_field_put_int32(out, 3, 1, 3, ctypes.byref(n))
    ok(rc == OK and n.value == 2 and out[2] == 0, "put_int32 NUL")
    rc = lib.angrpc_field_put_int32(out, 2, 1, 3, ctypes.byref(n))
    ok(rc == OK and n.value == 2 and out[2] == 0, "put_int32 exact cap")
    rc = lib.angrpc_field_put_int32(small, 1, 0, 3, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "put_int32 field 0")
    rc = lib.angrpc_field_put_int32(small, 1, 536870912, 3, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "put_int32 field too large")
    rc = lib.angrpc_field_put_int32(None, 4, 1, 3, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "put_int32 null out cap>0")

    # Get: missing, duplicate last-wins, skipping fields, wire types.
    rc, gv, found = get_field_i32(lib, b"", 1)
    ok(rc == OK and not found and gv == 0, "get_int32 missing empty")
    rc, gv, found = get_field_i32(lib, b"\x10\x05", 1)
    ok(rc == OK and not found and gv == 0, "get_int32 missing other field")
    rc, gv, found = get_field_i32(lib, b"\x08\x01\x08\x02", 1)
    ok(rc == OK and found and gv == 2, "get_int32 duplicate last wins")
    rc, gv, found = get_field_i32(lib, b"\x08\x01\x10\x02\x08\x09", 1)
    ok(rc == OK and found and gv == 9, "get_int32 tail pair last wins")
    rc, gv, found = get_field_i32(lib, b"\x08\x03\x10\x04\x08", 1)
    ok(rc == ERR_TRUNCATED, "get_int32 trailing odd byte falls back")
    rc, gv, found = get_field_i32(lib, b"\x08\x07\x08\x03\x10\x04\x08\x01", 1)
    ok(rc == OK and found and gv == 1, "get_int32 four-pair loop last wins")
    # Skip wire 1 (fixed64), wire 2 (len-delimited), wire 5 (fixed32).
    msg = (b"\x09" + b"\x01\x02\x03\x04\x05\x06\x07\x08" +
           b"\x12\x03abc" + b"\x1d\x01\x02\x03\x04" + b"\x08\x2a")
    rc, gv, found = get_field_i32(lib, msg, 1)
    ok(rc == OK and found and gv == 42, "get_int32 skips wire 1/2/5")
    # Field 1 with wrong wire type (len-delimited) is skipped, not found.
    rc, gv, found = get_field_i32(lib, b"\x0a\x02hi", 1)
    ok(rc == OK and not found and gv == 0, "get_int32 wrong wire type skipped")
    # Max field number roundtrip.
    max_field = 536870911
    rc, n, got = put_field_i32(lib, max_field, 7)
    ok(rc == OK, "put_int32 max field")
    rc, gv, found = get_field_i32(lib, got, max_field)
    ok(rc == OK and found and gv == 7, "get_int32 max field")
    # Invalid encodings.
    for raw in [b"\x00", b"\x0b\x00", b"\x0c\x00", b"\x0e\x00", b"\x0f\x00",
                b"\x80", b"\x08\x80", b"\x0a\x05ab", b"\x09\x00", b"\x0d\x00\x00"]:
        rc, gv, found = get_field_i32(lib, raw, 1)
        want = ERR_TRUNCATED if raw in (b"\x80", b"\x08\x80", b"\x0a\x05ab",
                                        b"\x09\x00", b"\x0d\x00\x00") else ERR_INVALID
        ok(rc == want, f"get_int32 malformed {raw.hex()}: rc={rc} want={want}")
        ok(not found and gv == 0, f"get_int32 malformed zero output {raw.hex()}")
    arr = in_buf(b"\x08\x05")
    rc = lib.angrpc_field_get_int32(arr, 2, 0, ctypes.byref(ctypes.c_int32()),
                                    ctypes.byref(ctypes.c_bool()))
    ok(rc == ERR_INVALID_ARGUMENT, "get_int32 field 0")
    rc = lib.angrpc_field_get_int32(arr, 2, 536870912, ctypes.byref(ctypes.c_int32()),
                                    ctypes.byref(ctypes.c_bool()))
    ok(rc == ERR_INVALID_ARGUMENT, "get_int32 field too large")
    rc = lib.angrpc_field_get_int32(None, 1, 1, ctypes.byref(ctypes.c_int32()),
                                    ctypes.byref(ctypes.c_bool()))
    ok(rc == ERR_INVALID_ARGUMENT, "get_int32 null data len>0")
    rc = lib.angrpc_field_get_int32(arr, 2, 1, None, ctypes.byref(ctypes.c_bool()))
    ok(rc == ERR_INVALID_ARGUMENT, "get_int32 null out_value")
    rc = lib.angrpc_field_get_int32(arr, 2, 1, ctypes.byref(ctypes.c_int32()), None)
    ok(rc == ERR_INVALID_ARGUMENT, "get_int32 null out_found")
    rc, gv, found = get_field_i32(lib, None, 1)
    ok(rc == OK and not found and gv == 0, "get_int32 null data len0")

    # int64 / uint64.
    for v in [0, 1, -1, 2**63 - 1, -2**63]:
        out = out_buf(32)
        n = sz()
        rc = lib.angrpc_field_put_int64(out, 32, 3, v, ctypes.byref(n))
        ok(rc == OK and n.value > 0, f"put_int64 {v}")
        got = bytes_of(out, n.value)
        arr = in_buf(got)
        val = ctypes.c_int64(0x1234)
        found = ctypes.c_bool(False)
        rc = lib.angrpc_field_get_int64(arr, len(got), 3, ctypes.byref(val),
                                        ctypes.byref(found))
        ok(rc == OK and found and val.value == v, f"get_int64 {v}: rc={rc} val={val.value}")
    for v in [0, 1, 2**63, 2**64 - 1]:
        out = out_buf(32)
        n = sz()
        rc = lib.angrpc_field_put_uint64(out, 32, 4, v, ctypes.byref(n))
        got = bytes_of(out, n.value)
        arr = in_buf(got)
        val = ctypes.c_uint64(0x1234)
        found = ctypes.c_bool(False)
        rc2 = lib.angrpc_field_get_uint64(arr, len(got), 4, ctypes.byref(val),
                                          ctypes.byref(found))
        ok(rc == OK and rc2 == OK and found and val.value == v,
           f"uint64 roundtrip {v}: rc={rc}/{rc2} val={val.value}")

    # Sum request/response vectors (libuvcpp helper semantics).
    rc, n, req = put_field_i32(lib, 1, 3)
    ok(rc == OK and req == b"\x08\x03", "sum req field 1")
    rc, n, f2 = put_field_i32(lib, 2, 4)
    ok(rc == OK and f2 == b"\x10\x04", "sum req field 2")
    req_msg = req + f2
    ok(req_msg == b"\x08\x03\x10\x04", "sum request bytes")
    rc, a, fa = get_field_i32(lib, req_msg, 1)
    rc2, b, fb = get_field_i32(lib, req_msg, 2)
    ok(rc == OK and rc2 == OK and fa and fb and a == 3 and b == 4,
       "sum request decode")
    rc, n, reply_msg = put_field_i32(lib, 1, a + b)
    ok(rc == OK and reply_msg == b"\x08\x07", "sum reply bytes")
    # Existing grpc_test vector: SumReq(a=150, b=1) -> SumReply(result=151).
    rc1, _, ra = put_field_i32(lib, 1, 150)
    rc2, _, rb = put_field_i32(lib, 2, 1)
    req2 = ra + rb
    ok(rc1 == OK and rc2 == OK and req2 == b"\x08\x96\x01\x10\x01",
       f"sumreq 150+1 bytes: {req2.hex()}")
    rc, va, fa = get_field_i32(lib, req2, 1)
    rc2, vb, fb = get_field_i32(lib, req2, 2)
    rc3, n, rep2 = put_field_i32(lib, 1, va + vb)
    ok(rc == OK and rc2 == OK and rc3 == OK and fa and fb and rep2 == b"\x08\x97\x01",
       f"sumreply 151 bytes: {rep2.hex()}")

    # Strings and bytes.
    def put_str(libfn, field, value, cap=64):
        arr_in = in_buf(value) if value else None
        out = out_buf(cap)
        n = sz(0xDEAD)
        rc = libfn(out, cap, field, arr_in, len(value), ctypes.byref(n))
        return rc, n.value, bytes_of(out, n.value)

    def get_len(libfn, data, field, cap=64, out_is_none=False):
        arr = in_buf(data)
        out = None if out_is_none else out_buf(cap)
        n = sz(0xDEAD)
        found = ctypes.c_bool(True)
        rc = libfn(arr, len(data), field, out, 0 if out_is_none else cap,
                   ctypes.byref(n), ctypes.byref(found))
        return rc, n.value, found.value, (out if out is not None else bytes_of(out_buf(cap), 0))

    samples = [b"hello", b"", "héllo".encode(), b"a\x00b", b"x" * 40]
    for s in samples:
        rc, n, got = put_str(lib.angrpc_field_put_string, 2, s)
        want = pb_varint((2 << 3) | 2) + pb_varint(len(s)) + s
        ok(rc == OK and got == want, f"put_string {s!r}: {got.hex()}")
        arr = in_buf(got) if got else None
        out = out_buf(64)
        n2 = sz(0xDEAD)
        found = ctypes.c_bool(False)
        rc2 = lib.angrpc_field_get_string(arr, len(got), 2, out, 64,
                                          ctypes.byref(n2), ctypes.byref(found))
        ok(rc2 == OK and found.value and n2.value == len(s) and
           bytes_of(out, n2.value) == s,
           f"get_string {s!r}: rc={rc2} found={found.value} n={n2.value}")
    # Empty string size query / decode with null data.
    rc, n, found, _ = get_len(lib.angrpc_field_get_string, b"\x12\x00", 2, out_is_none=True)
    ok(rc == OK and n == 0 and found, "get_string empty size query")
    rc, n, found, _ = get_len(lib.angrpc_field_get_string, b"", 2)
    ok(rc == OK and n == 0 and not found, "get_string missing")
    # Duplicate strings: last wins.
    msg = b"\x12\x01a\x12\x01b"
    out = out_buf(8)
    n = sz()
    found = ctypes.c_bool(False)
    arr = in_buf(msg)
    rc = lib.angrpc_field_get_string(arr, len(msg), 2, out, 8, ctypes.byref(n),
                                     ctypes.byref(found))
    ok(rc == OK and found.value and bytes_of(out, n.value) == b"b", "get_string duplicate last")
    # Size query and too-small set found and required length.
    msg = b"\x12\x05hello"
    arr = in_buf(msg)
    found = ctypes.c_bool(False)
    n = sz()
    rc = lib.angrpc_field_get_string(arr, len(msg), 2, None, 0, ctypes.byref(n),
                                     ctypes.byref(found))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 5 and found.value, "get_string size query")
    small = out_buf(4)
    found = ctypes.c_bool(False)
    n = sz()
    rc = lib.angrpc_field_get_string(arr, len(msg), 2, small, 4, ctypes.byref(n),
                                     ctypes.byref(found))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 5 and found.value and
       all(small[i] == 0xAA for i in range(4)), "get_string too small found+untouched")
    out = out_buf(6)
    rc = lib.angrpc_field_get_string(arr, len(msg), 2, out, 6, ctypes.byref(n),
                                     ctypes.byref(found))
    ok(rc == OK and n.value == 5 and out[5] == 0, "get_string NUL")
    # UTF-8 validation.
    rc, n, got = put_str(lib.angrpc_field_put_string, 2, b"\xff")
    ok(rc == ERR_UTF8, f"put_string invalid utf8 rc={rc}")
    arr = in_buf(b"\x12\x01\xff")
    out = out_buf(4)
    found = ctypes.c_bool(False)
    n = sz(0xDEAD)
    rc = lib.angrpc_field_get_string(arr, 3, 2, out, 4, ctypes.byref(n),
                                     ctypes.byref(found))
    ok(rc == ERR_UTF8 and found.value and n.value == 0, f"get_string invalid utf8 rc={rc}")
    # Bytes skip UTF-8 validation and preserve raw bytes.
    rc, n, got = put_str(lib.angrpc_field_put_bytes, 3, b"\xff\x00\xfe")
    ok(rc == OK and got == b"\x1a\x03\xff\x00\xfe", "put_bytes raw")
    arr = in_buf(got)
    out = out_buf(8)
    n = sz()
    found = ctypes.c_bool(False)
    rc = lib.angrpc_field_get_bytes(arr, len(got), 3, out, 8, ctypes.byref(n),
                                    ctypes.byref(found))
    ok(rc == OK and found.value and bytes_of(out, n.value) == b"\xff\x00\xfe",
       "get_bytes raw")
    # Argument checks for string/bytes.
    rc = lib.angrpc_field_put_string(None, 0, 2, None, 0, None)
    ok(rc == ERR_INVALID_ARGUMENT, "put_string null out_len")
    rc = lib.angrpc_field_put_string(None, 0, 0, None, 0, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "put_string field 0")
    rc = lib.angrpc_field_put_bytes(None, 0, 2, None, 1, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "put_bytes null value len>0")
    rc = lib.angrpc_field_put_string(None, 4, 2, None, 0, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "put_string null out cap>0")
    rc = lib.angrpc_field_get_string(arr, len(got), 3, None, 4, ctypes.byref(n),
                                     ctypes.byref(found))
    ok(rc == ERR_INVALID_ARGUMENT, "get_bytes null out cap>0")
    rc = lib.angrpc_field_get_string(arr, len(got), 3, out, 4, None,
                                     ctypes.byref(found))
    ok(rc == ERR_INVALID_ARGUMENT, "get_bytes null out_len")
    rc = lib.angrpc_field_get_string(arr, len(got), 3, out, 4, ctypes.byref(n), None)
    ok(rc == ERR_INVALID_ARGUMENT, "get_bytes null out_found")


# ---------------------------------------------------------------------------
# gRPC frames
# ---------------------------------------------------------------------------

def frame(msg: bytes, flag: int = 0) -> bytes:
    return bytes([flag]) + struct.pack(">I", len(msg)) + msg


def test_frames(lib):
    # Encode empty and non-empty.
    out = out_buf(32)
    n = sz()
    rc = lib.angrpc_frame_encode(None, 0, 4 * 1024 * 1024, out, 32, ctypes.byref(n))
    ok(rc == OK and n.value == 5 and bytes_of(out, 5) == frame(b""),
       f"frame_encode empty: rc={rc} {bytes_of(out, n.value).hex()}")
    msg = b"abc"
    arr = in_buf(msg)
    rc = lib.angrpc_frame_encode(arr, 3, 4 * 1024 * 1024, out, 32, ctypes.byref(n))
    ok(rc == OK and n.value == 8 and bytes_of(out, 8) == frame(msg) and out[8] == 0,
       f"frame_encode abc: rc={rc} {bytes_of(out, n.value).hex()}")
    # Sum frame vectors.
    req_msg = b"\x08\x03\x10\x04"
    req_arr = in_buf(req_msg)
    rc = lib.angrpc_frame_encode(req_arr, len(req_msg), 4 * 1024 * 1024,
                                 out, 32, ctypes.byref(n))
    req_frame = b"\x00\x00\x00\x00\x04" + req_msg
    ok(rc == OK and bytes_of(out, n.value) == req_frame, "sum request frame bytes")
    reply_msg = b"\x08\x07"
    rep_arr = in_buf(reply_msg)
    rc = lib.angrpc_frame_encode(rep_arr, len(reply_msg), 4 * 1024 * 1024,
                                 out, 32, ctypes.byref(n))
    rep_frame = b"\x00\x00\x00\x00\x02" + reply_msg
    ok(rc == OK and bytes_of(out, n.value) == rep_frame, "sum reply frame bytes")
    # Size query / too small / limits.
    n = sz(0xDEAD)
    rc = lib.angrpc_frame_encode(arr, 3, 100, None, 0, ctypes.byref(n))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 8, "frame_encode size query")
    small = out_buf(7)
    rc = lib.angrpc_frame_encode(arr, 3, 100, small, 7, ctypes.byref(n))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 8 and all(small[i] == 0xAA for i in range(7)),
       "frame_encode too small untouched")
    rc = lib.angrpc_frame_encode(arr, 3, 2, out, 32, ctypes.byref(n))
    ok(rc == ERR_TOO_LARGE, "frame_encode max_msg too large")
    rc = lib.angrpc_frame_encode(arr, 3, 3, out, 32, ctypes.byref(n))
    ok(rc == OK and n.value == 8, "frame_encode max_msg exact")
    rc = lib.angrpc_frame_encode(arr, 1 << 32, 1 << 40, out, 32, ctypes.byref(n))
    ok(rc == ERR_TOO_LARGE, "frame_encode >4GiB length rejected")
    rc = lib.angrpc_frame_encode(None, 3, 100, out, 32, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "frame_encode null msg len>0")
    rc = lib.angrpc_frame_encode(arr, 3, 100, None, 32, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "frame_encode null out cap>0")
    rc = lib.angrpc_frame_encode(arr, 3, 100, out, 32, None)
    ok(rc == ERR_INVALID_ARGUMENT, "frame_encode null out_len")
    rc = lib.angrpc_frame_encode(None, 0, 3, None, 0, ctypes.byref(n))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 5, "frame_encode empty size query")

    # Peek.
    data = frame(b"abc")
    arr = in_buf(data)
    flag = ctypes.c_uint32(0xDEAD)
    declared = ctypes.c_uint64(0xDEAD)
    consumed = ctypes.c_uint64(0xDEAD)
    rc = lib.angrpc_frame_peek(arr, len(data), 100, ctypes.byref(flag),
                               ctypes.byref(declared), ctypes.byref(consumed))
    ok(rc == OK and flag.value == 0 and declared.value == 3 and consumed.value == 8,
       f"frame_peek ok: rc={rc} f={flag.value} d={declared.value} c={consumed.value}")
    comp = frame(b"xyz", flag=1)
    arr2 = in_buf(comp)
    rc = lib.angrpc_frame_peek(arr2, len(comp), 100, ctypes.byref(flag),
                               ctypes.byref(declared), ctypes.byref(consumed))
    ok(rc == OK and flag.value == 1 and declared.value == 3 and consumed.value == 8,
       "frame_peek compressed flag observed")
    for raw, maxm, want in [
        (frame(b"x", flag=2), 100, ERR_FLAG),
        (b"\x00\x00\x00", 100, ERR_TRUNCATED),
        (b"\x00\x00\x00\x00\x05ab", 100, ERR_TRUNCATED),
        (frame(b"abc"), 2, ERR_TOO_LARGE),
    ]:
        a = in_buf(raw)
        f, d, c = ctypes.c_uint32(9), ctypes.c_uint64(9), ctypes.c_uint64(9)
        rc = lib.angrpc_frame_peek(a, len(raw), maxm, ctypes.byref(f),
                                   ctypes.byref(d), ctypes.byref(c))
        ok(rc == want and f.value == 0 and d.value == 0 and c.value == 0,
           f"frame_peek error {raw.hex()} max={maxm}: rc={rc} want={want} outs={f.value},{d.value},{c.value}")
    rc = lib.angrpc_frame_peek(arr, len(data), 100, None, None, None)
    ok(rc == OK, "frame_peek optional outputs null")
    rc = lib.angrpc_frame_peek(None, 1, 100, None, None, None)
    ok(rc == ERR_INVALID_ARGUMENT, "frame_peek null data len>0")

    # Decode stream with two frames.
    stream = frame(b"one") + frame(b"two")
    arr = in_buf(stream)
    out = out_buf(16)
    n = sz()
    used = ctypes.c_uint64(0xDEAD)
    rc = lib.angrpc_frame_decode(arr, len(stream), 100, out, 16, ctypes.byref(n),
                                 ctypes.byref(used))
    ok(rc == OK and n.value == 3 and bytes_of(out, 3) == b"one" and used.value == 8 and out[3] == 0,
       f"frame_decode first: rc={rc} n={n.value} used={used.value}")
    arr2 = in_buf(stream[used.value:])
    rc = lib.angrpc_frame_decode(arr2, len(stream) - used.value, 100, out, 16,
                                 ctypes.byref(n), ctypes.byref(used))
    ok(rc == OK and n.value == 3 and bytes_of(out, 3) == b"two" and used.value == 8,
       "frame_decode second")
    # Empty frame decode.
    empty = frame(b"")
    a = in_buf(empty)
    rc = lib.angrpc_frame_decode(a, 5, 100, out, 16, ctypes.byref(n), ctypes.byref(used))
    ok(rc == OK and n.value == 0 and used.value == 5, "frame_decode empty")
    # Decode errors.
    for raw, maxm, want in [
        (b"", 100, ERR_TRUNCATED),
        (b"\x00\x00\x00", 100, ERR_TRUNCATED),
        (b"\x00\x00\x00\x00\x05ab", 100, ERR_TRUNCATED),
        (frame(b"abc"), 2, ERR_TOO_LARGE),
        (frame(b"abc", flag=1), 100, ERR_FLAG),
        (frame(b"abc", flag=2), 100, ERR_FLAG),
    ]:
        a = in_buf(raw) if raw else None
        used = ctypes.c_uint64(0xDEAD)
        n = sz(0xDEAD)
        rc = lib.angrpc_frame_decode(a, len(raw), maxm, out, 16, ctypes.byref(n),
                                     ctypes.byref(used))
        ok(rc == want and used.value == 0 and n.value == 0,
           f"frame_decode error {raw.hex()}: rc={rc} want={want} used={used.value} n={n.value}")
    # Size query / too small consumed stays 0.
    data = frame(b"abcd")
    arr = in_buf(data)
    used = ctypes.c_uint64(0xDEAD)
    n = sz()
    rc = lib.angrpc_frame_decode(arr, len(data), 100, None, 0, ctypes.byref(n),
                                 ctypes.byref(used))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 4 and used.value == 0,
       "frame_decode size query")
    small = out_buf(3)
    used = ctypes.c_uint64(0xDEAD)
    rc = lib.angrpc_frame_decode(arr, len(data), 100, small, 3, ctypes.byref(n),
                                 ctypes.byref(used))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 4 and used.value == 0 and
       all(small[i] == 0xAA for i in range(3)), "frame_decode too small")
    rc = lib.angrpc_frame_decode(arr, len(data), 100, out, 16, ctypes.byref(n), None)
    ok(rc == OK and n.value == 4, "frame_decode consumed null allowed")
    # Exact decode rejects trailing bytes.
    rc = lib.angrpc_frame_decode_exact(in_buf(stream), len(stream), 100, out, 16,
                                       ctypes.byref(n))
    ok(rc == ERR_INVALID and n.value == 0, f"frame_decode_exact trailing rc={rc}")
    rc = lib.angrpc_frame_decode_exact(arr, len(data), 100, out, 16, ctypes.byref(n))
    ok(rc == OK and n.value == 4 and bytes_of(out, 4) == b"abcd",
       "frame_decode_exact ok")
    rc = lib.angrpc_frame_decode_exact(arr, len(data), 100, None, 0, ctypes.byref(n))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 4, "frame_decode_exact size query")
    rc = lib.angrpc_frame_decode(in_buf(data), len(data), 100, out, 16, None,
                                 ctypes.byref(used))
    ok(rc == ERR_INVALID_ARGUMENT, "frame_decode null out_len")

    # parse_unary_body.
    fs = ctypes.c_int64(0xDEAD)
    rc = lib.angrpc_parse_unary_body(arr, len(data), 100, out, 16, ctypes.byref(n),
                                     ctypes.byref(fs))
    ok(rc == OK and n.value == 4 and bytes_of(out, 4) == b"abcd" and fs.value == -1,
       f"unary ok: rc={rc} n={n.value} fs={fs.value}")
    for raw, maxm, want_rc, want_fs in [
        (b"", 100, ERR_INVALID, 3),
        (b"\x00\x00\x00", 100, ERR_TRUNCATED, 3),
        (b"\x00\x00\x00\x00\x05ab", 100, ERR_TRUNCATED, 3),
        (frame(b"abc", flag=1), 100, ERR_FLAG, 3),
        (stream := frame(b"abcd") + frame(b"e"), 100, ERR_INVALID, 3),
        (frame(b"abcd"), 3, ERR_TOO_LARGE, 8),
        (frame(b"abcd", flag=2), 100, ERR_FLAG, 3),
    ]:
        a = in_buf(raw) if raw else None
        fs = ctypes.c_int64(0xDEAD)
        n = sz(0xDEAD)
        rc = lib.angrpc_parse_unary_body(a, len(raw), maxm, out, 16, ctypes.byref(n),
                                         ctypes.byref(fs))
        ok(rc == want_rc and fs.value == want_fs and n.value == 0,
           f"unary fail {raw.hex()} max={maxm}: rc={rc} fs={fs.value} n={n.value}")
    fs = ctypes.c_int64(0xDEAD)
    n = sz(0xDEAD)
    rc = lib.angrpc_parse_unary_body(arr, len(data), 100, None, 0, ctypes.byref(n),
                                     ctypes.byref(fs))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 4 and fs.value == -1,
       "unary size query")
    small = out_buf(3)
    fs = ctypes.c_int64(0xDEAD)
    rc = lib.angrpc_parse_unary_body(arr, len(data), 100, small, 3, ctypes.byref(n),
                                     ctypes.byref(fs))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 4 and fs.value == -1 and
       all(small[i] == 0xAA for i in range(3)), "unary too small")
    fs = ctypes.c_int64(0xDEAD)
    rc = lib.angrpc_parse_unary_body(arr, len(data), 100, out, 16, ctypes.byref(n), None)
    ok(rc == OK and n.value == 4, "unary null fail_status allowed")
    # End-to-end sum request/response through the C ABI.
    req_in = in_buf(req_frame)
    fs = ctypes.c_int64(0)
    rc = lib.angrpc_parse_unary_body(req_in, len(req_frame), 4 * 1024 * 1024,
                                     out, 16, ctypes.byref(n), ctypes.byref(fs))
    ok(rc == OK and n.value == 4 and bytes_of(out, 4) == req_msg and fs.value == -1,
       "unary sum request")
    rc, a, fa = get_field_i32(lib, bytes_of(out, n.value), 1)
    rc2, b, fb = get_field_i32(lib, bytes_of(out, n.value), 2)
    ok(rc == OK and rc2 == OK and fa and fb and a + b == 7, "unary sum fields")
    rc, reply_n, reply = put_field_i32(lib, 1, a + b)
    rep_in = in_buf(reply)
    out2 = out_buf(16)
    n2 = sz()
    rc = lib.angrpc_frame_encode(rep_in, len(reply), 4 * 1024 * 1024,
                                 out2, 16, ctypes.byref(n2))
    ok(rc == OK and bytes_of(out2, n2.value) == rep_frame, "unary sum reply frame")
    # Oversized input length argument (no dereference).
    n3 = sz()
    rc = lib.angrpc_parse_unary_body(arr, (1 << 48) + 1, 100, out, 16, ctypes.byref(n3),
                                     ctypes.byref(fs))
    ok(rc == ERR_INVALID_ARGUMENT and fs.value == 3, "unary oversized input length")


# ---------------------------------------------------------------------------
# Status, escape, timeout, metadata, headers
# ---------------------------------------------------------------------------

def test_status_and_meta(lib):
    names = ["OK", "CANCELLED", "UNKNOWN", "INVALID_ARGUMENT",
             "DEADLINE_EXCEEDED", "NOT_FOUND", "ALREADY_EXISTS",
             "PERMISSION_DENIED", "RESOURCE_EXHAUSTED", "FAILED_PRECONDITION",
             "ABORTED", "OUT_OF_RANGE", "UNIMPLEMENTED", "INTERNAL",
             "UNAVAILABLE", "DATA_LOSS", "UNAUTHENTICATED"]
    for i, name in enumerate(names):
        out = out_buf(32)
        n = sz()
        rc = lib.angrpc_status_name(i, out, 32, ctypes.byref(n))
        ok(rc == OK and bytes_of(out, n.value) == name.encode() and out[n.value] == 0,
           f"status_name {i}: rc={rc} got={bytes_of(out, n.value)}")
    for code in [17, 99, -1, 1 << 40]:
        n = sz(0xDEAD)
        rc = lib.angrpc_status_name(code, None, 0, ctypes.byref(n))
        ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 7, f"status_name unknown {code} size")
        out = out_buf(16)
        rc = lib.angrpc_status_name(code, out, 16, ctypes.byref(n))
        ok(rc == OK and bytes_of(out, n.value) == b"UNKNOWN", f"status_name unknown {code}")
    rc = lib.angrpc_status_name(0, None, 0, None)
    ok(rc == ERR_INVALID_ARGUMENT, "status_name null out_len")

    def py_escape(b: bytes) -> bytes:
        out = bytearray()
        for c in b:
            if 0x20 <= c <= 0x24 or 0x26 <= c <= 0x7E:
                out.append(c)
            else:
                out += ("%%%02X" % c).encode()
        return bytes(out)

    rng = random.Random(123)
    samples = [b"", b"plain ascii", b"100% done", b"a%25b",
               b"line\nbreak\\quote\"", bytes(range(256)),
               bytes(rng.randrange(256) for _ in range(100))]
    for s in samples:
        want = py_escape(s)
        n = sz(0xDEAD)
        rc = lib.angrpc_message_escape(in_buf(s) if s else None, len(s), None, 0,
                                       ctypes.byref(n))
        ok(rc == (ERR_BUFFER_TOO_SMALL if want else OK) and n.value == len(want),
           f"escape size {s[:10]!r}: rc={rc} n={n.value} want={len(want)}")
        out = out_buf(len(want) + 1)
        rc = lib.angrpc_message_escape(in_buf(s) if s else None, len(s), out,
                                       len(want) + 1, ctypes.byref(n))
        ok(rc == OK and n.value == len(want) and bytes_of(out, n.value) == want and
           out[n.value] == 0, f"escape {s[:10]!r}")
        # Roundtrip through unescape.
        out2 = out_buf(len(s) + 1)
        n2 = sz()
        rc2 = lib.angrpc_message_unescape(out, n.value, out2, len(s) + 1,
                                          ctypes.byref(n2))
        ok(rc2 == OK and n2.value == len(s) and bytes_of(out2, n2.value) == s,
           f"unescape roundtrip {s[:10]!r}")
    permissive = [b"%", b"%2", b"%zz", b"abc%20def", b"%ff%00", b"%4A%4a", b"%%41"]
    for s in permissive:
        exp = bytearray()
        k = 0
        while k < len(s):
            if s[k:k + 1] == b"%" and k + 2 < len(s):
                try:
                    exp.append(int(s[k + 1:k + 3], 16))
                    k += 3
                    continue
                except ValueError:
                    pass
            exp.append(s[k])
            k += 1
        out = out_buf(len(s) + 4)
        n = sz()
        rc = lib.angrpc_message_unescape(in_buf(s), len(s), out, len(s) + 4,
                                         ctypes.byref(n))
        ok(rc == OK and bytes_of(out, n.value) == bytes(exp),
           f"permissive unescape {s!r}: {bytes_of(out, n.value)!r} != {bytes(exp)!r}")
    rc = lib.angrpc_message_escape(None, 1, out_buf(4), 4, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "escape null msg len>0")
    rc = lib.angrpc_message_escape(in_buf(b"x"), 1, None, 4, ctypes.byref(n))
    ok(rc == ERR_INVALID_ARGUMENT, "escape null out cap>0")

    # Timeouts.
    parse_cases = [
        (b"1S", 1_000_000_000), (b"100m", 100_000_000), (b"500u", 500_000),
        (b"100n", 100), (b"1H", 3_600_000_000_000), (b"1M", 60_000_000_000),
        (b"0n", 0), (b"01S", 1_000_000_000), (b"99999999n", 99_999_999),
        (b"5124095H", 5124095 * 3_600_000_000_000),
    ]
    for raw, want in parse_cases:
        ns = ctypes.c_uint64(0xDEAD)
        rc = lib.angrpc_timeout_parse(in_buf(raw), len(raw), ctypes.byref(ns))
        ok(rc == OK and ns.value == want, f"timeout_parse {raw!r}: rc={rc} ns={ns.value}")
    for raw in [b"", b"S", b"1s", b"1.5S", b"123456789n", b"99999999H",
                b"1X", b"+1S", b"-1S", b" 1S"]:
        ns = ctypes.c_uint64(0xDEAD)
        a = in_buf(raw) if raw else None
        rc = lib.angrpc_timeout_parse(a, len(raw), ctypes.byref(ns))
        ok(rc == ERR_INVALID and ns.value == 0, f"timeout_parse bad {raw!r}: rc={rc}")
    ns = ctypes.c_uint64(0xDEAD)
    rc = lib.angrpc_timeout_parse(in_buf(b"1S"), 2, None)
    ok(rc == ERR_INVALID_ARGUMENT and ns.value == 0xDEAD, "timeout_parse null out_ns")
    rc = lib.angrpc_timeout_parse(None, 1, ctypes.byref(ns))
    ok(rc == ERR_INVALID_ARGUMENT, "timeout_parse null data len>0")
    fmt_cases = [
        (0, "0n"), (1, "1n"), (999, "999n"), (1000, "1u"), (1500, "1u"),
        (999_999, "999u"), (1_000_000, "1m"), (123_456_789, "123m"),
        (1_000_000_000, "1S"), (60_000_000_000, "1M"),
        (3_600_000_000_000, "1H"), ((1 << 64) - 1, "5124095H"),
    ]
    for ns_val, want in fmt_cases:
        out = out_buf(32)
        n = sz()
        rc = lib.angrpc_timeout_format(ns_val, out, 32, ctypes.byref(n))
        ok(rc == OK and bytes_of(out, n.value) == want.encode() and out[n.value] == 0,
           f"timeout_format {ns_val}: rc={rc} got={bytes_of(out, n.value)!r}")
    n = sz()
    rc = lib.angrpc_timeout_format(1000, None, 0, ctypes.byref(n))
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == 2, "timeout_format size query")

    # HTTP mapping and status resolution.
    mapping = {400: 13, 401: 16, 403: 7, 404: 12, 429: 14, 502: 14, 503: 14,
               504: 14, 500: 2, 201: 2, 418: 2}
    for hs, want in mapping.items():
        got = lib.angrpc_http_status_to_code(hs)
        ok(got == want, f"http_status_to_code {hs}: got={got} want={want}")
    trailers_ok = pack_meta([("grpc-status", "0")])
    rc = lib.angrpc_status_resolve(200, True, in_buf(trailers_ok), len(trailers_ok))
    ok(rc == 0, "status_resolve ok")
    rc = lib.angrpc_status_resolve(200, True, in_buf(pack_meta([("grpc-message", "x")])),
                                   len(pack_meta([("grpc-message", "x")])))
    ok(rc == 2, "status_resolve missing status with trailers -> UNKNOWN")
    rc = lib.angrpc_status_resolve(200, False, None, 0)
    ok(rc == 13, "status_resolve no trailers -> INTERNAL")
    meta5 = pack_meta([("grpc-status", "5"), ("grpc-message", "nope")])
    rc = lib.angrpc_status_resolve(200, True, in_buf(meta5), len(meta5))
    ok(rc == 5, "status_resolve trailers status 5")
    for hs, want in mapping.items():
        m = pack_meta([("grpc-status", "0")])
        rc = lib.angrpc_status_resolve(hs, False, in_buf(m), len(m))
        ok(rc == want, f"status_resolve http {hs}: got={rc} want={want}")
    rc = lib.angrpc_status_resolve(200, True, None, 1)
    ok(rc == ERR_INVALID_ARGUMENT, "status_resolve null meta len>0")

    # Metadata builder.
    pairs = [("k", "v"), ("empty", ""), ("a-bin", "AQID")]
    h = lib.angrpc_meta_new()
    ok(h > 0, f"meta_new handle={h}")
    for k, v in pairs:
        kb, vb = k.encode(), v.encode()
        rc = lib.angrpc_meta_add(h, in_buf(kb), len(kb), in_buf(vb), len(vb))
        ok(rc == OK, f"meta_add {k}: rc={rc}")
    n = sz(0xDEAD)
    rc = lib.angrpc_meta_serialize(h, None, 0, ctypes.byref(n))
    want_meta = pack_meta(pairs)
    ok(rc == ERR_BUFFER_TOO_SMALL and n.value == len(want_meta), "meta_serialize size")
    out = out_buf(len(want_meta) + 1)
    rc = lib.angrpc_meta_serialize(h, out, len(want_meta) + 1, ctypes.byref(n))
    ok(rc == OK and n.value == len(want_meta) and
       bytes_of(out, n.value) == want_meta and out[n.value] == 0, "meta_serialize bytes")
    ok(lib.angrpc_meta_validate(h) == 0, "meta_validate valid")
    rc = lib.angrpc_meta_add(h, in_buf(b"Foo"), 3, in_buf(b"bar"), 3)
    ok(rc == OK, "meta_add invalid name accepted")
    ok(lib.angrpc_meta_validate(h) == GERR_META_NAME, "meta_validate invalid name")
    lib.angrpc_meta_free(h)
    h = lib.angrpc_meta_new()
    lib.angrpc_meta_add(h, in_buf(b"key-bin"), 7, in_buf(b"not!"), 4)
    ok(lib.angrpc_meta_validate(h) == GERR_META_BASE64, "meta_validate bad base64")
    lib.angrpc_meta_free(h)
    lib.angrpc_meta_free(0)
    lib.angrpc_meta_free(-7)
    ok(lib.angrpc_meta_add(0, None, 0, None, 0) == ERR_INVALID_ARGUMENT,
       "meta_add handle 0")
    ok(lib.angrpc_meta_add(-1, None, 0, None, 0) == ERR_INVALID_ARGUMENT,
       "meta_add handle -1")
    ok(lib.angrpc_meta_serialize(0, None, 0, ctypes.byref(n)) == ERR_INVALID_ARGUMENT,
       "meta_serialize handle 0")
    ok(lib.angrpc_meta_validate(0) == ERR_INVALID_ARGUMENT, "meta_validate handle 0")
    h2 = lib.angrpc_meta_new()
    ok(lib.angrpc_meta_add(h2, None, 1, None, 0) == ERR_INVALID_ARGUMENT,
       "meta_add null name len>0")
    ok(lib.angrpc_meta_add(h2, None, 0, None, 1) == ERR_INVALID_ARGUMENT,
       "meta_add null value len>0")
    ok(lib.angrpc_meta_add(h2, None, 0, None, 0) == OK, "meta_add empty null/0 allowed")
    lib.angrpc_meta_free(h2)

    # Core metadata validation vectors.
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
    for pairs, want in all_lists:
        m = pack_meta(pairs)
        h = lib.angrpc_meta_new()
        for k, v in pairs:
            kb, vb = k.encode(), v.encode()
            lib.angrpc_meta_add(h, in_buf(kb), len(kb), in_buf(vb), len(vb))
        got = lib.angrpc_meta_validate(h)
        ok(got == want, f"meta validate {pairs}: got={got} want={want}")
        lib.angrpc_meta_free(h)
    h = lib.angrpc_meta_new()
    lib.angrpc_meta_add(h, in_buf(b"a"), 1, in_buf(b"b"), 1)
    badmeta = b"\x05\x00\x00\x00ab"
    rc = lib.angrpc_meta_add(h, in_buf(badmeta), len(badmeta), None, 0)
    ok(rc == OK, "meta_add raw record as name")
    ok(lib.angrpc_meta_validate(h) == GERR_META_NAME, "meta validate invalid raw name")
    lib.angrpc_meta_free(h)

    # Header validation vectors (REQ_HDR / RESP_HDR from tests/grpc_test.py).
    REQ_HDR = [
        (":method", "POST"), (":scheme", "http"), (":authority", "localhost"),
        (":path", "/benchmark.BenchmarkService/GetSum"), ("te", "trailers"),
        ("content-type", "application/grpc+proto"),
    ]
    RESP_HDR = [(":status", "200"), ("content-type", "application/grpc+proto")]
    m = pack_meta(REQ_HDR)
    enc = ctypes.c_uint32(0xDEAD)
    rc = lib.angrpc_request_headers_validate(in_buf(m), len(m), ctypes.byref(enc))
    ok(rc == 0 and enc.value == 0, f"req headers valid: rc={rc} enc={enc.value}")
    for enc_name, enc_val in [("identity", 0), ("gzip", 1), ("deflate", 2)]:
        m = pack_meta(REQ_HDR + [("grpc-encoding", enc_name)])
        enc = ctypes.c_uint32(0xDEAD)
        rc = lib.angrpc_request_headers_validate(in_buf(m), len(m), ctypes.byref(enc))
        ok(rc == 0 and enc.value == enc_val, f"req headers encoding {enc_name}: rc={rc} enc={enc.value}")
    bad_req = [
        ([(":method", "GET")] + REQ_HDR[1:], GERR_PSEUDO),
        (REQ_HDR[:1] + [(":scheme", "ftp")] + REQ_HDR[2:], GERR_PSEUDO),
        (REQ_HDR[:3] + [(":path", "/noslash"), ("te", "trailers"),
                        ("content-type", "application/grpc")], GERR_PSEUDO),
        (REQ_HDR[:2] + [(":authority", ""), (":path", "/a/b"), ("te", "trailers"),
                        ("content-type", "application/grpc")], GERR_PSEUDO),
        (REQ_HDR[:4] + [("content-type", "application/grpc")], GERR_MISSING_TE),
        (REQ_HDR[:4] + [("te", "gzip"), ("content-type", "application/grpc")], GERR_MISSING_TE),
        (REQ_HDR[:4] + [("te", "trailers"), ("content-type", "text/plain")], GERR_CONTENT_TYPE),
        (REQ_HDR + [("Bad", "x")], GERR_META_NAME),
        (REQ_HDR + [("x", "a\x01b")], GERR_META_VALUE),
        (REQ_HDR + [("grpc-encoding", "snappy")], GERR_ENCODING),
        (REQ_HDR + [("grpc-timeout", "1X")], GERR_TIMEOUT),
        (REQ_HDR + [(":path", "/a/b")], GERR_PSEUDO),
        ([(":method", "POST"), (":method", "POST")] + REQ_HDR[1:], GERR_META_DUP),
        (REQ_HDR + [("x-bin", "notb64!")], GERR_META_BASE64),
    ]
    for pairs, want in bad_req:
        m = pack_meta(pairs)
        enc = ctypes.c_uint32(0xDEAD)
        rc = lib.angrpc_request_headers_validate(in_buf(m), len(m), ctypes.byref(enc))
        ok(rc == want and enc.value == 0, f"req headers bad {pairs[-1]}: rc={rc} want={want} enc={enc.value}")
    # Malformed metadata record.
    m = b"\x05\x00\x00\x00ab"
    rc = lib.angrpc_request_headers_validate(in_buf(m), len(m), None)
    ok(rc == GERR_META_VALUE, f"req headers malformed record rc={rc}")
    rc = lib.angrpc_request_headers_validate(None, 1, None)
    ok(rc == ERR_INVALID_ARGUMENT, "req headers null meta len>0")

    m = pack_meta(RESP_HDR)
    enc = ctypes.c_uint32(0xDEAD)
    http = ctypes.c_uint64(0xDEAD)
    rc = lib.angrpc_response_headers_validate(in_buf(m), len(m), ctypes.byref(enc),
                                              ctypes.byref(http))
    ok(rc == 0 and enc.value == 0 and http.value == 200,
       f"resp headers valid: rc={rc} enc={enc.value} http={http.value}")
    m = pack_meta(RESP_HDR + [("grpc-encoding", "gzip")])
    rc = lib.angrpc_response_headers_validate(in_buf(m), len(m), ctypes.byref(enc),
                                              ctypes.byref(http))
    ok(rc == 0 and enc.value == 1 and http.value == 200,
       f"resp headers gzip: rc={rc} enc={enc.value} http={http.value}")
    m = pack_meta([(":status", "503"), ("content-type", "application/grpc")])
    rc = lib.angrpc_response_headers_validate(in_buf(m), len(m), ctypes.byref(enc),
                                              ctypes.byref(http))
    ok(rc == 0 and http.value == 503, f"resp headers 503: rc={rc} http={http.value}")
    m = pack_meta([(":status", "200")])
    rc = lib.angrpc_response_headers_validate(in_buf(m), len(m), ctypes.byref(enc),
                                              ctypes.byref(http))
    ok(rc == GERR_CONTENT_TYPE and enc.value == 0 and http.value == 200,
       f"resp headers missing content-type: rc={rc} enc={enc.value} http={http.value}")


def main():
    lib = load_lib()
    test_varint(lib)
    test_fields(lib)
    test_frames(lib)
    test_status_and_meta(lib)
    total = STATS["checks"]
    fail = len(STATS["failures"])
    print(f"capi_smoke: {total} checks, {fail} failures")
    if fail:
        for m in STATS["failures"][30:]:
            print("FAIL:", m)
        sys.exit(1)


if __name__ == "__main__":
    main()
