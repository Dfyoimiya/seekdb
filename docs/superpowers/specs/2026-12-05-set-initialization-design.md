# SET initialization without CPU spinning

The user selected the SET initialization optimization and requested a separate
branch without spinning, with a subagent comparing QPS and P99 against v13 on
finley-win. Branch `codex/final-set-init` starts at exact v13
`b9b2cd506315eabb67663804f61e37b708beb953`; the published spin branch is unchanged.

## Approach

Every variable SET currently initializes `ObValidatePasswordCtx`, obtaining a
schema guard and four global password settings even for ordinary session SETs.
Initialize that context once, on the first assignment to a password length or
character-count variable. Run the existing final password-length cascade only
when that context was initialized successfully. Keep conversion, scope,
privilege, assignment ordering, errors, and the password hooks themselves.

The user chose this narrow change over vector preparation reuse. Constant SET
expression shortcuts and AI/background changes remain out of scope. There are
no busy workers, new parameters, client changes, or benchmark-specific paths.

## Verification and selection

Run a real-client regression against both exact v13 and the candidate, comparing
values/errors for normal SETs, DEFAULT, mixed/multiple assignments, global
password cascades, failures after earlier assignments, and denied privileges.
Use integration tests rather than C++ unit tests. Also run all eight official
multimodal mysqltest cases. A separate connection/SET microbenchmark is only
supporting evidence, not the competition score.

The Windows subagent exclusively owns SSH, isolated builds, and benchmarks.
Hold Python 3.12.10, PyMySQL 1.0.2, all 24 logical CPUs, original evaluator,
fixtures, ports and workload constant. Run B1/C1/B2/C2 without overlapping
builds or tests. Preserve all runs and raw scores; any query-error-only
conditional result must still pass every other check. Report QPS, query P99,
readiness, writes and errors; do not promise a five-point score increase or
call a change an improvement unless the repeated results support it.
