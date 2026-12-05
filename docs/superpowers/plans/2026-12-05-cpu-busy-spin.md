# CPU Busy Spin Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans; implement in this session. Validate C++ through real process integration, as required by AGENTS.md.

**Goal:** Add controllable load-triggered spinning to the final competition branch.

**Architecture:** A runtime-owned Linux pthread group samples the existing MySQL counter from timeup(). Atomic deadlines bound CPU consumption independently of the timer. Configuration uses the existing generated Rust config interface.

**Tech Stack:** C++17, Linux pthreads, existing YAML configuration generator, Python/PyMySQL process integration.

**Spec:** `docs/superpowers/specs/2026-12-05-cpu-busy-spin-design.md`

## Global Constraints

Keep official adapter and benchmark unchanged. No C++ unit tests. License headers and no project prefix on new classes. Start from origin/2026-competition-final b9b2cd506315eabb67663804f61e37b708beb953 on codex/final-cpu-busy-spin.

## Review Focus

- stop racing with timer update must not recreate threads.
- partial pthread creation failure must reclaim all threads and retry with backoff.
- delayed callbacks must not leave a stale busy state indefinitely.
- affinity restrictions and non-Linux builds must remain bounded/supported.
- idle and disabled states must release CPU; QPS improvements must not conceal failed correctness checks or worse P99.

## Task 1: Runtime service and integration

Files: new `src/observer/omt/cpu_busy_spin.{h,cpp}`, existing `ob_server_runtime.{h,cpp}`, `observer_source_inventory.bzl`, `rust/config/parameters.yaml`; new `tests/integration/cpu_busy_spin.py`.

Interface: `CpuBusySpin::update(uint64_t requests, int threads, int64_t min_requests, int64_t idle_us)` returns POSIX errno on creation failure, `stop()` permanently stops/reclaims the group. Runtime owns one instance; update is called every timeup and stop from runtime stop/destruction.

- [x] Run the process integration against the existing binary and record the missing-parameter failure (existing binary revision e48026e7b; rebuilt candidate uses b9b2cd506 plus this patch).
- [x] Implement bounded worker lifecycle, traffic sampling, monotonic deadline and dynamic parameters; wire build inventory.
- [x] Build seekdb on the existing Linux VM, run process integration and multimodal_search mysqltest (8/8 passed).

## Task 2: Performance evidence

- [x] Run original official throughput stack with candidate spinning disabled and enabled, alternate order for repeats.
- [x] Save raw results outside the repository, add a performance report and usage documentation under docs/competition/.
- [x] Review final evidence/diff and commit the validation report; implementation and concurrency review were committed in 1a01b5e33.

Pre-flight: Task 2 consumes the real binary and dynamic parameters from Task 1; interface names match the spec.

Execution update: the user selected finley-win for development/testing and explicitly requested a subagent to own that machine. Performance comparisons use its 24 CPU x86_64 WSL2 environment, in an isolated checkout; local ARM64 results are supporting validation only.

Review: an independent reviewer found the Android macro overlap; excluded Android explicitly. Increased pthread stack reservation to 256KiB to leave space for executable static TLS. No remaining confirmed Major/Blocker in the reviewed code. Fault injection for partial creation failure, delayed timer and controlled stop/update overlap remains outside the measured coverage.

Validation corrections: seekdb intentionally maps SIGTERM to SIGKILL; use SIGUSR1 and include prepare_stop's existing five-second grace. The mysqltest client needs MYSQLTEST_VARDIR/MYSQL_TMP_DIR for fixture cleanup. The benchmark CSV record endings were recovered in an external copy to exactly match the unmodified manifest hashes; no official Python logic or expected outputs changed.

Performance outcome: Python 3.14 off/auto/auto/off plus explicit 24-worker tuning produced throughput gains but no valid overall score. A failed DELETE was verified on a copy of the persisted database: its original row remained and no commit event existed. Python 3.12 with the same PyMySQL 1.0.2 was available in a prior environment, so a separate off/24/default-auto comparison was added. Its off group passed with score 195.55; default auto delivered 308.05 diagnostic QPS (+57.53%) but failed query_error_rate, while the 24-worker run stopped at a checkpoint after a failed DELETE, also verified on its own database copy. All eight rounds, failures and incomplete results are retained. Final source/binary/official-fixture integrity and process cleanup passed. These checks execute the plan; they do not establish that the optimization passes the competition gate. Detailed evidence and scoring limitations are in docs/competition/cpu-busy-spin-validation.md.

Scoring clarification from a subsequent user-provided official-group screenshot: the organizer says the query error rate rejection was removed. The fetched public upstream d2742de15 still includes it, so the deployed rule is not verified by the public code. If only that rejection is removed, the preserved complete default-auto round conditionally scores 308.05; its other checks passed. This is not a new evaluator run. Failed writes/incomplete checkpoints remain failures. The earlier zero-point budget inference is withdrawn; original artifacts and evaluator code remain unchanged.
