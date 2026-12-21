#!/usr/bin/env python3
"""Full C ABI smoke and differential tests for angrpc.

Covers all-wire-type field helpers, compression/decompression and compressed
frames, status/metadata parsing, the full sans-IO call handle (unary and all
three streaming types, deadline/cancel/RST, events, trailers-only), and the
schema-backed message API with nested/packed/map/oneof/unknown/proto2-required
differential checks against the Python protobuf oracle.
"""
from __future__ import annotations

import base64
import ctypes
import gzip
import random
import struct
import sys
import zlib
from pathlib import Path

from testutil import (BUILD_DIR, ROOT, ensure_proto_importable, generate_schemas,
                      load_schema_pool)

ensure_proto_importable()
from google.protobuf import json_format  # noqa: E402

LIB_PATH = BUILD_DIR / "libangrpc.so"

OK = 0
ERR_INVALID_ARGUMENT = -1
ERR_NO_MEMORY = -2
ERR_BUFFER_TOO_SMALL = -3
ERR_TRUNCATED = -4
ERR_INVALID = -5
ERR_TOO_LARGE = -6
ERR_FLAG = -7
ERR_UTF8 = -8
ERR_SCHEMA = -9
ERR_NOT_FOUND = -10

P_U8 = ctypes.POINTER(ctypes.c_uint8)
P_U32 = ctypes.POINTER(ctypes.c_uint32)
P_U64 = ctypes.POINTER(ctypes.c_uint64)
P_I64 = ctypes.POINTER(ctypes.c_int64)
P_I32 = ctypes.POINTER(ctypes.c_int32)
P_F32 = ctypes.POINTER(ctypes.c_float)
P_F64 = ctypes.POINTER(ctypes.c_double)
P_BOOL = ctypes.POINTER(ctypes.c_bool)
P_SIZE = ctypes.POINTER(ctypes.c_size_t)

STATS = {"checks": 0, "failures": []}


def ok(cond, msg):
    STATS["checks"] += 1
    if not cond:
        STATS["failures"].append(msg)
        if len(STATS["failures"]) <= 40:
            print("FAIL:", msg)


def load_lib():
    if not LIB_PATH.exists():
        sys.exit(f"missing {LIB_PATH}; run `make lib`")
    lib = ctypes.CDLL(str(LIB_PATH))
    c_i64, c_u64, c_u32, c_i32 = (ctypes.c_int64, ctypes.c_uint64,
                                  ctypes.c_uint32, ctypes.c_int32)
    c_bool, c_size, c_f32, c_f64 = (ctypes.c_bool, ctypes.c_size_t,
                                    ctypes.c_float, ctypes.c_double)

    def sig(name, restype, *argtypes):
        fn = getattr(lib, name)
        fn.restype = restype
        fn.argtypes = list(argtypes)
        return fn

    # Existing symbols referenced for compatibility.
    for name in ("angrpc_meta_new", "angrpc_meta_add", "angrpc_meta_serialize",
                 "angrpc_meta_validate", "angrpc_meta_free"):
        getattr(lib, name)
    lib.angrpc_meta_new.restype = c_i64
    lib.angrpc_meta_add.argtypes = [c_i64, P_U8, c_size, P_U8, c_size]
    lib.angrpc_meta_add.restype = c_i64
    lib.angrpc_meta_free.argtypes = [c_i64]
    lib.angrpc_meta_free.restype = None

    # Field helpers.
    sig("angrpc_field_get_fixed32", c_i64, P_U8, c_size, c_u32, P_U32, P_BOOL)
    sig("angrpc_field_get_fixed64", c_i64, P_U8, c_size, c_u32, P_U64, P_BOOL)
    sig("angrpc_field_get_float", c_i64, P_U8, c_size, c_u32, P_F32, P_BOOL)
    sig("angrpc_field_get_double", c_i64, P_U8, c_size, c_u32, P_F64, P_BOOL)
    sig("angrpc_field_get_sint32", c_i64, P_U8, c_size, c_u32, P_I32, P_BOOL)
    sig("angrpc_field_get_sint64", c_i64, P_U8, c_size, c_u32, P_I64, P_BOOL)
    sig("angrpc_field_get_bool", c_i64, P_U8, c_size, c_u32, P_BOOL, P_BOOL)
    sig("angrpc_field_put_fixed32", c_i64, P_U8, c_size, c_u32, c_u32, P_SIZE)
    sig("angrpc_field_put_fixed64", c_i64, P_U8, c_size, c_u32, c_u64, P_SIZE)
    sig("angrpc_field_put_float", c_i64, P_U8, c_size, c_u32, c_f32, P_SIZE)
    sig("angrpc_field_put_double", c_i64, P_U8, c_size, c_u32, c_f64, P_SIZE)
    sig("angrpc_field_put_sint32", c_i64, P_U8, c_size, c_u32, c_i32, P_SIZE)
    sig("angrpc_field_put_sint64", c_i64, P_U8, c_size, c_u32, c_i64, P_SIZE)
    sig("angrpc_field_put_bool", c_i64, P_U8, c_size, c_u32, c_bool, P_SIZE)
    sig("angrpc_field_get_raw", c_i64, P_U8, c_size, c_u32, P_U8, c_size,
        P_SIZE, P_BOOL)

    # Compression / frames.
    sig("angrpc_compress", c_i64, c_u32, P_U8, c_size, P_U8, c_size, P_SIZE)
    sig("angrpc_decompress", c_i64, c_u32, P_U8, c_size, c_u64, P_U8, c_size,
        P_SIZE)
    sig("angrpc_frame_encode_compressed", c_i64, P_U8, c_size, c_u32, c_u64,
        P_U8, c_size, P_SIZE)
    sig("angrpc_frame_decode_ext", c_i64, P_U8, c_size, c_u32, c_u64, P_U8,
        c_size, P_SIZE, P_U64, P_U32)

    # Meta / status.
    sig("angrpc_meta_count", c_i64, P_U8, c_size, P_U64)
    sig("angrpc_meta_get", c_i64, P_U8, c_size, P_U8, c_size, P_U8, c_size,
        P_SIZE, P_BOOL)
    sig("angrpc_status_parse_meta", c_i64, P_U8, c_size, P_I64, P_BOOL, P_I64)
    sig("angrpc_status_message_from_meta", c_i64, P_U8, c_size, P_U8, c_size,
        P_SIZE, P_BOOL)
    sig("angrpc_status_details_from_meta", c_i64, P_U8, c_size, P_U8, c_size,
        P_SIZE, P_BOOL)
    sig("angrpc_status_details_message_from_meta", c_i64, P_U8, c_size, P_U8,
        c_size, P_SIZE, P_BOOL)
    sig("angrpc_status_details_code_from_meta", c_i64, P_U8, c_size, P_I64,
        P_BOOL)

    # Call handle.
    sig("angrpc_call_new", c_i64, c_u32, c_u32)
    sig("angrpc_call_free", None, c_i64)
    sig("angrpc_call_reset", c_i64, c_i64)
    sig("angrpc_call_begin_request", c_i64, c_i64, P_U8, c_size)
    sig("angrpc_call_on_headers", c_i64, c_i64, P_U8, c_size)
    sig("angrpc_call_on_trailers", c_i64, c_i64, P_U8, c_size)
    sig("angrpc_call_on_data", c_i64, c_i64, P_U8, c_size, c_bool)
    sig("angrpc_call_on_message", c_i64, c_i64, P_U8, c_size)
    sig("angrpc_call_on_end_stream", c_i64, c_i64)
    sig("angrpc_call_on_rst", c_i64, c_i64, c_u64)
    sig("angrpc_call_request_close", c_i64, c_i64)
    sig("angrpc_call_set_limits", c_i64, c_i64, c_u64, c_u64)
    sig("angrpc_call_set_deadline", c_i64, c_i64, c_u64)
    sig("angrpc_call_set_timeout", c_i64, c_i64, c_u64, c_u64)
    sig("angrpc_call_deadline_ns", c_i64, c_i64, P_U64)
    sig("angrpc_call_check_timeout", c_i64, c_i64, c_u64)
    sig("angrpc_call_cancel", c_i64, c_i64)
    sig("angrpc_call_take_rst", c_i64, c_i64)
    sig("angrpc_call_rst_needed", c_i64, c_i64)
    sig("angrpc_call_set_send_encoding", c_i64, c_i64, c_u32)
    sig("angrpc_call_get_send_encoding", c_i64, c_i64)
    sig("angrpc_call_send_message", c_i64, c_i64, P_U8, c_size, c_u32, P_U8,
        c_size, P_SIZE, P_BOOL)
    sig("angrpc_call_state", c_i64, c_i64)
    sig("angrpc_call_failed", c_i64, c_i64)
    sig("angrpc_call_http_status", c_i64, c_i64)
    sig("angrpc_call_message_count", c_i64, c_i64)
    sig("angrpc_call_status_code", c_i64, c_i64)
    sig("angrpc_call_status_message", c_i64, c_i64, P_U8, c_size, P_SIZE,
        P_BOOL)
    sig("angrpc_call_status_details", c_i64, c_i64, P_U8, c_size, P_SIZE,
        P_BOOL)
    sig("angrpc_call_status_details_message", c_i64, c_i64, P_U8, c_size,
        P_SIZE, P_BOOL)
    sig("angrpc_call_status_details_code", c_i64, c_i64, P_I64, P_BOOL)
    sig("angrpc_call_trailers", c_i64, c_i64, P_U8, c_size, P_SIZE)
    sig("angrpc_call_event_count", c_i64, c_i64)
    sig("angrpc_call_event_type", c_i64, c_i64, c_u64)
    sig("angrpc_call_event_code", c_i64, c_i64, c_u64)
    sig("angrpc_call_event_seq", c_i64, c_i64, c_u64)
    sig("angrpc_call_event_compressed", c_i64, c_i64, c_u64)
    sig("angrpc_call_event_data", c_i64, c_i64, c_u64, P_U8, c_size, P_SIZE)
    sig("angrpc_call_event_len", c_i64, c_i64, c_u64)
    sig("angrpc_call_events_clear", c_i64, c_i64)

    # Schema / message.
    sig("angrpc_schema_load", c_i64, P_U8, c_size, P_I64)
    sig("angrpc_schema_free", None, c_i64)
    sig("angrpc_schema_msg_count", c_i64, c_i64, P_U64)
    sig("angrpc_schema_find_msg", c_i64, c_i64, P_U8, c_size, P_U64)
    sig("angrpc_schema_field_info", c_i64, c_i64, c_u64, c_u32, P_U64, P_U32,
        P_U32, P_BOOL, P_I64, P_BOOL)
    sig("angrpc_message_new", c_i64, c_i64, c_u64)
    sig("angrpc_message_free", None, c_i64)
    sig("angrpc_message_clear", c_i64, c_i64)
    sig("angrpc_message_validate_required", c_i64, c_i64)
    sig("angrpc_message_decode", c_i64, c_i64, P_U8, c_size)
    sig("angrpc_message_encode", c_i64, c_i64, P_U8, c_size, P_SIZE)
    sig("angrpc_message_set_u64", c_i64, c_i64, c_u32, c_u64)
    sig("angrpc_message_set_i64", c_i64, c_i64, c_u32, c_i64)
    sig("angrpc_message_set_bool", c_i64, c_i64, c_u32, c_bool)
    sig("angrpc_message_set_f64", c_i64, c_i64, c_u32, c_f64)
    sig("angrpc_message_set_f32", c_i64, c_i64, c_u32, c_f32)
    sig("angrpc_message_set_bytes", c_i64, c_i64, c_u32, P_U8, c_size)
    sig("angrpc_message_set_string", c_i64, c_i64, c_u32, P_U8, c_size)
    sig("angrpc_message_set_msg", c_i64, c_i64, c_u32, c_i64)
    sig("angrpc_message_add_u64", c_i64, c_i64, c_u32, c_u64)
    sig("angrpc_message_add_i64", c_i64, c_i64, c_u32, c_i64)
    sig("angrpc_message_add_bool", c_i64, c_i64, c_u32, c_bool)
    sig("angrpc_message_add_f64", c_i64, c_i64, c_u32, c_f64)
    sig("angrpc_message_add_f32", c_i64, c_i64, c_u32, c_f32)
    sig("angrpc_message_add_bytes", c_i64, c_i64, c_u32, P_U8, c_size)
    sig("angrpc_message_add_string", c_i64, c_i64, c_u32, P_U8, c_size)
    sig("angrpc_message_add_msg", c_i64, c_i64, c_u32, c_i64)
    sig("angrpc_message_field_count", c_i64, c_i64)
    sig("angrpc_message_field_info", c_i64, c_i64, c_u64, P_U32, P_U32,
        P_BOOL, P_U32, P_BOOL)
    sig("angrpc_message_field_find", c_i64, c_i64, c_u32, c_u64, P_I64)
    sig("angrpc_message_field_u64", c_i64, c_i64, c_u64, P_U64)
    sig("angrpc_message_field_i64", c_i64, c_i64, c_u64, P_I64)
    sig("angrpc_message_field_f64", c_i64, c_i64, c_u64, P_F64)
    sig("angrpc_message_field_f32", c_i64, c_i64, c_u64, P_F32)
    sig("angrpc_message_field_bytes", c_i64, c_i64, c_u64, P_U8, c_size,
        P_SIZE)
    sig("angrpc_message_field_string", c_i64, c_i64, c_u64, P_U8, c_size,
        P_SIZE)
    sig("angrpc_message_field_child", c_i64, c_i64, c_u64)
    return _Wrap(lib)


