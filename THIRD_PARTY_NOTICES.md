# Third-party notices

angrpc's own source is licensed under the [MIT License](LICENSE).
Third-party components retain their own licences and terms; nothing in this
repository relicenses them.

This file is an inventory with pointers, not a substitute for a licence text.
The authoritative licence for any dependency is the one distributed with it.

## Development-only references (not distributed)

The following components are used only during development to compare behaviour
or benchmark performance. No source code or binaries from them are vendored or
distributed in this repository; `tests/cpp/pb_oracle.cpp` and
`tests/bench/bench_pb.cpp` are harnesses written for this project that link
against separately obtained protobuf libraries.

| Component | Version used for validation | Location in workspace | Purpose | Licence |
| --- | --- | --- | --- | --- |
| Protocol Buffers (protoc, libprotobuf C++, Python `google.protobuf`) | 3.21.12 (Python 4.21.12) | `~/projects/wsrpc-refs/protobuf/usr/` | Schema generation (`--descriptor_set_out`, `--cpp_out`), functional oracle for `tests/pb_test.py` (`pb_oracle`) and benchmark baseline (`bench_pb`) | BSD-3-Clause |
| gRPC / grpcio Python packages | 1.51.1 (reference snapshot) | `~/projects/wsrpc-refs/protobuf/usr/lib/python3/dist-packages` | Optional Python reference environment present in the workspace; gRPC test harness uses independent Python reference logic/spec vectors | Apache-2.0 |
| AnLang / AnLangCode (`anlangc`, standard library) | workspace snapshot (0.1.0) | `~/projects/wsrpc-refs/toolchain/` or Antruly/AnLangCode checkout | Compiling/checking `.anl` sources and generated native binaries | MIT |

The protobuf tree under `wsrpc-refs/protobuf` is a local unpacked Ubuntu
package used read-only; it is not redistributed here.

## Build and test tooling

Not distributed with this repository:

| Tool | Used for | Licence |
| --- | --- | --- |
| LLVM / clang / clang++ | Native code generation for AnLang and C++ oracle/benchmark compilation | Apache-2.0 with LLVM exceptions / Apache-2.0 |
| GNU Make, GNU libc, binutils | Build and test scripts | GPL / LGPL |
| Python 3.12 | Test harnesses and benchmark orchestration | PSF-2.0 |
| zlib | Compression/decompression linked through the AnLang runtime and libprotobuf | zlib licence |

## System libraries

The compiled test binaries link against the platform C library, math library,
and zlib where required by the AnLang runtime or libprotobuf; these are not
redistributed here and their licences attach to the built binary and your
distribution.
