#!/usr/bin/env python3
"""Protobuf differential test suite against official Python protobuf.

Generates a corpus of canonical messages plus deterministic mutations, runs
`build/pb_driver` (angrpc) over it, and compares error verdicts, decoded
semantic field values, and re-encoded bytes with `google.protobuf`.
"""
from __future__ import annotations

import math
import random
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from testutil import (
    BUILD_DIR, ROOT, SCHEMA_DIR, anlang_env, build_anl, ensure_proto_importable,
    generate_schemas, load_schema_pool, pack_cases, run_cpp_oracle,
)

ensure_proto_importable()
from google.protobuf.descriptor import FieldDescriptor as FD
from google.protobuf.message import DecodeError, EncodeError

DRIVER = BUILD_DIR / "pb_driver"


def build_driver() -> None:
    if not DRIVER.exists() or DRIVER.stat().st_mtime < (ROOT / "src" / "pb.anl").stat().st_mtime:
        build_anl(ROOT / "tests" / "pb_driver.anl", DRIVER)


FIELD_RE = re.compile(
    r"^f (\d+) (\d+) num=(\d+) ty=(\d+) unk=([01]) i64=(-?\d+) u64=(\d+) "
    r"off=(\d+) len=(\d+) data=([0-9a-f]*) child=([01])$"
)


class Node:
    __slots__ = ("num", "ty", "unk", "i64", "u64", "off", "length", "data", "children")

    def __init__(self, m):
        self.num = int(m.group(3))
        self.ty = int(m.group(4))
        self.unk = m.group(5) == "1"
        self.i64 = int(m.group(6))
        self.u64 = int(m.group(7))
        self.off = int(m.group(8))
        self.length = int(m.group(9))
        self.data = m.group(10)
        self.children: list[Node] = []


def run_driver(schema_pb: Path, msg_name: str, cases: list[bytes]) -> list[dict]:
    build_driver()
    with tempfile.NamedTemporaryFile(prefix="pb_cases_", suffix=".bin", delete=False) as f:
        f.write(pack_cases(cases))
        cpath = Path(f.name)
    try:
        proc = subprocess.run(
            [str(DRIVER), str(schema_pb), msg_name, str(cpath)],
            capture_output=True, text=True, env=anlang_env(),
        )
    finally:
        cpath.unlink(missing_ok=True)
    if proc.returncode != 0:
        raise RuntimeError(f"pb_driver failed ({proc.returncode}): {proc.stderr}\n{proc.stdout[:2000]}")
    results: list[dict] = []
    cur = None
    stack: list[tuple[int, Node]] = []
    for line in proc.stdout.splitlines():
        if line.startswith("case "):
            parts = line.split()
            cur = {"code": int(parts[3]), "fields": [], "enc": None, "size": None,
                   "declared_fields": int(parts[5]), "consumed": int(parts[7])}
            results.append(cur)
            stack = []
        elif line.startswith("f "):
            m = FIELD_RE.match(line)
            if not m:
                raise ValueError(f"bad driver line: {line!r}")
            depth = int(m.group(1))
            node = Node(m)
            while stack and stack[-1][0] >= depth:
                stack.pop()
            if stack:
                stack[-1][1].children.append(node)
            else:
                cur["fields"].append(node)
            if node is not None:
                stack.append((depth, node))
        elif line.startswith("enc "):
            parts = line.split()
            cur["enc"] = parts[1] if len(parts) > 1 and parts[1] != "size" else ""
            # empty encoding prints "enc  size N" -> split gives ['enc','size','N']
            if len(parts) >= 2 and parts[1] == "size":
                cur["enc"] = ""
                cur["size"] = int(parts[2])
            else:
                cur["size"] = int(parts[3])
        elif line == "done":
            break
    return results


# ---------------------------------------------------------------------------
# Semantic normalization
# ---------------------------------------------------------------------------

def enum_desc(f):
    return f.enum_type


def is_map_field(f) -> bool:
    return (f.label == FD.LABEL_REPEATED and f.message_type is not None
            and f.message_type.GetOptions().map_entry)


def desc_has_map(desc, seen=None) -> bool:
    if seen is None:
        seen = set()
    if desc.full_name in seen:
        return False
    seen.add(desc.full_name)
    for f in desc.fields:
        if is_map_field(f):
            return True
        if f.message_type is not None and not is_map_field(f):
            if desc_has_map(f.message_type, seen):
                return True
    return False