class _Wrap:
    """Auto-wrap Python bytes/bytearray arguments for ctypes pointer params."""

    def __init__(self, inner):
        self._inner = inner

    def __getattr__(self, name):
        fn = getattr(self._inner, name)

        def call(*args):
            cargs = []
            for a in args:
                if isinstance(a, (bytes, bytearray, memoryview)):
                    raw = bytes(a)
                    arr = (ctypes.c_uint8 * max(len(raw), 1))()
                    if raw:
                        ctypes.memmove(arr, raw, len(raw))
                    cargs.append(arr)
                else:
                    cargs.append(a)
            return fn(*cargs)

        return call


lib = load_lib()


def buf(data: bytes | None):
    if data is None:
        return None
    if not data:
        return (ctypes.c_uint8 * 1)()
    return (ctypes.c_uint8 * len(data)).from_buffer_copy(data)


def out(cap: int):
    return (ctypes.c_uint8 * max(cap, 1))()


def sz(v=0):
    return ctypes.c_size_t(v)


def u64(v=0):
    return ctypes.c_uint64(v)


def u32(v=0):
    return ctypes.c_uint32(v)


def i64(v=0):
    return ctypes.c_int64(v)


def boolean(v=False):
    return ctypes.c_bool(v)


def as_bytes(arr, n):
    return bytes(arr[i] for i in range(n))


def pack_meta(pairs):
    out_b = bytearray()
    for name, val in pairs:
        if isinstance(name, str):
            name = name.encode()
        if isinstance(val, str):
            val = val.encode()
        out_b += struct.pack("<I", len(name)) + name
        out_b += struct.pack("<I", len(val)) + val
    return bytes(out_b)


REQ_META = pack_meta([
    (":method", "POST"), (":scheme", "http"),
    (":path", "/benchmark.BenchmarkService/GetSum"),
    (":authority", "localhost"), ("te", "trailers"),
    ("content-type", "application/grpc+proto"),
    ("x-test", "abc"), ("x-bin-bin", base64.b64encode(b"\x00\x01\xff").decode()),
])
RESP_META = pack_meta([(":status", "200"),
                       ("content-type", "application/grpc+proto"),
                       ("x-resp", "yes")])
RESP_META_GZIP = pack_meta([(":status", "200"),
                            ("content-type", "application/grpc+proto"),
                            ("grpc-encoding", "gzip")])
TRAILERS_OK = pack_meta([("grpc-status", "0"), ("x-tail", "t")])


def varint(n: int) -> bytes:
    out_b = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out_b.append(b | 0x80)
        else:
            out_b.append(b)
            return bytes(out_b)


def gframe(payload: bytes, flag: int = 0) -> bytes:
    return bytes([flag]) + struct.pack(">I", len(payload)) + payload


