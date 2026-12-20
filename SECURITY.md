# Security Policy

## Supported versions

Security fixes are provided for the latest state of `master` (and the default
branch of the repository's upstream). angrpc is pre-1.0; until the first tagged
release, fixes land on the default branch. Upgrade before reporting a problem
that may already have been resolved.

## Reporting a vulnerability

Do not disclose vulnerabilities in a public issue.

Use **Report a vulnerability** in the repository's **Security** tab to submit a
report privately, or contact the maintainer through the repository's listed
security contact. Include:

- the affected revision;
- operating system and architecture;
- the affected component (`wire.anl`, `schema.anl`, `pb.anl`, `grpc_frame.anl`,
  `grpc_headers.anl`, `grpc_meta.anl`, `grpc_status.anl`, `grpc_call.anl`, or
  the test CLI);
- impact, the exact message bytes, descriptor set, or metadata/frame bytes that
  reproduce it, and any suggested mitigation;
- whether the issue is a parser crash/hang/out-of-memory, an incorrect gRPC
  framing/status decision, acceptance of a malformed/over-limit message, or a
  deviation from the documented compliance rules.

Remove credentials, tokens, private paths, and unintended personal data from
logs and sample inputs.

The maintainer will acknowledge the report, assess its scope, and coordinate
remediation and disclosure timing with the reporter.

## Security boundary

angrpc is a protocol library, not a server or sandbox.

- **Inputs are untrusted bytes.** Parsing must be memory-safe and terminate on
  adversarial, truncated, or malformed protobuf/gRPC input. The differential
  corpora and fuzz/split tests cover malformed varints, invalid wire types,
  length overflows, invalid UTF-8, deep recursion, unknown fields, invalid
  frames, compression bombs against size caps, bad base64, and malformed
  metadata.
- **The library does not perform network I/O.** It does not open sockets,
  connect, or run an event loop. The CLI/test drivers and benchmark harnesses
  read files/arguments and write stdout only.
- **Callers own buffers and limits.** Zero-copy field spans point into the
  input buffer or pinned internal strings; callers must keep referenced buffers
  alive while using views. Frame size, message size, decompressed size, and
  recursion depth limits are configurable; callers should choose limits
  appropriate for their application.
- **Compression.** gzip/deflate decompression uses the standard library zlib
  bindings and enforces an output size cap; callers should still apply
  application-level message-size limits.
- **Strict mode is intentional.** angrpc rejects some inputs libprotobuf
  accepts (for example >64-bit varints and invalid UTF-8 in proto2 strings);
  see [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md) for the documented deviations.
  An unexpected difference is a bug.
- **Development references are not runtime dependencies.** protobuf
  (`protoc`, libprotobuf C++, Python packages) is used only for development-time
  comparison/benchmarking and is not distributed with this repository. See
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Generated binaries

A native binary built from these sources with `anlangc build` is an ordinary
executable linked against libc and whatever runtime libraries the AnLang
toolchain uses. Treat it like any other compiled program: review the source it
came from, and do not run binaries from untrusted sources. The test CLI is for
manual/protocol testing and is not a hardened network service.

## Cryptography notice

angrpc does not implement cryptography or TLS. Status details parsing handles
base64 only as a transport encoding; it is not a security primitive.
