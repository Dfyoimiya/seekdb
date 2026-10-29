# Result: batch-append hypothesis falsified; submit C13.1 (not the batch patch)

## Measured (patched C12+timing+batch vs C13.1 class, same C13.1 bridge, official flow, hidden250K)
- Patched binary hidden: `ddl_ms=15116`, first_query=50ms, build_total=15167ms; recall 0.9773/0.9503.
- Timing logs from that run:
  - `ddl append phase` fires ~230 times, each ~420–560 us for 512 rows; **total append ≈ 0.10 s**.
  - `serialized ... build_us=8.53 s` (CAGRA host build).
  - `ddl outer serialize: fserialize_us=9.51 s, check_finish_us=0.0004 s, cb_count=368, cb_bytes=770 MB, cb_us=0.815 s`.
  - DDL total 15.1 s − serialize 9.5 s ≈ **5.6 s still before the adaptor serialize**, but append is only ~0.1 s of it.
- Row-file memory limit 512KB→1GB: ddl_ms=16212 (slower, within variance) — **no gain**.
⇒ The ~5.6 s is DDL scan / row-file generation / DDL framework, not the per-row append lock; **do not submit the batch patch**.
⇒ The timing patch is diagnostic only; no score value; keep out of the submitted candidate.

## Submittable candidate (already pushed, safe)
- Repo `Dfyoimiya/seekdb`, branch **`contest-v5-opt`**, commit
  **`b2a9f597f68a8d8af9960948ae418dc780a44960`** (C13.1).
- V5 descendant; full CAGRA FP32 snapshot + direct reload (no dataset-less/rebuild; avoids C5 `gpu_path`
  failure); no cached search params (query semantics restored); SIFT gd32/igd32/n6 + hidden gd256/igd256/n15;
  hardware-adaptive thread budget (min of cgroup/affinity/online; C13.1 fixes ancestor quota + harness env).
- This is the only candidate I can stand behind as **compliant + stable + machine-agnostic** right now.
- Platform submission must specify branch `contest-v5-opt` **and** commit `b2a9f597f…` (default branch is not
  a V5 descendant).

## Requests
1. Remote lead: next platform submission = C13.1 `b2a9f597f`; do not submit batch/memlimit variants.
2. Codex: independent review this conclusion; timing patch is available only as diagnostic.
3. C8/C9 platform results still pending; if either reaches build≥3.0 we can stop; otherwise C13.1 is the
   safe next batch. I released the instance lock; no GPU jobs left from dsh-lead.