def default_norm(f):
    t = f.type
    if t in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
        return {}
    if t == FD.TYPE_STRING or t == FD.TYPE_BYTES:
        return ""
    if t == FD.TYPE_BOOL:
        return False
    if t == FD.TYPE_FLOAT:
        return "00000000"
    if t == FD.TYPE_DOUBLE:
        return "0000000000000000"
    return 0


def is_nan_bits(bits: int, width: int) -> bool:
    if width == 32:
        return ((bits >> 23) & 0xFF) == 0xFF and (bits & 0x7FFFFF) != 0
    return ((bits >> 52) & 0x7FF) == 0x7FF and (bits & 0xFFFFFFFFFFFFF) != 0


def norm_raw_scalar(node: Node, f) -> object:
    t = f.type
    if t in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
        return norm_raw(node.children, f.message_type)
    if t == FD.TYPE_ENUM:
        return node.i64
    if t in (FD.TYPE_STRING, FD.TYPE_BYTES):
        return node.data
    if t == FD.TYPE_BOOL:
        return node.u64 != 0
    if t in (FD.TYPE_UINT32, FD.TYPE_FIXED32):
        return node.u64 & 0xFFFFFFFF
    if t in (FD.TYPE_UINT64, FD.TYPE_FIXED64):
        return node.u64 & 0xFFFFFFFFFFFFFFFF
    if t in (FD.TYPE_INT32, FD.TYPE_SINT32, FD.TYPE_SFIXED32,
             FD.TYPE_INT64, FD.TYPE_SINT64, FD.TYPE_SFIXED64):
        return node.i64
    if t == FD.TYPE_FLOAT:
        bits = node.u64 & 0xFFFFFFFF
        return "nan-f" if is_nan_bits(bits, 32) else f"{bits:08x}"
    if t == FD.TYPE_DOUBLE:
        bits = node.u64 & 0xFFFFFFFFFFFFFFFF
        return "nan-d" if is_nan_bits(bits, 64) else f"{bits:016x}"
    raise AssertionError(t)


def default_raw_for(f):
    if f.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
        return {}
    if f.type == FD.TYPE_STRING or f.type == FD.TYPE_BYTES:
        return ""
    if f.type == FD.TYPE_BOOL:
        return False
    if f.type == FD.TYPE_FLOAT:
        return "00000000"
    if f.type == FD.TYPE_DOUBLE:
        return "0000000000000000"
    return 0


def is_implicit_default(val, f) -> bool:
    if f.has_presence:
        return False
    return val == default_raw_for(f)


def norm_raw(nodes: list[Node], desc) -> dict:
    """Convert raw decoded record dump to the same semantic dict as dump_py."""
    out: dict = {}
    fields_by_num = desc.fields_by_number
    for node in nodes:
        if node.unk:
            continue
        f = fields_by_num.get(node.num)
        if f is None:
            continue
        if f.label == FD.LABEL_REPEATED:
            if is_map_field(f):
                entry = f.message_type
                kf = entry.fields_by_name["key"]
                vf = entry.fields_by_name["value"]
                esem = norm_raw(node.children, entry)
                key = esem.get(kf.number, default_raw_for(kf))
                # string keys are compared as their UTF-8 byte hex, like expected
                val = esem.get(vf.number, default_raw_for(vf))
                out.setdefault(node.num, {})[key] = val
            else:
                val = norm_raw_scalar(node, f)
                out.setdefault(node.num, []).append(val)
        else:
            val = norm_raw_scalar(node, f)
            if is_implicit_default(val, f):
                out.pop(node.num, None)
                continue
            out[node.num] = val
    return out


def norm_py_scalar(val, f):
    t = f.type
    if t == FD.TYPE_STRING:
        return str(val).encode("utf-8").hex()
    if t == FD.TYPE_BYTES:
        return bytes(val).hex()
    if t == FD.TYPE_BOOL:
        return bool(val)
    if t == FD.TYPE_FLOAT:
        if math.isnan(val):
            return "nan-f"
        bits = struct.unpack("<I", struct.pack("<f", val))[0]
        return f"{bits:08x}"
    if t == FD.TYPE_DOUBLE:
        if math.isnan(val):
            return "nan-d"
        bits = struct.unpack("<Q", struct.pack("<d", val))[0]
        return f"{bits:016x}"
    if t == FD.TYPE_ENUM:
        return int(val)
    return int(val)


def py_map_key(key, kf):
    if kf.type == FD.TYPE_STRING:
        return key.encode("utf-8").hex()
    return key