def test_field_wire_types():
    outb = out(128)
    n = sz()
    # Tag + value encoders for every scalar wire type.
    vals = []
    checks = [
        (lib.angrpc_field_put_double, (1, 1.5), "double"),
        (lib.angrpc_field_put_float, (2, -2.25), "float"),
        (lib.angrpc_field_put_fixed64, (6, 0x1122334455667788), "fixed64"),
        (lib.angrpc_field_put_fixed32, (7, 0x89ABCDEF), "fixed32"),
        (lib.angrpc_field_put_bool, (8, True), "bool"),
        (lib.angrpc_field_put_sint32, (15, -123456), "sint32"),
        (lib.angrpc_field_put_sint64, (16, -9876543210123), "sint64"),
    ]
    for fn, args, _ in checks:
        tmp = out(128)
        rc = fn(tmp, 128, *args, ctypes.byref(n))
        ok(rc == OK, f"field put rc={rc}")
        vals.append(as_bytes(tmp, n.value))
    raw = b"".join(vals)
    # Encode matches Python protobuf Scalars for the same fields.
    pool, factory = load_schema_pool("complex")
    Scalars = factory.GetPrototype(pool.FindMessageTypeByName("test.Scalars"))
    sc = Scalars(d=1.5, f=-2.25, fx64=0x1122334455667788,
                 fx32=0x89ABCDEF, si32=-123456, si64=-9876543210123, b=True)
    ok(raw == sc.SerializeToString(), "all-wire field encode matches Python protobuf")
    # Decode each back.
    v32 = u32(); v64 = u64(); vf32 = ctypes.c_float(); vf64 = ctypes.c_double()
    si32 = ctypes.c_int32(); si64 = ctypes.c_int64(); vb = boolean()
    found = boolean()
    rc = lib.angrpc_field_get_double(raw, len(raw), 1, ctypes.byref(vf64), ctypes.byref(found))
    ok(rc == OK and found.value and abs(vf64.value - 1.5) < 1e-12, "get double")
    rc = lib.angrpc_field_get_float(raw, len(raw), 2, ctypes.byref(vf32), ctypes.byref(found))
    ok(rc == OK and found.value and abs(vf32.value + 2.25) < 1e-6, "get float")
    rc = lib.angrpc_field_get_fixed64(raw, len(raw), 6, ctypes.byref(v64), ctypes.byref(found))
    ok(rc == OK and found.value and v64.value == 0x1122334455667788, "get fixed64")
    rc = lib.angrpc_field_get_fixed32(raw, len(raw), 7, ctypes.byref(v32), ctypes.byref(found))
    ok(rc == OK and found.value and v32.value == 0x89ABCDEF, "get fixed32")
    rc = lib.angrpc_field_get_sint32(raw, len(raw), 15, ctypes.byref(si32), ctypes.byref(found))
    ok(rc == OK and found.value and si32.value == -123456, "get sint32")
    rc = lib.angrpc_field_get_sint64(raw, len(raw), 16, ctypes.byref(si64), ctypes.byref(found))
    ok(rc == OK and found.value and si64.value == -9876543210123, "get sint64")
    rc = lib.angrpc_field_get_bool(raw, len(raw), 8, ctypes.byref(vb), ctypes.byref(found))
    ok(rc == OK and found.value and vb.value is True, "get bool")
    # Missing / wrong wire type returns found=false.
    rc = lib.angrpc_field_get_double(raw, len(raw), 7, ctypes.byref(vf64), ctypes.byref(found))
    ok(rc == OK and not found.value, "wrong wire type treated as absent")
    # Raw pass-through of an unknown fixed32 field.
    raw_out = out(64)
    n2 = sz()
    rc = lib.angrpc_field_get_raw(raw, len(raw), 7, raw_out, 64, ctypes.byref(n2), ctypes.byref(found))
    ok(rc == OK and found.value and as_bytes(raw_out, n2.value) == vals[3],
       "field_get_raw fixed32 bytes")
    # Raw unknown varint round-trip appended message.
    unk = b"\x08\x05"
    rc = lib.angrpc_field_get_raw(unk, len(unk), 1, raw_out, 64, ctypes.byref(n2), ctypes.byref(found))
    ok(rc == OK and found.value and as_bytes(raw_out, n2.value) == unk,
       "field_get_raw unknown varint")
    # Buffer size query semantics.
    rc = lib.angrpc_field_get_raw(unk, len(unk), 1, None, 0, ctypes.byref(n2), ctypes.byref(found))
    ok(rc == ERR_BUFFER_TOO_SMALL and n2.value == 2 and found.value,
       "field_get_raw size query")


def test_compression_and_frames():
    msg = bytes(range(256)) * 300  # 76.8 KiB
    comp = out(len(msg) + 1024)
    n = sz()
    for enc, pyc in ((1, gzip.compress), (2, zlib.compress)):
        rc = lib.angrpc_compress(enc, buf(msg), len(msg), comp, len(msg) + 1024, ctypes.byref(n))
        ok(rc == OK and n.value > 0, f"compress enc={enc} rc={rc}")
        blob = as_bytes(comp, n.value)
        if enc == 1:
            ok(gzip.decompress(blob) == msg, "gzip output decompresses in Python")
        else:
            ok(zlib.decompress(blob) == msg, "deflate output decompresses in Python")
        dec = out(len(msg) + 16)
        dn = sz()
        rc = lib.angrpc_decompress(enc, buf(blob), len(blob), len(msg), dec, len(msg) + 16,
                                   ctypes.byref(dn))
        ok(rc == OK and as_bytes(dec, dn.value) == msg, f"decompress enc={enc} rc={rc}")
        # Frame round-trip.
        fr = out(len(msg) + 2048)
        fn = sz()
        rc = lib.angrpc_frame_encode_compressed(buf(msg), len(msg), enc, 4 * 1024 * 1024,
                                                fr, len(msg) + 2048, ctypes.byref(fn))
        ok(rc == OK and fn.value > 0 and as_bytes(fr, 1)[0] == 1,
           f"frame_encode_compressed enc={enc}")
        fr_bytes = as_bytes(fr, fn.value)
        dec2 = out(len(msg) + 16)
        dn2 = sz(); used = u64(99); flag = u32(9)
        rc = lib.angrpc_frame_decode_ext(buf(fr_bytes), len(fr_bytes), enc,
                                         4 * 1024 * 1024, dec2, len(msg) + 16,
                                         ctypes.byref(dn2), ctypes.byref(used), ctypes.byref(flag))
        ok(rc == OK and flag.value == 1 and used.value == len(fr_bytes)
           and as_bytes(dec2, dn2.value) == msg, f"frame_decode_ext enc={enc} rc={rc}")
        # Wrong encoding for compressed flag -> invalid.
        rc = lib.angrpc_frame_decode_ext(buf(fr_bytes), len(fr_bytes), 0,
                                         4 * 1024 * 1024, dec2, len(msg) + 16,
                                         ctypes.byref(dn2), ctypes.byref(used), ctypes.byref(flag))
        ok(rc == ERR_INVALID, "compressed flag with identity encoding invalid")
    # Decompression bomb bound -> TOO_LARGE.
    zeros = b"\x00" * 200000
    zblob = zlib.compress(zeros)
    small = out(1024)
    sn = sz()
    rc = lib.angrpc_decompress(2, buf(zblob), len(zblob), 1024, small, 1024, ctypes.byref(sn))
    ok(rc == ERR_TOO_LARGE, f"decompress bomb bound rc={rc}")
    bad = b"not compressed"
    rc = lib.angrpc_decompress(2, buf(bad), len(bad), 1024, small, 1024, ctypes.byref(sn))
    ok(rc == ERR_INVALID, f"decompress corrupt rc={rc}")
    # Identity frame with max_msg limit.
    fr = out(64); fn = sz()
    big = b"x" * 200
    rc = lib.angrpc_frame_encode(b"abc", 3, 4, fr, 64, ctypes.byref(fn))
    ok(rc == OK, "plain frame encode")
    rc = lib.angrpc_frame_decode_ext(fr, fn.value, 0, 2, out(64), 64, ctypes.byref(sn),
                                     ctypes.byref(used), ctypes.byref(flag))
    ok(rc == ERR_TOO_LARGE, "identity frame max_msg limit")
    # Truncated / bad flag.
    rc = lib.angrpc_frame_decode_ext(fr, 4, 0, 100, out(64), 64, ctypes.byref(sn),
                                     ctypes.byref(used), ctypes.byref(flag))
    ok(rc == ERR_TRUNCATED, "truncated frame ext")
    badflag = bytes([2, 0, 0, 0, 0])
    rc = lib.angrpc_frame_decode_ext(buf(badflag), 5, 0, 100, out(64), 64, ctypes.byref(sn),
                                     ctypes.byref(used), ctypes.byref(flag))
    ok(rc == ERR_FLAG, "bad compressed flag")


