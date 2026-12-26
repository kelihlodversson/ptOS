# Repository instructions

Follow the repository workflow and project conventions in [CLAUDE.md](CLAUDE.md).

## CI and regression coverage

Extend an existing test suite, fixture, runner group or canonical architecture
profile when adding coverage. Prefer production configurations and the existing
build, boot and test-media infrastructure. Keep individual test results
identifiable.

Ordinary pull requests target 6–8 GitHub Actions runner jobs after matrix
expansion across workflows, including aggregation. A new job, workflow or
matrix case requires a distinct coverage or execution need. Document that need
and the additional expanded job count and expected runner time in the PR for
review. Prefer target-specific, nightly or explicit qualification runs for
expensive exhaustive matrices.

Preserve correctness, security and supported ABI coverage. When changing a
test's scope or tier, update its inventory or coverage entry in
[doc/ci.txt](doc/ci.txt). Verify that required checks still report failures for
every required case.