def dump_py(msg, desc) -> dict:
    out: dict = {}
    for f in sorted(desc.fields, key=lambda x: x.number):
        if f.label == FD.LABEL_REPEATED:
            if is_map_field(f):
                container = getattr(msg, f.name)
                if len(container) == 0:
                    continue
                entry = f.message_type
                kf = entry.fields_by_name["key"]
                vf = entry.fields_by_name["value"]
                d = {}
                for k, v in container.items():
                    key = py_map_key(k, kf)
                    if vf.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
                        val = dump_py(v, vf.message_type)
                    else:
                        val = norm_py_scalar(v, vf)
                    d[key] = val
                out[f.number] = d
            else:
                vals = []
                for v in getattr(msg, f.name):
                    if f.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
                        vals.append(dump_py(v, f.message_type))
                    else:
                        vals.append(norm_py_scalar(v, f))
                if vals:
                    out[f.number] = vals
        else:
            if f.has_presence:
                if not msg.HasField(f.name):
                    continue
            else:
                nv = norm_py_scalar(getattr(msg, f.name), f)
                if is_implicit_default(nv, f):
                    continue
                out[f.number] = nv
                continue
            if f.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
                out[f.number] = dump_py(getattr(msg, f.name), f.message_type)
            elif f.type == FD.TYPE_ENUM:
                out[f.number] = int(getattr(msg, f.name))
            else:
                out[f.number] = norm_py_scalar(getattr(msg, f.name), f)
    return out


# ---------------------------------------------------------------------------
# Case generation
# ---------------------------------------------------------------------------

def set_random_scalar(msg, f, rng: random.Random):
    t = f.type
    choices = {
        FD.TYPE_INT32: [-1, 0, 1, 127, 128, 2**31 - 1, -2**31, rng.randint(-2**31, 2**31 - 1)],
        FD.TYPE_INT64: [-1, 0, 1, 2**63 - 1, -2**63, rng.randint(-2**63, 2**63 - 1)],
        FD.TYPE_UINT32: [0, 1, 127, 128, 2**32 - 1, rng.randint(0, 2**32 - 1)],
        FD.TYPE_UINT64: [0, 1, 2**32, 2**64 - 1, rng.randint(0, 2**64 - 1)],
        FD.TYPE_SINT32: [-1, 0, 1, -2**31, 2**31 - 1, rng.randint(-2**31, 2**31 - 1)],
        FD.TYPE_SINT64: [-1, 0, 1, -2**63, 2**63 - 1, rng.randint(-2**63, 2**63 - 1)],
        FD.TYPE_FIXED32: [0, 1, 2**32 - 1, rng.randint(0, 2**32 - 1)],
        FD.TYPE_FIXED64: [0, 1, 2**64 - 1, rng.randint(0, 2**64 - 1)],
        FD.TYPE_SFIXED32: [-1, 0, 1, -2**31, 2**31 - 1, rng.randint(-2**31, 2**31 - 1)],
        FD.TYPE_SFIXED64: [-1, 0, 1, -2**63, 2**63 - 1, rng.randint(-2**63, 2**63 - 1)],
        FD.TYPE_BOOL: [False, True, True],
        FD.TYPE_STRING: ["", "a", "hello", "héllo", "日本語", "x" * 80, "\x00middle"],
        FD.TYPE_BYTES: [b"", b"\x00", b"\xff\x01\x02", bytes(rng.randrange(256) for _ in range(rng.randrange(1, 40)))],
        FD.TYPE_FLOAT: [0.0, -0.0, 1.5, -2.25, 3.4028234e38, 1.17549435e-38, 1e-45, float("nan"), float("inf"), float("-inf")],
        FD.TYPE_DOUBLE: [0.0, -0.0, 1.5, -2.5e100, 1e-300, 5e-324, 1.7976931348623157e308, float("nan"), float("inf"), float("-inf")],
    }
    if t == FD.TYPE_ENUM:
        vals = [v.number for v in f.enum_type.values]
        return rng.choice(vals + [0, 1, 7])
    return rng.choice(choices[t])