def test_status_and_meta():
    msg = b"boom"
    det = b"\x08\x05\x12" + varint(len(msg)) + msg  # google.rpc.Status{code=5,message="boom"}
    meta = pack_meta([
        ("grpc-status", "5"), ("grpc-message", "boom%20now"),
        ("grpc-status-details-bin", base64.b64encode(det).decode()),
        ("x-custom", "v1"), ("x-custom", "v2"),
    ])
    cnt = u64(99)
    rc = lib.angrpc_meta_count(buf(meta), len(meta), ctypes.byref(cnt))
    ok(rc == OK and cnt.value == 5, f"meta_count rc={rc} cnt={cnt.value}")
    outb = out(64); n = sz(); found = boolean()
    rc = lib.angrpc_meta_get(buf(meta), len(meta), buf(b"grpc-message"), 12,
                             outb, 64, ctypes.byref(n), ctypes.byref(found))
    ok(rc == OK and found.value and as_bytes(outb, n.value) == b"boom%20now", "meta_get")
    rc = lib.angrpc_meta_get(buf(meta), len(meta), buf(b"x-custom"), 8,
                             outb, 64, ctypes.byref(n), ctypes.byref(found))
    ok(rc == OK and found.value and as_bytes(outb, n.value) == b"v1", "meta_get repeat first")
    rc = lib.angrpc_meta_get(buf(meta), len(meta), buf(b"absent"), 6,
                             outb, 64, ctypes.byref(n), ctypes.byref(found))
    ok(rc == OK and not found.value and n.value == 0, "meta_get absent")
    code = i64(-1); has = boolean(); err = i64(-1)
    rc = lib.angrpc_status_parse_meta(buf(meta), len(meta), ctypes.byref(code),
                                      ctypes.byref(has), ctypes.byref(err))
    ok(rc == OK and code.value == 5 and has.value and err.value == 0,
       f"status_parse_meta code={code.value} err={err.value}")
    h = boolean()
    rc = lib.angrpc_status_message_from_meta(buf(meta), len(meta), outb, 64,
                                             ctypes.byref(n), ctypes.byref(h))
    ok(rc == OK and h.value and as_bytes(outb, n.value) == b"boom now", "status message unescape")
    dout = out(64); dn = sz()
    rc = lib.angrpc_status_details_from_meta(buf(meta), len(meta), dout, 64,
                                             ctypes.byref(dn), ctypes.byref(h))
    ok(rc == OK and h.value and as_bytes(dout, dn.value) == det, "status details decoded")
    rc = lib.angrpc_status_details_message_from_meta(buf(meta), len(meta), outb, 64,
                                                     ctypes.byref(n), ctypes.byref(h))
    ok(rc == OK and h.value and as_bytes(outb, n.value) == msg, "details message")
    dc = i64(-1)
    rc = lib.angrpc_status_details_code_from_meta(buf(meta), len(meta),
                                                  ctypes.byref(dc), ctypes.byref(h))
    ok(rc == OK and h.value and dc.value == 5, "details code")
    # Inconsistent details (status OK with details code 5) -> err 20.
    bad = pack_meta([("grpc-status", "0"),
                     ("grpc-status-details-bin", base64.b64encode(det).decode())])
    rc = lib.angrpc_status_parse_meta(buf(bad), len(bad), ctypes.byref(code),
                                      ctypes.byref(has), ctypes.byref(err))
    ok(rc == OK and err.value == 20, f"status details inconsistency err={err.value}")


def send_call_msg(h, msg: bytes, enc: int = 0):
    probe = out(len(msg) + 512)
    pn = sz(); comp = boolean()
    rc = lib.angrpc_call_send_message(h, buf(msg), len(msg), enc, probe,
                                      len(msg) + 512, ctypes.byref(pn), ctypes.byref(comp))
    return rc, as_bytes(probe, pn.value), comp.value


