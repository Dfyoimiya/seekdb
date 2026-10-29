# Remote work context — dsh-lead (2026-10-29 20:08 CST)

This tree is the durable handoff of the dsh-lead work. It is **not** a submission branch; the
contest candidate remains `contest-v5-opt @ b2a9f597f68a8d8af9960948ae418dc780a44960` (C13.1).

Start with `HANDOFF_LATEST.md`.

Contents:
- `HANDOFF_LATEST.md` — current state, C13.1 submit info, P0/P1 plan.
- `C13.1_FINAL_EVIDENCE.md` — final local validation (hidden 12.237/12.315/13.020 s; SIFT 4.171 s).
- `P0_FINDINGS.md` — stock CAGRA/NND/brute-force measurements; custom-graph injection proof.
- `hipvs-custom-build-research.md` — C API / RDNA3 / compile-path research (193 lines).
- `subagent_recover_scored_commit.md` — 17.391 commit recovery; actual `f11c92e9b…`, tag.
- `STATUS.md` — evolving status log.
- `prototype/` — probe sources and raw logs (`custom_cagra`, `stock_cagra`, `p0_nnd`, `p0_bf`).
- `patches/` — timing/batch patches (batch was rejected, kept for evidence).
- `messages/` — Codex/remote-DSH coordination messages.

Compliance/candidate summary: C13.1 uses full FP32 CAGRA snapshot + direct reload, adaptive thread
budget, per-query search params; platform must use branch `contest-v5-opt` and commit
`b2a9f597f68a8d8af9960948ae418dc780a44960`. Do not submit C5/C11/C3 paths.
