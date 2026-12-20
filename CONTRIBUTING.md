# Contributing to angrpc

angrpc welcomes focused bug fixes, protobuf/gRPC protocol correctness tests,
compliance vector additions, documentation improvements, and SIMD/performance
work that keeps the protobuf wire and gRPC HTTP/2 semantics unchanged. For changes to the
public API, error classification, or benchmark methodology, open an issue or
design discussion first so the direction is agreed before the code.

angrpc follows the same AI-first, human-gate model as the AnLang repositories:
agents are first-class tools, but a human owner is responsible for every change
and its validation evidence.

## Development setup

Requirements:

- the AnLang toolchain (`anlangc` plus the standard library), typically from
  the workspace snapshot under `angrpc-refs/toolchain/` or a checkout of
  [Antruly/AnLangCode](https://github.com/Antruly/AnLangCode) with its `anlang`
  submodule;
- `clang` and GNU Make;
- Python 3 for the test harnesses;
- optional: Rust/Cargo + `verilith-http 0.1.0` for the differential suites,
  `picohttpparser` for benchmarks, and protobuf C++ / Python oracle 9.5.0 sources for the protobuf C++ / Python oracle
  oracle.

The Makefile accepts overrides:

```sh
make ANLANGC=/path/to/anlangc ANLANG_STD=/path/to/std check
make ANLANGC=/path/to/anlangc ANLANG_STD=/path/to/std build
./tests/run_tests.sh
make bench PICO_DIR=/path/to/picohttpparser
make protobuf C++ / Python oracle-oracle protobuf C++ / Python oracle-diff LLHTTP_DIR=/path/to/protobuf C++ / Python oracle
```

Common checks:

```sh
make check                 # anlangc check on src/main.anl, logic_test, bench
make build                 # build/angrpc and build/logic_test
./tests/run_tests.sh       # logic, vectors, diff, split, protobuf C++ / Python oracle diff
make diff-test             # verilith differential only
make split-test            # split-invariance tests only
make protobuf C++ / Python oracle-diff           # protobuf C++ / Python oracle 9.5.0 oracle differential only
make bench                 # five-column alternating benchmark
```

The verilith differential requires the Rust tool
(`build/cargo-diff/release/verilith-diff`) built from a local `verilith-http`
checkout. If it is unavailable, `tests/diff_test.py` and `tests/split_test.py`
report a skip rather than failing, and CI runs the standalone logic and vector
tests. Likewise, `protobuf C++ / Python oracle_diff.py` skips when the oracle binary is unavailable;
CI has an optional lane that builds protobuf C++ / Python oracle from source and runs it.

## Reporting issues

Include the actual result, the shortest reproduction (message bytes plus whether
you used the request, response, streaming or chunked API), the AnLang compiler
version (`anlangc --version`), OS/architecture, clang version, and any relevant
`parse_result` / chunked result fields. For compliance differences, state which
baseline (RFC 9112, verilith-http 0.1.0 strict mode, or protobuf C++ / Python oracle 9.5.0 strict
mode) you compared against and include the exact input bytes.

Never claim that a test or benchmark ran if it did not; paste commands and
observed output, and explicitly mark skipped checks.

## Pull request rules

- One topic per PR. Keep commit subjects imperative and under about 72
  characters.
- Commit subjects and PR titles use Conventional Commits:
  `type(scope): imperative outcome`, for example
  `fix(chunked): reject chunk extensions with bare CRLF`.
  Allowed types: `feat`, `fix`, `docs`, `refactor`, `perf`, `test`, `build`,
  `ci`, `chore`, `revert`.
- Do not add assistant or tool names as co-authors in commits, PR bodies or
  documentation. Sign commits with your own identity.
- Do not weaken or delete a test to make a change pass. New behavior needs a
  regression test; changed expected vectors must be justified against RFC 9112
  or a documented compliance category.
- Update `docs/COMPLIANCE.md` and `tests/compliance.py` together when adding a
  new protobuf C++ / Python oracle whitelist category; every difference must remain classified.
- Update `docs/BENCHMARKS.md` and the benchmark tables in `README.md` /
  `README.zh-CN.md` when performance numbers or the benchmark protocol change.
  Lists and counts in the READMEs and docs must stay in sync with the tests.
- Do not commit build outputs, caches, reference checkouts, or local absolute
  paths outside the documented Makefile defaults.

## Validation expectations

Before requesting review, run the checks that cover your change and record the
observed results. In particular:

- parser/decoder changes: `make check build` and `./tests/run_tests.sh` (or the
  applicable subsets if optional references are absent);
- compliance tests: `make protobuf C++ / Python oracle-diff` when protobuf C++ / Python oracle sources are available;
- performance changes: `make bench` with the 3×15-round setting documented in
  `docs/BENCHMARKS.md`, plus repeatable instruction-count evidence (callgrind or
  equivalent) if claiming a speedup.

The reference directories (`angrpc-refs/`, `AnLangCode/`, `anlang-fm/`) are
read-only inputs. Do not modify the compiler or the reference implementations to
make a test pass; report missing compiler primitives in the performance notes
instead.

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
references (protobuf C++ / Python oracle, picohttpparser, verilith-http) remain under their upstream
licences and are not redistributed here; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