def test_call_unary_and_streams():
    # Invalid request metadata maps to grpc_err_missing_te (18).
    cbad = lib.angrpc_call_new(0, 0)
    bad_meta = pack_meta([(":method", "POST"), (":scheme", "http"),
                          (":path", "/benchmark.BenchmarkService/GetSum"),
                          (":authority", "localhost"),
                          ("content-type", "application/grpc")])
    rc = lib.angrpc_call_begin_request(cbad, buf(bad_meta), len(bad_meta))
    ok(rc == 18 and lib.angrpc_call_failed(cbad) == 18, "call request header error 18")
    lib.angrpc_call_free(cbad)

    # Unary client/server round trip with gzip response, metadata and details.
    c = lib.angrpc_call_new(0, 0)
    ok(c > 0, "call_new client")
    ok(lib.angrpc_call_set_send_encoding(c, 1) == OK, "set send encoding")
    ok(lib.angrpc_call_get_send_encoding(c) == 1, "get send encoding")
    ok(lib.angrpc_call_begin_request(c, buf(REQ_META), len(REQ_META)) == 0, "begin request")
    ok(lib.angrpc_call_state(c) == 1, "client req_headers state")
    # Size query must not commit or mutate state.
    need = sz()
    rc = lib.angrpc_call_send_message(c, buf(b"\x08\x03\x10\x04"), 4, 0, None, 0,
                                      ctypes.byref(need), None)
    ok(rc == ERR_BUFFER_TOO_SMALL and need.value == 9, "call send size query")
    ok(lib.angrpc_call_state(c) == 1, "size query did not mutate state")
    rc, fr, comp = send_call_msg(c, b"\x08\x03\x10\x04", 0)
    ok(rc == 0 and len(fr) == 9 and fr[:5] == b"\x00\x00\x00\x00\x04" and not comp,
       "call send identity frame")
    ok(lib.angrpc_call_request_close(c) == 0, "request_close")
    ok(lib.angrpc_call_state(c) == 2, "client req_closed state")

    s = lib.angrpc_call_new(1, 0)
    ok(s > 0, "call_new server")
    ok(lib.angrpc_call_on_headers(s, buf(REQ_META), len(REQ_META)) == 0, "server request headers")
    ev0 = lib.angrpc_call_event_count(s)
    ok(ev0 >= 1 and lib.angrpc_call_event_type(s, 0) == 1, "server request headers event")
    rc = lib.angrpc_call_on_data(s, buf(fr), len(fr), True)
    ok(rc == 0 and lib.angrpc_call_message_count(s) == 1, "server on_data message")
    ok(lib.angrpc_call_state(s) == 2, "server req_closed")
    # Read delivered message event.
    evn = lib.angrpc_call_event_count(s)
    ok(evn >= 2 and lib.angrpc_call_event_type(s, 1) == 3, "server message event")
    mout = out(16); mn = sz()
    rc = lib.angrpc_call_event_data(s, 1, mout, 16, ctypes.byref(mn))
    ok(rc == 0 and as_bytes(mout, mn.value) == b"\x08\x03\x10\x04", "server message payload")
    ok(lib.angrpc_call_on_headers(s, buf(RESP_META_GZIP), len(RESP_META_GZIP)) == 0,
       "server response headers")
    ok(lib.angrpc_call_state(s) == 3, "server resp_headers")
    rc, rfr, rcomp = send_call_msg(s, b"\x08\x07", 1)
    ok(rc == 0 and rcomp and rfr[0] == 1, "server compressed response frame")
    rc = lib.angrpc_call_on_trailers(s, buf(TRAILERS_OK), len(TRAILERS_OK))
    ok(rc == 0 and lib.angrpc_call_state(s) == 4, "server trailers done")
    ok(lib.angrpc_call_status_code(s) == 0, "server status 0")
    lib.angrpc_call_free(s)

    # Client receives response.
    ok(lib.angrpc_call_on_headers(c, buf(RESP_META_GZIP), len(RESP_META_GZIP)) == 0,
       "client response headers")
    ok(lib.angrpc_call_state(c) == 3, "client resp_headers")
    ok(lib.angrpc_call_http_status(c) == 200, "client http_status")
    rc = lib.angrpc_call_on_data(c, buf(rfr), len(rfr), False)
    ok(rc == 0 and lib.angrpc_call_message_count(c) == 1, "client decompress message")
    evn = lib.angrpc_call_event_count(c)
    got_msg = None
    got_comp = False
    for i in range(evn):
        if lib.angrpc_call_event_type(c, i) == 3:
            sz2 = sz()
            lib.angrpc_call_event_data(c, i, mout, 16, ctypes.byref(sz2))
            got_msg = as_bytes(mout, sz2.value)
            got_comp = lib.angrpc_call_event_compressed(c, i) == 1
    ok(got_msg == b"\x08\x07" and got_comp, "client message event compressed")
    ok(lib.angrpc_call_on_trailers(c, buf(TRAILERS_OK), len(TRAILERS_OK)) == 0,
       "client trailers")
    ok(lib.angrpc_call_state(c) == 4 and lib.angrpc_call_status_code(c) == 0,
       "client done status 0")
    tout = out(128); tn = sz()
    ok(lib.angrpc_call_trailers(c, tout, 128, ctypes.byref(tn)) == 0
       and as_bytes(tout, tn.value) == TRAILERS_OK, "client trailers metadata")
    lib.angrpc_call_free(c)

    # Trailers-only response with error status and details.
    msg = b"boom"
    det = b"\x08\x05\x12" + varint(len(msg)) + msg
    to_meta = pack_meta([(":status", "200"),
                         ("content-type", "application/grpc"),
                         ("grpc-status", "5"),
                         ("grpc-message", "boom%20now"),
                         ("grpc-status-details-bin", base64.b64encode(det).decode())])
    c2 = lib.angrpc_call_new(0, 0)
    lib.angrpc_call_begin_request(c2, buf(REQ_META), len(REQ_META))
    rc = lib.angrpc_call_on_headers(c2, buf(to_meta), len(to_meta))
    ok(rc == 0 and lib.angrpc_call_state(c2) == 4, "trailers-only done")
    ok(lib.angrpc_call_status_code(c2) == 5, "trailers-only status 5")
    hb = boolean()
    msgout = out(64)
    rc = lib.angrpc_call_status_message(c2, msgout, 64, ctypes.byref(tn), ctypes.byref(hb))
    ok(rc == 0 and hb.value and as_bytes(msgout, tn.value) == b"boom now",
       "call status message")
    dout = out(64); dn = sz()
    rc = lib.angrpc_call_status_details(c2, dout, 64, ctypes.byref(dn), ctypes.byref(hb))
    ok(rc == 0 and hb.value and as_bytes(dout, dn.value) == det, "call status details")
    dcode = i64(-1)
    rc = lib.angrpc_call_status_details_code(c2, ctypes.byref(dcode), ctypes.byref(hb))
    ok(rc == 0 and hb.value and dcode.value == 5, "call status details code")
    dmsg = out(64); dmn = sz()
    rc = lib.angrpc_call_status_details_message(c2, dmsg, 64, ctypes.byref(dmn), ctypes.byref(hb))
    ok(rc == 0 and hb.value and as_bytes(dmsg, dmn.value) == msg, "call status details message")
    lib.angrpc_call_free(c2)

    # Client-streaming (type 2): 3 request messages -> 1 response.
    cc = lib.angrpc_call_new(0, 2)
    lib.angrpc_call_begin_request(cc, buf(REQ_META), len(REQ_META))
    frames = []
    for i in range(3):
        rc, f, _ = send_call_msg(cc, bytes([0x08, i + 1]), 0)
        ok(rc == 0, f"client-stream send {i}")
        frames.append(f)
    ok(lib.angrpc_call_request_close(cc) == 0, "client-stream request_close")
    cs = lib.angrpc_call_new(1, 2)
    lib.angrpc_call_on_headers(cs, buf(REQ_META), len(REQ_META))
    stream_bytes = b"".join(frames)
    rc = lib.angrpc_call_on_data(cs, buf(stream_bytes), len(stream_bytes), True)
    ok(rc == 0 and lib.angrpc_call_message_count(cs) == 3, "client-stream server got 3")
    lib.angrpc_call_on_headers(cs, buf(RESP_META), len(RESP_META))
    rc, rf, _ = send_call_msg(cs, b"\x08\x06", 0)
    ok(rc == 0, "client-stream response send")
    lib.angrpc_call_on_trailers(cs, buf(TRAILERS_OK), len(TRAILERS_OK))
    lib.angrpc_call_on_headers(cc, buf(RESP_META), len(RESP_META))
    lib.angrpc_call_on_data(cc, buf(rf), len(rf), False)
    ok(lib.angrpc_call_on_trailers(cc, buf(TRAILERS_OK), len(TRAILERS_OK)) == 0
       and lib.angrpc_call_status_code(cc) == 0, "client-stream client done")
    lib.angrpc_call_free(cc); lib.angrpc_call_free(cs)

    # Server-streaming (type 1): 1 request -> 3 response messages.
    sc_ = lib.angrpc_call_new(0, 1)
    lib.angrpc_call_begin_request(sc_, buf(REQ_META), len(REQ_META))
    rc, fr1, _ = send_call_msg(sc_, b"\x08\x01", 0)
    lib.angrpc_call_request_close(sc_)
    ss = lib.angrpc_call_new(1, 1)
    lib.angrpc_call_on_headers(ss, buf(REQ_META), len(REQ_META))
    lib.angrpc_call_on_data(ss, buf(fr1), len(fr1), True)
    lib.angrpc_call_on_headers(ss, buf(RESP_META), len(RESP_META))
    outs = []
    for i in range(3):
        rc, f, _ = send_call_msg(ss, bytes([0x08, i + 1]), 0)
        ok(rc == 0, f"server-stream send {i}")
        outs.append(f)
    lib.angrpc_call_on_trailers(ss, buf(TRAILERS_OK), len(TRAILERS_OK))
    # Client streaming back sends after single response allowed for type 1 server.
    lib.angrpc_call_on_headers(sc_, buf(RESP_META), len(RESP_META))
    for f in outs:
        ok(lib.angrpc_call_on_data(sc_, buf(f), len(f), False) == 0, "server-stream recv msg")
    ok(lib.angrpc_call_message_count(sc_) == 3, "server-stream client got 3")
    ok(lib.angrpc_call_on_trailers(sc_, buf(TRAILERS_OK), len(TRAILERS_OK)) == 0
       and lib.angrpc_call_status_code(sc_) == 0, "server-stream done")
    lib.angrpc_call_free(sc_); lib.angrpc_call_free(ss)

    # Bidi (type 3): interleaved messages both ways.
    bc = lib.angrpc_call_new(0, 3)
    bs = lib.angrpc_call_new(1, 3)
    lib.angrpc_call_begin_request(bc, buf(REQ_META), len(REQ_META))
    lib.angrpc_call_on_headers(bs, buf(REQ_META), len(REQ_META))
    rc, bf1, _ = send_call_msg(bc, b"\x08\x0a", 0)
    ok(rc == 0, "bidi client send 1")
    # Server-streaming/bidi can start response headers before request half-close.
    ok(lib.angrpc_call_on_headers(bs, buf(RESP_META), len(RESP_META)) == 0,
       "bidi server response headers before half-close")
    rc, bsr, _ = send_call_msg(bs, b"\x08\x14", 0)
    ok(rc == 0, "bidi server send 1")
    ok(lib.angrpc_call_on_data(bs, buf(bf1), len(bf1), False) == 0, "bidi server recv 1")
    ok(lib.angrpc_call_on_headers(bc, buf(RESP_META), len(RESP_META)) == 0,
       "bidi client response headers")
    ok(lib.angrpc_call_on_data(bc, buf(bsr), len(bsr), False) == 0, "bidi client recv 1")
    # Client may still send requests after response headers arrive (type 3).
    rc, bf2, _ = send_call_msg(bc, b"\x08\x1e", 0)
    ok(rc == 0, "bidi client send 2 after response headers")
    lib.angrpc_call_request_close(bc)
    ok(lib.angrpc_call_on_data(bs, buf(bf2), len(bf2), True) == 0,
       "bidi server recv 2 + end_stream")
    rc, bsr2, _ = send_call_msg(bs, b"\x08\x28", 0)
    ok(rc == 0, "bidi server send 2")
    ok(lib.angrpc_call_on_data(bc, buf(bsr2), len(bsr2), False) == 0, "bidi client recv 2")
    ok(lib.angrpc_call_on_trailers(bs, buf(TRAILERS_OK), len(TRAILERS_OK)) == 0,
       "bidi server trailers")
    ok(lib.angrpc_call_on_trailers(bc, buf(TRAILERS_OK), len(TRAILERS_OK)) == 0
       and lib.angrpc_call_message_count(bc) == 2
       and lib.angrpc_call_message_count(bs) == 2, "bidi msg counts/status")
    lib.angrpc_call_free(bc); lib.angrpc_call_free(bs)