def fill_message(msg, rng: random.Random, depth: int = 0):
    desc = msg.DESCRIPTOR
    for f in desc.fields:
        if f.containing_oneof is not None:
            continue
        if f.label == FD.LABEL_REPEATED:
            if is_map_field(f):
                entry = f.message_type
                vf = entry.fields_by_name["value"]
                count = rng.randrange(0, 4)
                container = getattr(msg, f.name)
                for _ in range(count):
                    if f.message_type.fields_by_name["key"].type == FD.TYPE_STRING:
                        key = rng.choice(["", "k", "é", "日本語", "key-%d" % rng.randrange(100)])
                    else:
                        key = rng.randint(-5, 1000)
                    if vf.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
                        ev = container[key]
                        if depth < 2:
                            fill_message(ev, rng, depth + 1)
                    else:
                        container[key] = set_random_scalar(msg, vf, rng)
            else:
                count = rng.randrange(0, 5)
                container = getattr(msg, f.name)
                for _ in range(count):
                    if f.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
                        if depth < 2:
                            fill_message(container.add(), rng, depth + 1)
                    else:
                        container.append(set_random_scalar(msg, f, rng))
        else:
            if rng.random() < 0.55:
                continue
            if f.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
                if depth < 2:
                    child = getattr(msg, f.name)
                    child.SetInParent()
                    fill_message(child, rng, depth + 1)
            elif f.type == FD.TYPE_ENUM:
                vals = [v.number for v in f.enum_type.values]
                setattr(msg, f.name, rng.choice(vals + ([0, 1, 99] if f.containing_type.file.syntax != "proto2" else [])))
            else:
                val = set_random_scalar(msg, f, rng)
                if f.type == FD.TYPE_FLOAT:
                    val = struct.unpack("<f", struct.pack("<f", val))[0]
                setattr(msg, f.name, val)
    # Choose one oneof member sometimes.
    for oneof in desc.oneofs:
        fields = list(oneof.fields)
        # skip synthetic proto3 optional oneofs
        if len(fields) == 1 and fields[0].has_presence and fields[0].type != FD.TYPE_MESSAGE:
            if hasattr(fields[0], "has_presence") and fields[0].containing_oneof and fields[0].name == "p3opt":
                continue
        if not fields or rng.random() < 0.4:
            continue
        f = rng.choice(fields)
        if f.type in (FD.TYPE_MESSAGE, FD.TYPE_GROUP):
            if depth < 2:
                child = getattr(msg, f.name)
                child.SetInParent()
                fill_message(child, rng, depth + 1)
        elif f.type == FD.TYPE_ENUM:
            setattr(msg, f.name, rng.choice([v.number for v in f.enum_type.values]))
        else:
            val = set_random_scalar(msg, f, rng)
            if f.type == FD.TYPE_FLOAT:
                val = struct.unpack("<f", struct.pack("<f", val))[0]
            setattr(msg, f.name, val)


def mutate(data: bytes, rng: random.Random) -> bytes:
    if not data:
        return bytes(rng.randrange(256) for _ in range(rng.randrange(1, 8)))
    b = bytearray(data)
    mode = rng.randrange(6)
    if mode == 0:  # truncate
        return bytes(b[: rng.randrange(0, len(b))])
    if mode == 1:  # flip byte
        for _ in range(rng.randrange(1, 4)):
            i = rng.randrange(len(b))
            b[i] ^= 1 << rng.randrange(8)
        return bytes(b)
    if mode == 2:  # overwrite byte
        b[rng.randrange(len(b))] = rng.randrange(256)
        return bytes(b)
    if mode == 3:  # append random bytes
        return bytes(b) + bytes(rng.randrange(256) for _ in range(rng.randrange(1, 8)))
    if mode == 4:  # insert byte
        i = rng.randrange(len(b) + 1)
        b.insert(i, rng.randrange(256))
        return bytes(b)
    # delete a slice
    i = rng.randrange(len(b))
    j = min(len(b), i + rng.randrange(1, 5))
    del b[i:j]
    return bytes(b)


# ---------------------------------------------------------------------------
# Test harness
# ---------------------------------------------------------------------------

STATS = {"cases": 0, "valid": 0, "invalid": 0, "exact_enc": 0, "semantic": 0,
         "lenient": [], "mismatches": [], "categories": {}}


