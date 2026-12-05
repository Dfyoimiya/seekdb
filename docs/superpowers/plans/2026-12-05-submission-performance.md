# Submission Performance Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans. The existing Windows validation agent owns all finley-win operations; root owns spin code and integration, and the query-path agent investigates NIO independently.

**Goal:** Demonstrate a repeatable same-environment throughput improvement over submitted revision `0b40e7c48`.

**Architecture:** Compare an exact baseline binary with isolated scheduling and response-path candidates, then retain only evidence-supported changes. Reuse current spin lifecycle/configuration and SQL NIO ownership protocols.

**Tech Stack:** C++17, native Rust SQL NIO, Linux pthreads, original Python evaluator and mysqltest.

**Spec:** `docs/superpowers/specs/2026-12-05-submission-performance-design.md`.

## Global Constraints

Do not modify official evaluator/client logic, fixtures, SQL results, affinity or kernel network settings to claim product gains. No C++ unit tests. Preserve all experimental failures. The user subsequently requested an immediate commit and push to a separate branch, `codex/final-cpu-spin-gated`, while the second performance pair finishes. Keep that publication separate from a formal competition submission; do not modify the submission branch.

The organizer screenshot confirms PyMySQL **1.0.2**. Use Python 3.12.10 + PyMySQL 1.0.2 for primary acceptance on finley-win; retain 1.2.4 as separate regression evidence. Conditional scoring removes only `query_error_rate`; incomplete rounds, failed writes and all other failures remain invalid. See [round-two evidence](../../competition/cpu-busy-spin-round2-validation.md).

## Review Focus

- Spin hints must not make idle/stop waits unbounded: execute real-process lifecycle integration.
- SMT contention reductions must retain useful scheduling behavior: compare QPS and adapter kernel CPU.
- NIO must not free request memory while still writing: review commit/completion ownership before editing.
- Nonblocking write backpressure and errors must preserve progress: test native Rust state transitions and real SQL clients if selected.
- Client-version and time-order effects must not be called product gains: separate versions and alternate repeated runs.

## Task 1: Lock a fair control

- [x] Fetch submission branch, verify code equivalence with prior baseline and merge current conversation material into the isolated candidate branch.
- [x] Build exact submission control in a separate remote directory; preserve existing candidate binary.
- [x] Run the initial control/current candidate pair on Python 3.12.10 + PyMySQL 1.2.4. Baseline 374.40 versus original auto 308.20 is -17.68% under conditional scoring. Preserve this regression; it is not the primary competition environment.

## Task 2: Test a spin hint

**Files:** `src/observer/omt/cpu_busy_spin.cpp`; existing `tests/integration/cpu_busy_spin.py`.

- [x] Replace the compiler-only busy body with architecture spin hints without changing worker lifecycle/configuration.
- [x] Build and execute lifecycle integration; independently inspect the assembly/architecture guards. ARM64 hint+NIO experimental build passed lifecycle and eight official mysqltests; minimum 100 ms idle deadline, observed disable/reclaim 104 ms. Independent x86 hint-only build, lifecycle and eight mysqltests passed; disable/reclaim 204 ms. These results do not validate the later session gate.
- [x] Complete the first fixed-environment 1.0.2 baseline/hint pair: 193.65 versus conditional 304.55 (+57.27%). Hint writes 20/20 and readiness 10/10 passed; raw score remains null from query errors, with worse query P99. The 1.2.4 hint attempt remains invalid after a failed write and final checkpoint mismatch.
- [ ] Repeat complete 1.0.2 comparisons before selecting a final candidate; one pair does not establish stable gains or hint-specific benefit over the old spin implementation.

## Task 3: Investigate response scheduling