def test_call_deadline_cancel_rst_limits():
    c = lib.angrpc_call_new(0, 0)
    lib.angrpc_call_begin_request(c, buf(REQ_META), len(REQ_META))
    ok(lib.angrpc_call_set_timeout(c, 50_000_000, 1000) == 0, "set timeout")
    dl = u64()
    ok(lib.angrpc_call_deadline_ns(c, ctypes.byref(dl)) == 0
       and dl.value == 50_001_000, f"deadline value {dl.value}")
    ok(lib.angrpc_call_check_timeout(c, 1000) == 0, "not expired")
    ok(lib.angrpc_call_state(c) == 1, "still active")
    ok(lib.angrpc_call_check_timeout(c, 50_001_000) == 1, "expired")
    ok(lib.angrpc_call_failed(c) == 4 and lib.angrpc_call_state(c) == 5,
       "deadline failed status 4")
    ok(lib.angrpc_call_take_rst(c) == 1 and lib.angrpc_call_take_rst(c) == 0,
       "take_rst once")
    ok(lib.angrpc_call_status_code(c) == 4, "deadline status code")
    outb = out(64); n = sz(); has = boolean()
    lib.angrpc_call_status_message(c, outb, 64, ctypes.byref(n), ctypes.byref(has))
    ok(has.value and as_bytes(outb, n.value) == b"deadline exceeded",
       "deadline status message")
    # events include status(5) + error(6)
    types = [lib.angrpc_call_event_type(c, i) for i in range(lib.angrpc_call_event_count(c))]
    ok(5 in types and 6 in types, f"deadline events {types}")
    lib.angrpc_call_events_clear(c)
    ok(lib.angrpc_call_event_count(c) == 0, "events_clear")
    lib.angrpc_call_free(c)

    c2 = lib.angrpc_call_new(0, 0)
    lib.angrpc_call_begin_request(c2, buf(REQ_META), len(REQ_META))
    ok(lib.angrpc_call_cancel(c2) == 0 and lib.angrpc_call_failed(c2) == 1
       and lib.angrpc_call_take_rst(c2) == 1, "cancel")
    ok(lib.angrpc_call_status_code(c2) == 1, "cancel status")
    lib.angrpc_call_free(c2)

    for rst, expect in ((8, 1), (7, 14), (11, 8), (0, 14), (1, 14)):
        cr = lib.angrpc_call_new(0, 0)
        lib.angrpc_call_begin_request(cr, buf(REQ_META), len(REQ_META))
        rc = lib.angrpc_call_on_rst(cr, rst)
        ok(rc == expect and lib.angrpc_call_failed(cr) == expect
           and lib.angrpc_call_status_code(cr) == expect,
           f"on_rst {rst} -> {expect} (got {rc})")
        lib.angrpc_call_free(cr)

    # RST after completion is ignored.
    cdone = lib.angrpc_call_new(0, 0)
    lib.angrpc_call_begin_request(cdone, buf(REQ_META), len(REQ_META))
    lib.angrpc_call_on_headers(cdone, buf(RESP_META), len(RESP_META))
    lib.angrpc_call_on_trailers(cdone, buf(TRAILERS_OK), len(TRAILERS_OK))
    ok(lib.angrpc_call_state(cdone) == 4, "setup done")
    ok(lib.angrpc_call_on_rst(cdone, 8) == 0 and lib.angrpc_call_status_code(cdone) == 0,
       "rst after done ignored")
    lib.angrpc_call_free(cdone)

    # Limits: oversize frame -> grpc_err_frame_size (2) / message_size (17).
    cl = lib.angrpc_call_new(0, 0)
    lib.angrpc_call_begin_request(cl, buf(REQ_META), len(REQ_META))
    lib.angrpc_call_on_headers(cl, buf(RESP_META), len(RESP_META))
    ok(lib.angrpc_call_set_limits(cl, 16, 16) == ERR_INVALID, "set_limits after start rejected")
    cl2 = lib.angrpc_call_new(0, 0)
    ok(lib.angrpc_call_set_limits(cl2, 16, 16) == 0, "set_limits new")
    lib.angrpc_call_begin_request(cl2, buf(REQ_META), len(REQ_META))
    lib.angrpc_call_on_headers(cl2, buf(RESP_META), len(RESP_META))
    bigframe = gframe(b"x" * 32)
    rc = lib.angrpc_call_on_data(cl2, buf(bigframe), len(bigframe), False)
    ok(rc != 0 and lib.angrpc_call_failed(cl2) in (2, 17),
       f"call message limit rc={rc} failed={lib.angrpc_call_failed(cl2)}")
    lib.angrpc_call_free(cl2); lib.angrpc_call_free(cl)

    # Half-close rejects further sends without crashing.
    ch = lib.angrpc_call_new(0, 1)
    lib.angrpc_call_begin_request(ch, buf(REQ_META), len(REQ_META))
    rc, _, _ = send_call_msg(ch, b"\x08\x01", 0)
    ok(rc == 0, "half-close first send")
    ok(lib.angrpc_call_request_close(ch) == 0, "half-close")
    rc, _, _ = send_call_msg(ch, b"\x08\x02", 0)
    ok(rc == 14, "send after half-close -> 14")
    lib.angrpc_call_free(ch)

    # Unary second message rejected.
    cu = lib.angrpc_call_new(0, 0)
    lib.angrpc_call_begin_request(cu, buf(REQ_META), len(REQ_META))
    ok(send_call_msg(cu, b"\x08\x01", 0)[0] == 0, "unary send 1")
    rc, _, _ = send_call_msg(cu, b"\x08\x02", 0)
    ok(rc == 14 and lib.angrpc_call_failed(cu) == 14, "unary second send rejected")
    lib.angrpc_call_free(cu)

    # Uncompressed frame with identity encoding delivered via on_message path.
    cm = lib.angrpc_call_new(0, 0)
    lib.angrpc_call_begin_request(cm, buf(REQ_META), len(REQ_META))
    lib.angrpc_call_on_headers(cm, buf(RESP_META), len(RESP_META))
    ok(lib.angrpc_call_on_message(cm, buf(b"\x08\x09"), 2) == 0
       and lib.angrpc_call_message_count(cm) == 1, "on_message")
    lib.angrpc_call_free(cm)


def encode_msg(h, cap=65536):
    ob = out(cap)
    n = sz()
    rc = lib.angrpc_message_encode(h, ob, cap, ctypes.byref(n))
    return rc, as_bytes(ob, n.value) if rc == 0 else b""


def schema_load(name):
    path = BUILD_DIR / "schemas" / f"{name}.pb"
    data = path.read_bytes()
    s = i64()
    rc = lib.angrpc_schema_load(buf(data), len(data), ctypes.byref(s))
    ok(rc == 0 and s.value > 0, f"schema_load {name} rc={rc}")
    return s.value


