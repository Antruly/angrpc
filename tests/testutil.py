"""Shared paths and helpers for angrpc Python tests and benchmarks."""
from __future__ import annotations

import os
import struct
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROTO_DIR = ROOT / "tests" / "proto"
BUILD_DIR = ROOT / "build"
SCHEMA_DIR = BUILD_DIR / "schemas"

PROTOBUF_DIR = Path(os.environ.get("PROTOBUF_DIR", "/home/zwy/projects/wsrpc-refs/protobuf"))
PROTOC = PROTOBUF_DIR / "usr" / "bin" / "protoc"
PROTO_LIB = PROTOBUF_DIR / "usr" / "lib" / "x86_64-linux-gnu"
PY_DIST = PROTOBUF_DIR / "usr" / "lib" / "python3" / "dist-packages"
ANLANGC = os.environ.get("ANLANGC", "/home/zwy/projects/wsrpc-refs/toolchain/anlangc")
ANLANG_STD = os.environ.get("ANLANG_STD", "/home/zwy/projects/wsrpc-refs/toolchain/std")


def ensure_proto_importable() -> None:
    """Make the bundled Python protobuf/grpcio packages importable."""
    dist = str(PY_DIST)
    if dist not in os.sys.path:
        os.sys.path.insert(0, dist)


def protoc_env() -> dict:
    env = dict(os.environ)
    prev = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = str(PROTO_LIB) + ((":" + prev) if prev else "")
    return env


def generate_schemas(names=("benchmark", "complex", "proto2")) -> dict:
    SCHEMA_DIR.mkdir(parents=True, exist_ok=True)
    out = {}
    for name in names:
        pb = SCHEMA_DIR / f"{name}.pb"
        src = PROTO_DIR / f"{name}.proto"
        if not pb.exists() or pb.stat().st_mtime < src.stat().st_mtime:
            subprocess.run(
                [str(PROTOC), f"-I{PROTO_DIR}", "--include_imports",
                 f"--descriptor_set_out={pb}", str(src)],
                check=True, env=protoc_env(),
            )
        out[name] = pb
    return out


def load_schema_pool(name: str):
    ensure_proto_importable()
    from google.protobuf import descriptor_pb2, descriptor_pool, message_factory
    pb = generate_schemas((name,))[name]
    fds = descriptor_pb2.FileDescriptorSet()
    fds.ParseFromString(pb.read_bytes())
    pool = descriptor_pool.DescriptorPool()
    for f in fds.file:
        pool.Add(f)
    factory = message_factory.MessageFactory(pool)
    return pool, factory


def anlang_env() -> dict:
    env = dict(os.environ)
    env["ANLANG_INCLUDE_PATH"] = str(ANLANG_STD)
    return env


def ensure_runtime_archive() -> None:
    """anlangc looks for ./build/libanlangrt.a for zlib runtime symbols."""
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    dst = BUILD_DIR / "libanlangrt.a"
    if dst.exists():
        return
    candidates = []
    if os.environ.get("ANLANG_RT"):
        candidates.append(Path(os.environ["ANLANG_RT"]))
    anl_root = Path(ANLANGC).resolve().parent.parent
    candidates += [anl_root / "build" / "libanlangrt.a",
                   Path("/home/zwy/projects/AnLangCode/build/libanlangrt.a")]
    for c in candidates:
        if c.is_file():
            dst.write_bytes(c.read_bytes())
            return


def build_anl(src: Path, exe: Path, cpu: str = "native") -> None:
    exe.parent.mkdir(parents=True, exist_ok=True)
    ensure_runtime_archive()
    subprocess.run(
        [str(ANLANGC), "build", "--cpu", cpu, str(ROOT / src), "-o", str(exe)],
        check=True, env=anlang_env(), cwd=str(ROOT),
    )


def pack_cases(cases: list[bytes]) -> bytes:
    out = bytearray(struct.pack("<I", len(cases)))
    for c in cases:
        out += struct.pack("<I", len(c)) + c
    return bytes(out)


CPP_DIR = BUILD_DIR / "cpp"
ORACLE = BUILD_DIR / "pb_oracle"


def build_cpp_oracle() -> Path:
    """Generate C++ classes and build the libprotobuf oracle driver."""
    if ORACLE.exists():
        src_m = max([(ROOT / "tests" / "cpp" / "pb_oracle.cpp").stat().st_mtime] +
                    [p.stat().st_mtime for p in (ROOT / "tests" / "proto").glob("*.proto")])
        if ORACLE.stat().st_mtime >= src_m:
            return ORACLE
    CPP_DIR.mkdir(parents=True, exist_ok=True)
    generate_schemas()
    for name in ("benchmark", "complex", "proto2"):
        subprocess.run(
            [str(PROTOC), f"-I{PROTO_DIR}", f"--cpp_out={CPP_DIR}", str(PROTO_DIR / f"{name}.proto")],
            check=True, env=protoc_env(),
        )
    inc = PROTOBUF_DIR / "usr" / "include"
    lib = PROTO_LIB
    cc = os.environ.get("CXX", "clang++")
    subprocess.run([
        cc, "-O2", "-std=c++17", f"-I{inc}", f"-I{CPP_DIR}",
        str(ROOT / "tests" / "cpp" / "pb_oracle.cpp"),
        str(CPP_DIR / "benchmark.pb.cc"), str(CPP_DIR / "complex.pb.cc"), str(CPP_DIR / "proto2.pb.cc"),
        f"-L{lib}", "-lprotobuf", "-lz", "-lpthread", "-o", str(ORACLE),
    ], check=True, env=protoc_env())
    return ORACLE


def run_cpp_oracle(msg_name: str, cases: list[bytes]) -> list[dict]:
    ORACLE.parent.mkdir(parents=True, exist_ok=True)
    oracle = build_cpp_oracle()
    with tempfile.NamedTemporaryFile(prefix="pb_oracle_", suffix=".bin", delete=False) as f:
        f.write(pack_cases(cases))
        cpath = Path(f.name)
    try:
        proc = subprocess.run([str(oracle), msg_name, str(cpath)],
                              capture_output=True, text=True, env=protoc_env())
    finally:
        cpath.unlink(missing_ok=True)
    if proc.returncode != 0:
        raise RuntimeError(f"pb_oracle failed: {proc.stderr}")
    out = []
    cur = None
    for line in proc.stdout.splitlines():
        if line.startswith("case "):
            parts = line.split()
            cur = {"code": int(parts[3]), "enc": None, "size": None}
            out.append(cur)
        elif line.startswith("enc "):
            parts = line.split()
            cur["enc"] = parts[1] if len(parts) > 1 and parts[1] != "size" else ""
            if len(parts) >= 2 and parts[1] == "size":
                cur["enc"] = ""
                cur["size"] = int(parts[2])
            else:
                cur["size"] = int(parts[3])
        elif line == "done":
            break
    return out
