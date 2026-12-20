# AGENTS.md

Guidance for agents working in this repository. Humans should read
[CONTRIBUTING.md](CONTRIBUTING.md) and
[docs/BENCHMARKS.md](docs/BENCHMARKS.md).

## What this repository is

angrpc is a pure AnLang, sans-IO protobuf wire codec and gRPC protocol layer.
It implements protobuf wire encoding/decoding (proto3 plus common proto2
features) with schema loading from `FileDescriptorSet`, gRPC message framing
and compressed-flag/encoding checks, gzip/deflate decompression through the
AnLang standard library, metadata/header validation, status/trailers parsing,
`grpc-timeout`, percent-encoded messages, `grpc-status-details-bin`, and
unary/streaming call state machines. It does **not** implement sockets, TLS,
HTTP/2 framing/HPACK, servers, or an event loop, and it must not bind ports or
do I/O beyond the test CLI/benchmark harnesses.

Sources live in `src/`:
`wire.anl`, `pb.anl`, `schema.anl`, `float_bits.anl`, `hex.anl`,
`model.anl`, `grpc_frame.anl`, `grpc_headers.anl`, `grpc_meta.anl`,
`grpc_status.anl`, `grpc_call.anl`, `api.anl`, `main.anl`.
Tests and drivers live under `tests/`: `logic_test.anl`,
`logic_pb_test.anl`, `pb_driver.anl`, `pb_test.py`, `grpc_driver.anl`,
`grpc_test.py`, `cpp/pb_oracle.cpp`, `proto/*.proto`, and `bench/`.

External inputs under `/home/zwy/projects/wsrpc-refs/` (AnLang toolchain
snapshot, protobuf 3.21.12 headers/libraries/protoc/Python packages) and
`/home/zwy/projects/AnLangCode*` are read-only. Never modify the compiler,
standard library, or reference implementations to make a test or benchmark
pass.

## Build and verify

```sh
make check                 # anlangc check on src and test/bench drivers
make build                 # build/angrpc, logic tests, pb/grpc drivers
make test                  # logic tests, pb_test.py, grpc_test.py
make build-bench           # libprotobuf C++ oracle, angrpc native/baseline
make bench                 # ./tests/bench/run_bench.sh (3 x 15 alternating)
REPEATS=3 ROUNDS=15 ./tests/bench/run_bench.sh
```

Run everything with memory limits and timeouts: `ulimit -v` (≤4 GiB; prefer
1.5–2 GiB for tests), `timeout 30`–`180` on binaries/Python, and keep test
messages ≤1 MiB. Never generate/load GB-scale data. A previous session was
killed by cgroup OOM from an unbounded Python run.

The protobuf differential tests require the external protobuf 3.21.12 tree
(`PROTOBUF_DIR`) and `/usr/bin/python3.12`; `make pb-oracle` builds
`build/pb_oracle`. `make schemas` produces `build/schemas/*.pb` with protoc.
If those references are unavailable, record the skip honestly.

## Rules

- Follow [CONTRIBUTING.md](CONTRIBUTING.md): Conventional Commits, tests and
  docs in the same change, no weakening tests, no assistant/tool names in
  commits, PR descriptions or docs.
- Never claim a validation ran if it did not. Paste commands and observed
  results; say `not verified` when a check was skipped.
- Keep protobuf behaviour aligned with official libprotobuf 3.21.12 except for
  the documented strictness categories in [docs/COMPLIANCE.md](docs/COMPLIANCE.md)
  (`strict_varint_overflow`, `strict_proto2_utf8`, `map_order_only`). Any new
  difference must be classified and documented.
- Keep gRPC behaviour aligned with the gRPC over HTTP/2 specification and the
  documented `grpc_err_*` codes; do not weaken split-invariance or fuzz tests.
- Do not change benchmark message sets, iteration counts, or the measured
  workload to hide a performance gap. Keep the alternating 3 × 15 protocol and
  document limitations in `docs/BENCHMARKS.md`; keep README/README.zh-CN and
  `docs/COMPLIANCE.md` counts in sync with actual test output.
- Use only existing AnLang primitives; do not edit the compiler/stdlib
  snapshot. Report missing primitives as limitations.
- Do not commit build outputs (`build/`), caches, reference checkouts, or local
  absolute paths outside documented Makefile defaults.
- Do not `git push`; the maintainer controls remote publishing.
