# Disclaimer

## Responsible use

angrpc is a protobuf wire-format and gRPC protocol-layer library for lawful
software development: building servers, proxies, gateways, test harnesses and
protocol tooling you own or are authorised to work on.

The project does not support and will not help with:

- building malware or tooling whose purpose is to attack, deceive, or degrade
  another system;
- bypassing authentication, access controls, or transport security on systems
  you do not control;
- using the library to construct protocol desynchronization or
  decompression-bomb attacks against third-party systems;
- violating the licences of development references (protobuf/libprotobuf,
  grpcio, AnLang toolchain) or other libraries you use.

## User responsibility

You decide what input you parse and what you do with the decoded messages,
framing verdicts, and status. angrpc parses protocol bytes and exposes spans
and events; it does not enforce application-level policy, connection limits,
deadlines, or transport security. Callers should bound inputs (message size,
frame size, decompressed size, recursion depth), validate the HTTP/2 transport
independently, and treat the library output as one component of a complete
gRPC implementation.

The project is pre-1.0. It is tested on Linux (`x86_64`) with the toolchains
described in the README, but it is not audited for every platform, ABI, or
workload. Do not rely on it for safety-critical or regulated deployments
without your own review and validation.

## Benchmarks and claims

Benchmark numbers in `docs/BENCHMARKS.md` are measured on one machine with
specific compiler/toolchain versions, input messages, and harness rules. They
describe that measurement, not a guarantee for every workload. Where the
requested performance targets are not reached, the remaining gap and
microbenchmark analysis are documented rather than hidden by changing the
benchmark methodology.

## No warranty

The software is provided under the [MIT License](LICENSE), without warranty of
any kind. See the licence for the full terms.