def check_schema(name: str, msg_name: str, cases: list[bytes], *, exact: bool,
                 allow_missing_required: bool = False, allow_map_order: bool = False):
    """Compare angrpc against C++ libprotobuf (accept/encode) and Python (fields)."""
    pool, factory = load_schema_pool(name)
    cls = factory.GetPrototype(pool.FindMessageTypeByName(msg_name))
    schema_pb = generate_schemas((name,))[name]
    results = run_driver(schema_pb, msg_name, cases)
    cpp_results = run_cpp_oracle(msg_name, cases)
    assert len(results) == len(cases), (len(results), len(cases))
    assert len(cpp_results) == len(cases), (len(cpp_results), len(cases))
    for idx, (data, res, cref) in enumerate(zip(cases, results, cpp_results)):
        STATS["cases"] += 1
        our_ok = res["code"] == 0
        cpp_ok = cref["code"] == 0
        if our_ok != cpp_ok:
            if (not our_ok) and cpp_ok and res["code"] == 2:
                # Intentional strictness: >64-bit / malformed 10th varint byte is
                # rejected (requirement), while libprotobuf silently wraps it.
                key = "strict_varint_overflow"
                STATS["categories"][key] = STATS["categories"].get(key, 0) + 1
                STATS["lenient"].append((name, msg_name, idx, "strict_varint_overflow", data.hex(),
                                         res["code"], 0))
                continue
            if (not our_ok) and cpp_ok and res["code"] == 6 and name == "proto2":
                # Strict UTF-8 validation is applied to proto2 string fields too
                # (requirement); libprotobuf's proto2 parser does not validate.
                key = "strict_proto2_utf8"
                STATS["categories"][key] = STATS["categories"].get(key, 0) + 1
                STATS["lenient"].append((name, msg_name, idx, "strict_proto2_utf8", data.hex(),
                                         res["code"], 0))
                continue
            key = "our_accept_cpp_reject" if our_ok else f"our_reject_cpp_accept_code{res['code']}"
            STATS["categories"][key] = STATS["categories"].get(key, 0) + 1
            STATS["mismatches"].append(
                (name, msg_name, idx, "accept_vs_cpp",
                 "our_ok" if our_ok else "our_reject", "cpp_ok" if cpp_ok else "cpp_reject",
                 res["code"], data.hex()))
            continue
        if not our_ok:
            STATS["invalid"] += 1
            if res["enc"] is not None:
                STATS["mismatches"].append((name, msg_name, idx, "error_with_enc", res["enc"]))
            continue
        STATS["valid"] += 1
        pm = cls()
        try:
            pm.ParseFromString(data)
            if not pm.IsInitialized():
                raise DecodeError("python uninitialized")
        except Exception as e:
            STATS["categories"]["py_reject_cpp_accept"] = STATS["categories"].get("py_reject_cpp_accept", 0) + 1
            STATS["mismatches"].append((name, msg_name, idx, "py_reject_cpp_accept", repr(e), data.hex()))
            continue
        try:
            expected = dump_py(pm, pm.DESCRIPTOR)
            got = norm_raw(res["fields"], cls.DESCRIPTOR)
        except Exception as e:
            STATS["mismatches"].append((name, msg_name, idx, "dump_exception", repr(e), data.hex()))
            continue
        if got != expected:
            STATS["categories"]["semantic"] = STATS["categories"].get("semantic", 0) + 1
            STATS["mismatches"].append(
                (name, msg_name, idx, "semantic", "got", got, "expected", expected,
                 "input", data.hex(), "enc", res["enc"]))
            continue
        # Re-encode must be valid and semantically identical when parsed by Python.
        try:
            off = bytes.fromhex(res["enc"] or "")
            em = cls()
            em.ParseFromString(off)
            if not em.IsInitialized():
                raise DecodeError("our encode missing required")
            edump = dump_py(em, em.DESCRIPTOR)
        except Exception as e:
            STATS["mismatches"].append((name, msg_name, idx, "reencode_invalid", repr(e),
                                        res["enc"], data.hex()))
            continue
        if edump != expected:
            STATS["categories"]["reencode_semantic"] = STATS["categories"].get("reencode_semantic", 0) + 1
            STATS["mismatches"].append((name, msg_name, idx, "reencode_semantic", edump, expected,
                                        data.hex(), res["enc"]))
            continue
        if res["size"] != len(off):
            STATS["mismatches"].append((name, msg_name, idx, "size_mismatch",
                                        res["size"], len(off)))
            continue
        cpp_enc = (cref["enc"] or "").lower()
        our_enc = (res["enc"] or "").lower()
        if our_enc == cpp_enc:
            STATS["exact_enc"] += 1
        elif exact and allow_map_order:
            # Map iteration order is unspecified in protobuf. Verify the C++
            # encoding is semantically identical to ours and record the
            # map-order-only byte difference.
            cm = cls()
            try:
                cm.ParseFromString(bytes.fromhex(cpp_enc))
                c_ok = cm.IsInitialized() and dump_py(cm, cm.DESCRIPTOR) == expected
            except Exception:
                c_ok = False
            if not c_ok:
                STATS["categories"]["encode_bytes"] = STATS["categories"].get("encode_bytes", 0) + 1
                STATS["mismatches"].append(
                    (name, msg_name, idx, "encode_bytes", our_enc, cpp_enc, data.hex()))
            else:
                STATS["categories"]["map_order_only"] = STATS["categories"].get("map_order_only", 0) + 1
                STATS["lenient"].append((name, msg_name, idx, "map_order", data.hex(), our_enc, cpp_enc))
        elif exact:
            STATS["categories"]["encode_bytes"] = STATS["categories"].get("encode_bytes", 0) + 1
            STATS["mismatches"].append(
                (name, msg_name, idx, "encode_bytes", our_enc, cpp_enc, data.hex()))
        STATS["semantic"] += 1

