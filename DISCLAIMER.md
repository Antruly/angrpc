# Disclaimer

## Responsible use

angrpc is an protobuf wire-format and gRPC framing/HTTP-2-semantics protocol library for
lawful software development: building servers, proxies, gateways, test harnesses
and protocol tooling you own or are authorised to work on.

The project does not support and will not help with:

- building malware or tooling whose purpose is to attack, deceive, or degrade
  another system;
- bypassing authentication, access controls, or transport security on systems
  you do not control;
- using the parser to construct protocol desynchronization attacks against third-party systems against third-party
  systems;
- violating the licences of development references (llhttp, picohttpparser,
  verilith-http) or other libraries you use.

## User responsibility

You decide what input you parse and what you do with the framing verdict.
angrpc reports body framing (protocol events) and parses
chunked bodies in a caller-owned buffer; it does not enforce application-level
policy, connection limits, timeouts, or body size limits. Callers should bound
inputs and treat the library output as one component of a complete HTTP
implementation.

The project is pre-1.0. It is tested on Linux (`x86_64`) with the toolchains
described in the README, but it is not audited for every platform, ABI, or
workload. Do not rely on it for safety-critical or regulated deployments without
your own review and validation.

## Benchmarks and claims

Benchmark numbers in `docs/BENCHMARKS.md` are measured on one machine with
specific compiler/toolchain versions, input messages, and harness rules. They
describe that measurement, not a guarantee for every workload. Where the
requested performance targets are not reached, the remaining gap and its
instruction-level/microbenchmark evidence are documented rather than hidden by
changing the benchmark methodology.

## No warranty

The software is provided under the [MIT License](LICENSE), without warranty of
any kind. See the licence for the full terms.
