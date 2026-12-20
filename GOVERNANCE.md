# Governance

angrpc is a small project with a deliberately simple decision process. This
document says who decides what, and what evidence a decision needs.

## Roles

**Maintainer.** Merges to the default branch, publishes releases, and holds the
final say on parser semantics, the compliance whitelist, and benchmark scope.
The maintainer is the only role that can approve a change to the llhttp
whitelist, the error classification, or a new external dependency.

**Contributor.** Anyone who opens an issue, a design discussion, or a pull
request. Contributors do not need permission to propose; the proposal gate is on
integration, not on discussion.

There is currently one maintainer (Antruly). As the project grows, contributors
who have landed several substantive changes and demonstrated the judgment
described under [Decision standards](#decision-standards) may be invited to
become maintainers.

## Where a change belongs

| Kind of change | Repository |
| --- | --- |
| angrpc parser, chunked decoder, API, compliance tests, benchmarks and repository rules | This repository |
| AnLang language syntax/semantics, standard library, compiler (`anlangc`), LLVM backend | [Antruly/AnLangCode](https://github.com/Antruly/AnLangCode) / [Antruly/AnLang](https://github.com/Antruly/AnLang) |

The AnLang compiler and standard library are external inputs consumed as a
toolchain snapshot or checkout. angrpc must not modify the compiler to make a
test or benchmark pass; missing primitives are documented as limitations.

## Decision process

| Decision | Process |
| --- | --- |
| Bug fix, documentation, test | A pull request. The maintainer reviews and merges. |
| New parser/decoder feature or API change | A pull request with logic, vector, split and differential evidence. |
| New llhttp whitelist category or compliance rule change | A design discussion, RFC citation, and a matching update to `tests/compliance.py` and `docs/COMPLIANCE.md`. |
| New external dependency or benchmark tool | A design discussion and an explicit maintainer scope decision; development-only references must not be vendored. |
| Change to error codes or `parse_result` layout | A design discussion, tests updated, and migration notes in `CHANGELOG.md`. |
| Breaking change | The same as above, plus a `!` marker and migration notes in the changelog. |

## Decision standards

A decision — approval, rejection, or deferral — is expected to rest on:

- **Evidence.** Which claims were observed by a real run, which were derived
  from the source, and which remain unknown. "Should work" is not a result.
  Differential tests must show zero unexpected differences, and benchmark
  claims must cite the measured conditions and instruction counts where
  applicable.
- **Strictness and scope fit.** Whether the change preserves RFC 9112 strict
  parsing, the verilith-http 0.1.0 strict-mode baseline, and the documented
  llhttp compatibility policy.
- **Honesty about gaps.** Missing compiler primitives, sub-2× performance
  targets, or unsupported edge cases must be documented instead of hidden by
  changing the benchmark or deleting a message.

A change that passes tests but claims coverage of an untested path is not
approvable.

## Disagreement

Disagreement is welcome and should be specific: name the claim, the evidence
against it, and what would change your mind. If a decision is disputed and the
maintainer is the deciding party, the maintainer states the reasoning in the
thread. A disagreement that cannot be resolved on evidence is resolved by the
maintainer, and the reasoning is recorded either way.

## Fail-closed default

When a scope, security, or compliance question is unresolved, the answer is
**no** — do not merge, do not whitelist, do not ship. Narrow the change or leave
it pending. Unresolved questions are recorded as unknowns rather than converted
into assumptions.

## Releases

The project follows semantic versioning. During the pre-1.0 period each
published release increments the minor version. Release notes are recorded in
[CHANGELOG.md](CHANGELOG.md) following Keep a Changelog and conventional commit
subjects.

## AI agents in this process

Agents may propose changes to their operator, draft code, and run verification.
They do not own a pull request, do not attest to human review, and do not claim
checks ran that were skipped. See
[CONTRIBUTING.md](CONTRIBUTING.md#ai-contribution-policy) and
[AGENTS.md](AGENTS.md).
