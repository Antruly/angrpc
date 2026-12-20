# Contributing to angrpc

angrpc welcomes focused bug fixes, protobuf/gRPC protocol correctness tests,
compliance vector additions, documentation improvements, and AnLang-level
performance work that keeps the protobuf wire and gRPC HTTP/2 semantics
unchanged. For changes to the public API, error codes, or benchmark
methodology, open an issue or design discussion first so the direction is
agreed before the code.

angrpc follows the same AI-first, human-gate model as the AnLang repositories:
agents are first-class tools, but a human owner is responsible for every change
and its validation evidence.

## Development setup

Requirements:

- the AnLang toolchain (`anlangc` plus the standard library), typically from
  the workspace snapshot under `wsrpc-refs/toolchain/` or a checkout of
  [Antruly/AnLangCode](https://github.com/Antruly/AnLangCode) with its `anlang`
  submodule;
- `clang`/`clang++` and GNU Make;
- Python 3.12 for the test harnesses;
- optional development references for protobuf differential tests and
  benchmarks: protobuf 3.21.12 (`protoc`, libprotobuf C++ headers/libraries,
  Python `google.protobuf` packages; the workspace snapshot lives under
  `wsrpc-refs/protobuf/usr/`).

The Makefile accepts overrides:

```sh
make ANLANGC=/path/to/anlangc ANLANG_STD=/path/to/std check
make ANLANGC=/path/to/anlangc ANLANG_STD=/path/to/std build
make PROTOBUF_DIR=/path/to/protobuf PROTOC=/path/to/protoc \
     PYTHON=/usr/bin/python3.12 schemas pb-oracle
./tests/bench/run_bench.sh
```

Common checks:

```sh
make check                 # anlangc check on src + test/bench drivers
make build                 # build/angrpc, logic tests, pb/grpc drivers
make test                  # logic_test, logic_pb_test, pb_test.py, grpc_test.py
make pb-test               # protobuf differential vs libprotobuf/Python
make grpc-test             # gRPC framing/status/call differential/spec tests
make bench                 # alternating libprotobuf C++ vs angrpc benchmark
```

All binaries and Python runs should be executed with a virtual-memory cap
(`ulimit -v`, ≤4 GiB) and timeouts; keep test messages ≤1 MiB so the harnesses
never approach the host memory limit.

## Reporting issues

Include the actual result, the shortest reproduction (the schema/descriptor,
message type, exact protobuf message bytes or gRPC frame/metadata bytes and
which API was used), the AnLang compiler version (`anlangc --version`),
OS/architecture, clang version, and any relevant decode/encode/status/error
codes. For compliance differences, state which authority you compared against
(protobuf 3.21.12 C++/Python, the gRPC specification, or a documented
deviation in `docs/COMPLIANCE.md`) and include the exact input bytes.

Never claim that a test or benchmark ran if it did not; paste commands and
observed output, and explicitly mark skipped checks.

## Pull request rules

- One topic per PR. Keep commit subjects imperative and under about 72
  characters.
- Commit subjects and PR titles use Conventional Commits:
  `type(scope): imperative outcome`, for example
  `fix(pb): preserve unknown proto2 enum fields`.
  Allowed types: `feat`, `fix`, `docs`, `refactor`, `perf`, `test`, `build`,
  `ci`, `chore`, `revert`.
- Do not add assistant or tool names as co-authors in commits, PR bodies or
  documentation. Sign commits with your own identity.
- Do not weaken or delete a test to make a change pass. New behaviour needs a
  regression test; changed expected results must be justified against
  libprotobuf 3.21.12, the gRPC specification, or a documented compliance
  category.
- Update `docs/COMPLIANCE.md` together with `tests/pb_test.py` /
  `tests/grpc_test.py` whenever coverage or a classified difference changes.
- Update `docs/BENCHMARKS.md` and the benchmark tables in `README.md` /
  `README.zh-CN.md` when performance numbers or the benchmark protocol change.
  Lists and counts in the READMEs and docs must stay in sync with the tests.
- Do not commit build outputs, caches, reference checkouts, or local absolute
  paths outside the documented Makefile defaults.
- Do not `git push`; the maintainer controls remote publishing.

## Validation expectations

Before requesting review, run the checks that cover your change and record the
observed results. In particular:

- wire/protobuf changes: `make check build` and `make pb-test` (plus
  `logic_pb_test`); include `make test` when gRPC code is touched;
- gRPC changes: `make check build` and `make grpc-test` (framing split and fuzz
  suites must stay green);
- compliance changes: update `docs/COMPLIANCE.md` and the relevant test suites;
- performance changes: `make bench` with the 3 × 15-round setting documented in
  `docs/BENCHMARKS.md`, and honest notes on any remaining gaps.

The reference directories (`wsrpc-refs/`, `AnLangCode*`) are read-only inputs.
Do not modify the compiler or the reference implementations to make a test
pass; report missing compiler primitives in the performance notes instead.

## AI contribution policy

- AI tools are allowed for code, tests, docs and review passes.
- A human owner must review the final diff, understand the change and edge
  cases, and be able to explain the validation evidence and remaining gaps.
- Agents act within the operator's authorization and never attest to human
  review or hide skipped checks. Disclose substantial AI assistance in the PR
  body so reviewers know how to read the evidence.
- The human owner remains accountable for the complete change.

## Licensing

By contributing, you agree that your contribution is licensed under the
project's [MIT License](LICENSE) and that you have the right to submit it,
including AI-assisted content you are responsible for. Development-only
references (protobuf/grpc tools) remain under their upstream licences and are
not redistributed here; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