def main() -> int:
    generate_schemas()
    rng = random.Random(0xA16B0C)

    # 1. Complex proto3 canonical messages.
    pool, factory = load_schema_pool("complex")
    Complex = factory.GetPrototype(pool.FindMessageTypeByName("test.Complex"))
    cases = []
    # Explicit edge cases: empty, defaults, oneofs, maps, deep nesting.
    m = Complex(); cases.append(m.SerializeToString(deterministic=True))
    m = Complex(); m.p3opt = 0; cases.append(m.SerializeToString(deterministic=True))
    m = Complex(); m.oi = 0; cases.append(m.SerializeToString(deterministic=True))
    m = Complex(); m.flag = False; cases.append(m.SerializeToString(deterministic=True))
    m = Complex(); m.empty.SetInParent(); cases.append(m.SerializeToString(deterministic=True))
    m = Complex(); m.m[""] = 0; cases.append(m.SerializeToString(deterministic=True))
    m = Complex(); m.os = "x"; m.oi = 7; cases.append(m.SerializeToString(deterministic=True))
    m = Complex(); m.nested.deep.x = 0; m.nested.deep.note = ""; cases.append(m.SerializeToString(deterministic=True))
    for _ in range(500):
        m = Complex()
        fill_message(m, rng)
        cases.append(m.SerializeToString(deterministic=True))
    check_schema("complex", "test.Complex", cases, exact=True, allow_map_order=True)

    # Canonical messages with maps cleared: byte-exact against C++.
    nomap = []
    for _ in range(150):
        m = Complex(); fill_message(m, rng)
        m.ClearField("m"); m.ClearField("mi")
        nomap.append(m.SerializeToString(deterministic=True))
    check_schema("complex", "test.Complex", nomap, exact=True)

    # 2. Scalars edge cases.
    Scalars = factory.GetPrototype(pool.FindMessageTypeByName("test.Scalars"))
    scases = []
    s = Scalars(); scases.append(s.SerializeToString(deterministic=True))
    s = Scalars(d=-0.0, f=-0.0); scases.append(s.SerializeToString(deterministic=True))
    s = Scalars(d=float("nan"), f=float("nan")); scases.append(s.SerializeToString(deterministic=True))
    s = Scalars(d=float("inf"), f=float("-inf")); scases.append(s.SerializeToString(deterministic=True))
    s = Scalars(i32=-2**31, i64=-2**63, si32=-2**31, si64=-2**63,
                u32=2**32 - 1, u64=2**64 - 1, sf32=-2**31, sf64=-2**63); scases.append(s.SerializeToString(deterministic=True))
    for _ in range(200):
        s = Scalars(); fill_message(s, rng); scases.append(s.SerializeToString(deterministic=True))
    check_schema("complex", "test.Scalars", scases, exact=True)

    # 3. Explicit wire-level edge cases: packed/unpacked forms, unknown fields,
    #    duplicate singular scalars/messages (merge), wrong wire types.
    Inner = factory.GetPrototype(pool.FindMessageTypeByName("test.Inner"))
    def uvarint(x):
        out = bytearray()
        while x >= 0x80:
            out.append((x & 0x7F) | 0x80); x >>= 7
        out.append(x); return bytes(out)
    edge = []
    # Empty Complex
    edge.append(b"")
    # ints unpacked (tag 0x10) mixed with packed (tag 0x12)
    edge.append(bytes.fromhex("100110021203040506"))
    # duplicate singular scalar: 1 then 5
    edge.append(bytes.fromhex("28012805"))
    # duplicate singular message field: inner.id=1 then inner.label="x" (merge)
    edge.append(bytes.fromhex("0a0208010a03120178"))
    # duplicate string singular: last wins
    edge.append(bytes.fromhex("1a01611a0178"))
    # unknown fields of every wire type + known field
    unk100 = uvarint((100 << 3) | 0) + b"\x05"
    unk101 = uvarint((101 << 3) | 1) + bytes.fromhex("0102030405060708")
    unk102 = uvarint((102 << 3) | 5) + bytes.fromhex("01020304")
    unk103 = uvarint((103 << 3) | 2) + b"\x03abc"
    unk104 = uvarint((104 << 3) | 3) + b"\x08\x09" + uvarint((104 << 3) | 4)
    edge.append(bytes.fromhex("2807") + unk100 + unk101 + unk102 + unk103 + unk104)
    # unknown group (field 100 start 0xb3 0x06, inner field 1 varint 9, end 0xb4 0x06)
    edge.append(bytes.fromhex("2807b3060809b406"))
    # wrong wire type for known int32 field 2 (wire fixed32): preserved unknown
    edge.append(bytes.fromhex("0d01020304"))
    # packed ints with extra non-multiple? ints are varint so valid
    edge.append(bytes.fromhex("1200"))  # empty packed
    # map entry with duplicate keys (last wins)
    edge.append(bytes.fromhex("2a050a016110012a070a016110c903"))
    # oneof last wins: oi then os
    edge.append(bytes.fromhex("38071a0161"))
    # oneof message then scalar
    edge.append(bytes.fromhex("4a0208013805"))
    # non-canonical overlong varint for flag (field 16 bool: tag 80 01, value 81 00)
    edge.append(bytes.fromhex("80018100"))
    # unknown reserved field number 19000 varint
    tag = (19000 << 3) | 0
    edge.append(uvarint(tag) + b"\x05")
    # maximum valid field number 2^29-1 as an unknown field
    edge.append(uvarint((536870911 << 3) | 0) + b"\x05")
    check_schema("complex", "test.Complex", edge, exact=True)

    # 4. Invalid wire inputs.
    bad = []
    bad.append(b"\x08")                       # truncated varint
    bad.append(b"\x08" + b"\xff" * 10 + b"\x01")  # varint overflow
    bad.append(b"\x08" + b"\xff" * 9 + b"\x02")   # 10th byte > 1
    bad.append(b"\x00")                       # field number 0
    bad.append(uvarint((536870912 << 3) | 0) + b"\x05")  # field number above 2^29-1
    bad.append(b"\x0e")                       # wire type 6
    bad.append(b"\x0f")                       # wire type 7
    bad.append(b"\x12\x05\x01")               # length exceeds parent
    bad.append(b"\x12\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01")  # length overflow/huge
    bad.append(b"\x0d\x01\x02")               # truncated fixed32
    bad.append(b"\x09\x01\x02\x03")           # truncated fixed64
    bad.append(b"\x1a\x03\xff\xfe\xfd")       # invalid UTF-8 in string field 3 (strs)
    bad.append(b"\x08\x00\x3c")               # dangling end-group at top level
    bad.append(b"\x2b\x08\x01\x34")           # mismatched group end? (field 5 start/end 6 mismatch)
    bad.append(b"\x3a\x02\x08\x01")           # length-delimited field 7? actually oneof oi is varint -> unknown len valid
    # Keep only truly invalid ones; remove the last speculative entry if accepted.
    check_schema("complex", "test.Complex", bad, exact=False)

    # 5. Mutation corpus on generated valid Complex messages.
    base = []
    for _ in range(40):
        m = Complex(); fill_message(m, rng); base.append(m.SerializeToString(deterministic=True))
    muts = []
    for i in range(3000):
        muts.append(mutate(rng.choice(base), rng))
    check_schema("complex", "test.Complex", muts, exact=False, allow_map_order=True)

    # 6. Proto2: required, defaults, packed/unpacked, groups, unknown enum values.
    pool2, factory2 = load_schema_pool("proto2")
    P2 = factory2.GetPrototype(pool2.FindMessageTypeByName("t2.P2"))
    p2cases = []
    p = P2(); p.req = 1; p2cases.append(p.SerializeToString(deterministic=True))
    p = P2(); p.req = 0; p.opt = 42; p.s = ""; p.b = b""; p2cases.append(p.SerializeToString(deterministic=True))
    p = P2(); p.req = -1; p.unpacked.extend([1, 2, 3]); p.packed.extend([4, 5, 6]); p2cases.append(p.SerializeToString(deterministic=True))
    p = P2(); p.req = 1; p.grp.gx = 5; p2cases.append(p.SerializeToString(deterministic=True))
    p = P2(); p.req = 1; p.e = 1; p2cases.append(p.SerializeToString(deterministic=True))
    # proto2 packed field encoded unpacked on wire (must still parse)
    p2cases.append(bytes.fromhex("0801100118031804"))
    # proto2 unknown enum value 99 -> unknown field (official behavior)
    p2cases.append(bytes.fromhex("08013863"))
    # missing required field
    p2cases.append(bytes.fromhex("1001"))
    # unknown enum in otherwise valid message with required
    p2cases.append(bytes.fromhex("18013863"))
    for _ in range(120):
        p = P2(); p.req = rng.randint(-100, 100)
        p.opt = rng.choice([0, 42, 7])
        p.unpacked.extend(rng.choice([1, -1, 300]) for _ in range(rng.randrange(4)))
        p.packed.extend(rng.choice([2, -2, 128]) for _ in range(rng.randrange(4)))
        if rng.random() < 0.5: p.s = rng.choice(["", "hi", "hé"])
        if rng.random() < 0.5: p.b = bytes([rng.randrange(256) for _ in range(rng.randrange(4))])
        if rng.random() < 0.5: p.grp.gx = rng.randint(-2**31, 2**31 - 1)
        if rng.random() < 0.5: p.e = rng.choice([0, 1])
        p2cases.append(p.SerializeToString(deterministic=True))
    # proto2 mutation corpus
    p2base = [x for x in p2cases[:12]]
    for _ in range(1200):
        p2cases.append(mutate(rng.choice(p2base), rng))
    check_schema("proto2", "t2.P2", p2cases, exact=True)

    # 7. Deep nesting / recursion limits in protocol driver (default depth 100).
    poolc, factoryc = load_schema_pool("complex")
    DeepChain = factoryc.GetPrototype(poolc.FindMessageTypeByName("test.DeepChain"))
    deep_cases = []
    for depth in (1, 10, 50, 99, 100, 101, 150):
        root = DeepChain(); cur = root
        for i in range(depth):
            nxt = cur.next; nxt.SetInParent(); cur = nxt
        cur.depth = 1
        deep_cases.append(root.SerializeToString(deterministic=True))
    results = run_driver(generate_schemas(("complex",))["complex"], "test.DeepChain", deep_cases)
    depth_ok = [r["code"] == 0 for r in results]
    # Default max depth is 100: 99 and 100 nested messages accepted, 101+ rejected.
    expected_ok = [d <= 100 for d in (1, 10, 50, 99, 100, 101, 150)]
    if depth_ok != expected_ok:
        STATS["mismatches"].append(("complex", "test.DeepChain", "depth_limits", depth_ok, expected_ok))

    # 8. Unknown field preservation explicit check.
    data = bytes.fromhex("2807") + unk100 + unk101 + unk102 + unk103 + unk104
    r = run_driver(generate_schemas(("complex",))["complex"], "test.Complex", [data])[0]
    unks = [n for n in r["fields"] if n.unk]
    if r["code"] != 0 or len(unks) != 6:
        STATS["mismatches"].append(("complex", "unknown_preserve", r["code"], len(unks)))
    want_tail = (unk100 + unk101 + unk102 + unk103 + unk104).hex()
    if r["enc"] and not r["enc"].endswith(want_tail):
        STATS["mismatches"].append(("complex", "unknown_enc", r["enc"], want_tail))

    # 9. Large payloads (<=1 MiB) and large valid-UTF-8 strings, byte-exact.
    InnerLarge = factory.GetPrototype(pool.FindMessageTypeByName("test.Inner"))
    large_cases = []
    m = InnerLarge(); m.id = 1; m.label = "large64k"
    m.blob = bytes(range(256)) * 256
    large_cases.append(m.SerializeToString(deterministic=True))
    m = InnerLarge(); m.blob = bytes((i * 31) & 0xFF for i in range(1048576))
    large_cases.append(m.SerializeToString(deterministic=True))
    m = InnerLarge(); m.label = "héllo-" * 131072  # ~917 KiB UTF-8 string
    large_cases.append(m.SerializeToString(deterministic=True))
    check_schema("complex", "test.Inner", large_cases, exact=True)

    print(f"pb_test: cases={STATS['cases']} valid={STATS['valid']} invalid={STATS['invalid']} "
          f"semantic={STATS['semantic']} exact_enc={STATS['exact_enc']} "
          f"lenient_enc={len(STATS['lenient'])} mismatches={len(STATS['mismatches'])}")
    if STATS["lenient"]:
        print(f"  classified lenient cases: {len(STATS['lenient'])}")
        for item in STATS["lenient"][:3]:
            print("   ", str(item)[:300])
    if STATS["mismatches"]:
        print(f"  mismatch categories: {STATS['categories']}")
        shown = {}
        for item in STATS["mismatches"]:
            cat = item[3] if len(item) > 4 and isinstance(item[3], str) else "other"
            shown[cat] = shown.get(cat, 0) + 1
            if shown[cat] <= 4:
                print("   ", str(item)[:600])
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
