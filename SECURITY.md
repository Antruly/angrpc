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
- the affected component (`wire.anl`, `schema.anl`, `pb.anl`, `grpc_frame.anl`, `grpc_status.anl`, `grpc_call.anl`, or the test CLI);
- impact, the exact message bytes or record stream that reproduces it, and any
  suggested mitigation;
- whether the issue is a parser crash/hang, incorrect framing decision,
  smuggling-class acceptance, or a deviation from the documented RFC/llhttp
  compliance rules.

Remove credentials, tokens, private paths, and unintended personal data from
logs and sample inputs.

The maintainer will acknowledge the report, assess its scope, and coordinate
remediation and disclosure timing with the reporter.

## Security boundary

angrpc is a parser library, not a server or sandbox.

- **Inputs are untrusted bytes.** Parsing must be memory-safe and terminate on
  adversarial, truncated, or malformed HTTP/1.x input. The differential corpora
  and split tests cover malformed messages, obs-fold, bare LF/CR, conflicting
  `Content-Length`/`Transfer-Encoding`, Host errors, chunk extensions, overflow
  and chunked malformations.
- **The library does not perform I/O.** It does not open sockets, files or
  network connections, and does not allocate beyond the caller-supplied header
  span vector growth (the CLI/test helpers additionally allocate result strings
  and hash buffers).
- **Callers own buffers.** Header name/value spans are byte offsets into the
  input buffer; callers must keep that buffer alive while using `str.slice`
  views. The chunked decoder mutates the caller's `std.vec` in place and treats
  the leading `len` elements as encoded input.
- **Limits are the caller's responsibility.** `max_headers` is configurable;
  callers should bound input size, header count and body lengths for their
  application. The parser reports a body framing result but does not consume or
  buffer the body.
- **Strict mode is intentional.** angrpc rejects several constructs llhttp
  accepts (or vice versa); see [`docs/COMPLIANCE.md`](docs/COMPLIANCE.md) for the
  exact documented deviations and RFC rationale. A difference that is not in the
  whitelist is a bug.
- **Development references are not runtime dependencies.** llhttp,
  picohttpparser and verilith-http are used only for development-time
  comparison and are not distributed with this repository. See
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Generated binaries

A native binary built from these sources with `anlangc build` is an ordinary
executable linked against libc and whatever runtime libraries the AnLang
toolchain uses. Treat it like any other compiled program: review the source it
came from, and do not run binaries from untrusted sources. The test CLI is for
differential testing and is not a hardened network service.

## Cryptography notice

`src/sha256.anl` is a small pure-AnLang SHA-256 implementation used by the test
CLI to hash decoded chunked bodies for differential comparison. It is not an
audited cryptographic library and should not be used as a general-purpose
security primitive.