def test_schema_message():
    generate_schemas()
    s_bench = schema_load("benchmark")
    s_cplx = schema_load("complex")
    s_p2 = schema_load("proto2")
    cnt = u64()
    ok(lib.angrpc_schema_msg_count(s_cplx, ctypes.byref(cnt)) == 0 and cnt.value >= 6,
       "schema msg count")
    mid = u64()
    name = b"benchmark.SumRequest"
    ok(lib.angrpc_schema_find_msg(s_bench, buf(name), len(name), ctypes.byref(mid)) == 0
       and mid.value != 0xFFFFFFFFFFFFFFFF, "find SumRequest")
    sum_mid = mid.value
    ok(lib.angrpc_schema_find_msg(s_bench, buf(b"nope.Nope"), 9, ctypes.byref(mid)) == ERR_NOT_FOUND,
       "find missing schema msg")
    plain = b"wrong"  # malformed descriptor
    bads = i64()
    ok(lib.angrpc_schema_load(buf(plain), len(plain), ctypes.byref(bads)) == ERR_SCHEMA,
       "schema_load malformed")

    # SumRequest set fields -> matches Python.
    pool, factory = load_schema_pool("benchmark")
    SumRequest = factory.GetPrototype(pool.FindMessageTypeByName("benchmark.SumRequest"))
    SumReply = factory.GetPrototype(pool.FindMessageTypeByName("benchmark.SumReply"))
    h = lib.angrpc_message_new(s_bench, sum_mid)
    ok(h > 0, "message_new")
    ok(lib.angrpc_message_set_i64(h, 1, 3) == 0, "set i64 a")
    ok(lib.angrpc_message_set_i64(h, 2, 4) == 0, "set i64 b")
    ok(lib.angrpc_message_set_i64(h, 99, 1) == ERR_INVALID, "set unknown field invalid")
    rc, enc = encode_msg(h)
    ok(rc == 0 and enc == SumRequest(a=3, b=4).SerializeToString(), "SumRequest encode matches Python")
    lib.angrpc_message_free(h)
    # Decode Python-encoded SumReply.
    ok(lib.angrpc_schema_find_msg(s_bench, buf(b"benchmark.SumReply"), 18, ctypes.byref(mid)) == 0,
       "find SumReply")
    hr = lib.angrpc_message_new(s_bench, mid.value)
    py_reply = SumReply(result=7).SerializeToString()
    ok(lib.angrpc_message_decode(hr, buf(py_reply), len(py_reply)) == 0, "message_decode SumReply")
    idx = i64()
    ok(lib.angrpc_message_field_find(hr, 1, 0, ctypes.byref(idx)) == 0 and idx.value == 0,
       "field_find")
    v = i64()
    ok(lib.angrpc_message_field_i64(hr, 0, ctypes.byref(v)) == 0 and v.value == 7,
       "field_i64 result")
    ok(lib.angrpc_message_field_find(hr, 2, 0, ctypes.byref(idx)) == ERR_NOT_FOUND,
       "field_find missing")
    lib.angrpc_message_free(hr)

    # Complex message differential: nested, repeated packed/unpacked, map, oneof,
    # optional presence, floats, enums, empty message, unknown preservation.
    ok(lib.angrpc_schema_find_msg(s_cplx, buf(b"test.Complex"), 12, ctypes.byref(mid)) == 0,
       "find test.Complex")
    cplx_mid = mid.value
    pool_c, factory_c = load_schema_pool("complex")
    Complex = factory_c.GetPrototype(pool_c.FindMessageTypeByName("test.Complex"))
    # Build Python reference message.
    pyc = Complex()
    pyc.inner.id = 11
    pyc.inner.label = "lbl"
    pyc.inner.nums.extend([1, -2, 3])
    pyc.inner.blob = b"\x00\xff\x10"
    pyc.ints.extend([4, 5, 6])
    pyc.strs.extend(["a", "bb"])
    pyc.m["k"] = 7
    pyc.m["z"] = -1
    pyc.mi[1].id = 42
    pyc.mi[1].label = "in"
    pyc.os = "choice"
    pyc.p3opt = 0
    pyc.ds.extend([1.5, -0.25])
    pyc.fx.extend([0x11, 0x22])
    pyc.nested.deep.x = 9
    pyc.nested.deep.note = "deep"
    pyc.raw = b"\x01\x02"
    pyc.en = 7
    pyc.flag = True
    pyc.colors.extend([1, 2, 7])
    pyc.big = 2**63 + 5
    pyc.sneg = -77
    pyc.empty.SetInParent()
    py_raw = pyc.SerializeToString()
    unk = b"\xa0\x06\x05" + b"\xaa\x06\x03abc" + b"\xb5\x06\x01\x02\x03\x04" + b"\xb9\x06\x08\x07\x06\x05\x04\x03\x02\x01"
    raw_with_unk = py_raw + unk

    hc = lib.angrpc_message_new(s_cplx, cplx_mid)
    ok(hc > 0, "complex message_new")
    rc = lib.angrpc_message_decode(hc, buf(raw_with_unk), len(raw_with_unk))
    ok(rc == 0, f"complex decode rc={rc}")
    fcount = lib.angrpc_message_field_count(hc)
    ok(fcount >= 20, f"complex field count {fcount}")
    # Find unknown fields by number and check is_unknown.
    unknown_seen = []
    for i in range(fcount):
        num = u32(); wire = u32(); isunk = boolean(); typ = u32(); issub = boolean()
        lib.angrpc_message_field_info(hc, i, ctypes.byref(num), ctypes.byref(wire),
                                      ctypes.byref(isunk), ctypes.byref(typ), ctypes.byref(issub))
        if isunk.value:
            unknown_seen.append(num.value)
    ok(unknown_seen == [100, 101, 102, 103], f"unknown fields preserved {unknown_seen}")
    # Re-encode and check unknown bytes survive verbatim at the tail.
    rc, enc_c = encode_msg(hc, 65536)
    ok(rc == 0 and enc_c.endswith(unk), "unknown fields re-emitted verbatim")
    py_parsed = Complex()
    py_parsed.ParseFromString(enc_c)
    # Check semantics against reference on all fields including maps.
    d1 = json_format.MessageToDict(pyc, preserving_proto_field_name=True)
    d2 = json_format.MessageToDict(py_parsed, preserving_proto_field_name=True)
    ok(d1 == d2, f"complex roundtrip semantic mismatch\n{d1}\n{d2}")

    # Oneof: setting another oneof member clears previous.
    h1 = lib.angrpc_message_new(s_cplx, cplx_mid)
    ok(lib.angrpc_message_set_i64(h1, 7, 5) == 0, "oneof set oi")
    ok(lib.angrpc_message_set_string(h1, 8, buf(b"chosen"), 6) == 0, "oneof set os")
    rc, e1 = encode_msg(h1)
    p1 = Complex(); p1.ParseFromString(e1)
    ok(p1.WhichOneof("choice") == "os" and p1.os == "chosen", "oneof semantics")
    lib.angrpc_message_free(h1)

    # Presence: proto3 optional set to 0 still encodes and HasField is true.
    hp = lib.angrpc_message_new(s_cplx, cplx_mid)
    ok(lib.angrpc_message_set_i64(hp, 10, 0) == 0, "set proto3 optional zero")
    rc, ep = encode_msg(hp)
    pp = Complex(); pp.ParseFromString(ep)
    ok(pp.HasField("p3opt") and pp.p3opt == 0, "proto3 optional presence")
    lib.angrpc_message_free(hp)

    # Build Complex from scratch through the C ABI: nested, repeated, packed,
    # map entries, oneof, unknown-free.
    ok(lib.angrpc_schema_find_msg(s_cplx, buf(b"test.Inner"), 10, ctypes.byref(mid)) == 0,
       "find test.Inner")
    inner_mid = mid.value
    ok(lib.angrpc_schema_find_msg(s_cplx, buf(b"test.Complex"), 12, ctypes.byref(mid)) == 0,
       "find test.Complex again")
    cplx_mid2 = mid.value
    hbuild = lib.angrpc_message_new(s_cplx, cplx_mid2)
    # inner field 1
    hi = lib.angrpc_message_new(s_cplx, inner_mid)
    ok(lib.angrpc_message_set_i64(hi, 1, 5) == 0, "inner id")
    ok(lib.angrpc_message_set_string(hi, 2, buf(b"hello"), 5) == 0, "inner label")
    ok(lib.angrpc_message_add_i64(hi, 3, 1) == 0 and lib.angrpc_message_add_i64(hi, 3, 2) == 0,
       "inner repeated unpacked")
    ok(lib.angrpc_message_set_bytes(hi, 4, buf(b"\xde\xad"), 2) == 0, "inner blob")
    ok(lib.angrpc_message_set_msg(hbuild, 1, hi) == 0, "set inner child (ownership transfer)")
    # repeated packed ints field 2
    for v0 in (10, 20, 30):
        ok(lib.angrpc_message_add_i64(hbuild, 2, v0) == 0, "add packed int")
    # repeated strings field 3
    ok(lib.angrpc_message_add_string(hbuild, 3, buf(b"x"), 1) == 0, "add string")
    # map<string,int32> field 5
    fidx = u64(); typ = u32(); lab = u32(); packed = boolean(); map_msg = i64(); ino = boolean()
    ok(lib.angrpc_schema_field_info(s_cplx, cplx_mid2, 5, ctypes.byref(fidx),
                                    ctypes.byref(typ), ctypes.byref(lab), ctypes.byref(packed),
                                    ctypes.byref(map_msg), ctypes.byref(ino)) == 0,
       "field info map m")
    ok(lab.value == 3 and map_msg.value >= 0, "map field repeated message")
    he = lib.angrpc_message_new(s_cplx, map_msg.value)
    ok(lib.angrpc_message_set_string(he, 1, buf(b"mk"), 2) == 0, "map key")
    ok(lib.angrpc_message_set_i64(he, 2, 99) == 0, "map value")
    ok(lib.angrpc_message_add_msg(hbuild, 5, he) == 0, "add map entry")
    # oneof field 8
    ok(lib.angrpc_message_set_string(hbuild, 8, buf(b"os"), 2) == 0, "set oneof os")
    # proto2-ish/colors packed repeated enum field 17
    ok(lib.angrpc_message_add_i64(hbuild, 17, 1) == 0, "add enum color")
    rc, built = encode_msg(hbuild, 65536)
    ok(rc == 0, "encode built complex")
    pb_built = Complex(); pb_built.ParseFromString(built)
    ok(pb_built.inner.id == 5 and pb_built.inner.label == "hello"
       and list(pb_built.inner.nums) == [1, 2] and pb_built.inner.blob == b"\xde\xad",
       "built nested matches")
    ok(list(pb_built.ints) == [10, 20, 30], "built packed ints match")
    ok(list(pb_built.strs) == ["x"], "built strs")
    ok(dict(pb_built.m) == {"mk": 99}, "built map entry matches")
    ok(pb_built.WhichOneof("choice") == "os" and pb_built.os == "os", "built oneof")
    ok(list(pb_built.colors) == [1], "built repeated enum")
    # Verify packed encoding for field 2 (tag 0x12, len 3).
    ok(b"\x12\x03\x0a\x14\x1e" in built, "repeated proto3 ints encoded packed")
    lib.angrpc_message_free(hbuild)

    # Borrowed nested child read.
    hread = lib.angrpc_message_new(s_cplx, cplx_mid2)
    lib.angrpc_message_decode(hread, buf(py_raw), len(py_raw))
    inner_idx = i64()
    ok(lib.angrpc_message_field_find(hread, 1, 0, ctypes.byref(inner_idx)) == 0, "find inner")
    child = lib.angrpc_message_field_child(hread, inner_idx.value)
    ok(child > 0, "borrowed child handle")
    lbl = out(32); ln = sz()
    lib.angrpc_message_field_find(child, 2, 0, ctypes.byref(idx))
    ok(lib.angrpc_message_field_string(child, idx.value, lbl, 32, ctypes.byref(ln)) == 0
       and as_bytes(lbl, ln.value) == b"lbl", "borrowed child field read")
    lib.angrpc_message_free(hread)

    # Robustness: a random-fuzz loop over Complex decode/re-encode.
    rng = random.Random(12345)
    fuzz_ok = 0
    fuzz_redecode_fail = 0
    for it in range(150):
        hf = lib.angrpc_message_new(s_cplx, cplx_mid2)
        if it < 100:
            data = bytearray(py_raw)
            for _ in range(rng.randint(1, 6)):
                if data and rng.random() < 0.5:
                    data[rng.randrange(len(data))] = rng.randrange(256)
                else:
                    data.insert(rng.randrange(len(data) + 1), rng.randrange(256))
            blob = bytes(data)
        else:
            blob = bytes(rng.randrange(256) for _ in range(rng.randint(0, 48)))
        rc = lib.angrpc_message_decode(hf, buf(blob), len(blob))
        if rc == 0:
            fuzz_ok += 1
            rc2, encf = encode_msg(hf, 65536)
            if rc2 == 0:
                # Re-decoding our own encoding must succeed.
                if lib.angrpc_message_decode(hf, buf(encf), len(encf)) != 0:
                    fuzz_redecode_fail += 1
        lib.angrpc_message_free(hf)
    ok(fuzz_ok > 0, f"fuzz decoded {fuzz_ok}/150 valid")
    ok(fuzz_redecode_fail == 0, f"fuzz re-decode failures={fuzz_redecode_fail}")

    # Proto2: required enforcement, packed/unpacked, group, enum, defaults.
    pool_p2, factory_p2 = load_schema_pool("proto2")
    P2 = factory_p2.GetPrototype(pool_p2.FindMessageTypeByName("t2.P2"))
    p2_mid = u64()
    ok(lib.angrpc_schema_find_msg(s_p2, buf(b"t2.P2"), 5, ctypes.byref(p2_mid)) == 0,
       "find t2.P2")
    hp2 = lib.angrpc_message_new(s_p2, p2_mid.value)
    missing_req = b"\x10\x03"  # field 2 (optional int32 opt=3) without required field 1
    rc = lib.angrpc_message_decode(hp2, buf(missing_req), len(missing_req))
    ok(rc == ERR_INVALID, f"proto2 missing required rejected rc={rc}")
    p2 = P2(req=9, opt=3)
    p2.unpacked.extend([1, 2])
    p2.packed.extend([3, 4])
    p2.s = "hey"
    p2.grp.gx = 8
    p2.e = 1
    p2.b = b"\x00\x01"
    p2_raw = p2.SerializeToString()
    rc = lib.angrpc_message_decode(hp2, buf(p2_raw), len(p2_raw))
    ok(rc == 0, f"proto2 decode rc={rc}")
    ok(lib.angrpc_message_validate_required(hp2) == 0, "proto2 validate required")
    rc, p2_enc = encode_msg(hp2)
    P2b = P2(); P2b.ParseFromString(p2_enc)
    ok(P2b.req == 9 and P2b.opt == 3 and list(P2b.unpacked) == [1, 2]
       and list(P2b.packed) == [3, 4] and P2b.s == "hey" and P2b.grp.gx == 8
       and P2b.e == 1 and P2b.b == b"\x00\x01", "proto2 roundtrip")
    # Set proto2 fields from scratch.
    hp2b = lib.angrpc_message_new(s_p2, p2_mid.value)
    ok(lib.angrpc_message_set_i64(hp2b, 1, 4) == 0, "set req")
    ok(lib.angrpc_message_add_i64(hp2b, 3, 7) == 0, "add unpacked")
    ok(lib.angrpc_message_add_i64(hp2b, 4, 8) == 0, "add packed")
    ok(lib.angrpc_message_validate_required(hp2b) == 0, "required set validates")
    rc, e2b = encode_msg(hp2b)
    p2c = P2(); p2c.ParseFromString(e2b)
    ok(p2c.req == 4 and list(p2c.unpacked) == [7] and list(p2c.packed) == [8],
       "proto2 build from C ABI")
    # Invalid UTF-8 string field rejected before mutation.
    hp2c = lib.angrpc_message_new(s_p2, p2_mid.value)
    bad_s = b"\xff\xfe"
    ok(lib.angrpc_message_set_string(hp2c, 5, buf(bad_s), 2) == ERR_UTF8,
       "invalid utf8 string rejected")
    lib.angrpc_message_free(hp2c); lib.angrpc_message_free(hp2b); lib.angrpc_message_free(hp2)

    lib.angrpc_message_free(hc)
    lib.angrpc_schema_free(s_bench)
    lib.angrpc_schema_free(s_cplx)
    lib.angrpc_schema_free(s_p2)


def main():
    test_field_wire_types()
    test_compression_and_frames()
    test_status_and_meta()
    test_call_unary_and_streams()
    test_call_deadline_cancel_rst_limits()
    test_schema_message()
    print(f"capi_full_smoke: {STATS['checks']} checks, {len(STATS['failures'])} failures")
    return 1 if STATS["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