- [x] Trace small response staging, commit, reactor wake, socket writes and final completion; document a safe minimal candidate or reject it.
- [x] Implement one independent change in `rust/sql-nio/src/request.rs`; new `tests/integration/nio_small_response.py` checks real protocol behavior. The existing crate disables unit tests and this request entry is a CXX boundary, so use full Linux compilation and real-process integration instead of adding FFI unit tests. All seven protocol checks and eight official mysqltest cases pass on ARM64. Independent static review found no confirmed Major/Blocker.
- [x] Benchmark NIO separately with spin disabled, then reject it. ARM64 1.2.4 first pair was affected by a large initial baseline anomaly; the next two baseline/candidate means differ only +1.79%. Official-client 1.0.2 single-pair baseline 816.85 versus NIO 796.80 is -2.45%. No clear gain, so restore `request.rs` and archive the protocol script outside the repository at `cpu-spin-validation/round2-local/nio-small-response-experiment.py`. Preserve the independent patch and every raw run. NIO is not part of the selected product change.

## Task 4: Final evidence

- [ ] Alternate at least two control and two selected-candidate complete runs on PyMySQL 1.0.2, retaining all attempts.
- [ ] Run all eight official functional tests, source/fixture integrity checks and cleanup for the final candidate; earlier baseline/hint passes do not cover new session-gate code.
- [ ] Independent review, report exact gains and limitations, and commit only the selected implementation and evidence summary.

## Task 5: Session-gated spinning, if it improves stability

**Files:** `src/sql/session/ob_user_resource_mgr.{h,cpp}` exposes the existing connection-resource count under its read latch; `src/observer/omt/cpu_busy_spin.{h,cpp}` and `ob_server_runtime.cpp` pass/check it; `rust/config/parameters.yaml` declares `_cpu_busy_spin_min_sessions`; `tests/integration/cpu_busy_spin.py` checks real process behavior.

- [x] Freeze the incremental patch relative to the tested hint candidate, excluding NIO and earlier hint changes, with per-file SHA256 in `cpu-spin-validation/round2-session-gate-metadata.json`.
- [x] ARM64 full build (743.364 s), frozen seven-file hash verification, NIO exclusion and eight official mysqltests. Binary SHA256 is recorded in `cpu-spin-validation/round2-local/gated-build-integrity.json`; test instance destroyed. Native macOS module-only `clang++ -Werror` compilation also passed.
- [x] On ARM64, verify one high-rate client plus a control connection does not activate spin, eight clients do, dropping to low concurrency expires the deadline, and threshold 0 restores rate-only activation. Serial traffic reached 16167.86 requests/s with 0.00992 spin cores; post-concurrency serial traffic reached 9629.87 requests/s with zero spin cores. Disable/reclaim 134 ms; graceful exit 5.98764 s. These are lifecycle traffic rates, not competition QPS.
- [x] Complete Windows gate build, unchanged seven-file source verification, lifecycle and eight official mysqltests. Binary SHA256 `996c73fbf40a962d8de6f44dc1932cf8e7cfe2d0c40697f12dc73b3bb9f07f99`; serial and post-concurrency serial spin both zero, active 1.817 cores, disable/reclaim 358 ms, graceful exit 7.946 s.
- [x] Complete the first 1.0.2 gate workload: conditional 302.50 versus baseline 193.65 (+56.21%), writes 20/20, readiness 10/10, only query-error-rate rejection. Checkpoints fell to 13.25–14.22 s and 0–0.089 spin cores, versus non-gated hint 27.48–34.09 s and about 23 cores. Raw score remains null; two query resets remain.
- [ ] Finish baseline-2 then gate-2 and compare complete repeated runs. Gate-1 and both repeat runs use external sampler v2, which adds passive TCP connection counts only; baseline-1/hint-1 used v1. Official evaluator and clients are unchanged.
- [x] Independently review count lifetime, latch discipline and stop/renewal behavior; no confirmed Major/Blocker. The resource count includes idle user sessions and asynchronous disconnect retirement. Repeated performance and final integrity/cleanup checks remain pending; do not claim this fixes HTTP errors yet.
