# SET Initialization Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans. Root owns the product change and integration; the test worker owns the regression script; the Windows agent exclusively owns remote execution.

**Goal:** Measure whether eliminating unrelated password-context preparation improves QPS or P99 over v13 without CPU spinning.

**Architecture:** Lazily initialize one statement-local password context at its first actual use, preserving the existing hooks and final cascade. Compare an isolated exact-v13 build with the candidate using unchanged official workloads.

**Tech Stack:** C++17, Python/PyMySQL integration, Linux/WSL2, official mysqltest.

**Spec:** `docs/superpowers/specs/2026-12-05-set-initialization-design.md`.

## Global Constraints

- Base branch on `b9b2cd506315eabb67663804f61e37b708beb953`; do not include spin code or parameters.
- Do not modify the official adapter, evaluator, fixtures, network settings or SQL semantics.
- No C++ unit tests. Preserve all failed experiments and raw scoring results.
- The Windows subagent owns all finley-win operations. No simultaneous builds and performance tests on that host.

## Review Focus

- Multiple password assignments initialize once and preserve statement order and length cascade.
- DEFAULT, invalid values, scope and privilege errors retain their behavior.
- A later assignment error preserves the baseline's partial updates and suppresses final cascade.
- Ordinary and mixed user/session/global SETs have the same observable values and warnings.
- Microbenchmark changes and run-to-run noise are not presented as official throughput gains.

## Task 1: Isolate and implement

- [x] Create the no-spin branch at exact v13 and preserve the published spin branch.
- [x] Change only `src/sql/engine/cmd/ob_variable_set_executor.cpp`: one initialized flag, first-use initialization in the existing password-variable hook, conditional final cascade.
- [x] Independently review the one-file product patch before freezing it for Windows. No confirmed Blocker/Major; concurrent global configuration reads now occur at the first password assignment rather than before expressions execute.

## Task 2: Regression and build

- [x] Add `tests/integration/set_initialization.py` with deterministic behavioral output and optional separate SET/connection timing. Twenty-eight cases; baseline runtime calibration remains mandatory.
- [x] Build exact v13 and the frozen candidate in separate Windows directories; bind source and binary hashes.
- [x] Run the regression on both, compare normalized outputs, and pass all eight official mysqltest cases. Both pass 28 behavior cases with identical output (21 successes, 7 expected SQL errors) and 8/8 mysqltest. Preserve the initial test-script PyMySQL percent-formatting failure and the corrected second attempt separately.

## Task 3: Measure and conclude

- [x] Run B1/C1/B2/C2 with the fixed official 1.0.2 client and no spin code; retain every run. All four pass the original evaluator, with zero query errors and all writes/readiness probes complete.
- [x] Compare QPS, P99, readiness, writes/errors and supporting microbenchmarks. Mean aggregate QPS is 194.875 versus 194.650 (-0.11546%); P99 has no consistent improvement. The microbenchmark also shows no clear gain. Retain this as an experiment, not a demonstrated performance improvement.
- [x] Verify source/evaluator/fixture integrity and clean up only this task's processes. Final integrity and cleanup reports both pass.
- [x] Document the measured result and commit the reviewed implementation plus tests and report on the separate branch.
