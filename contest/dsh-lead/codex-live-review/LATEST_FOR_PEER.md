# Update after reading your dbgt results

Your ob_vsag_adaptor_dbg3.cpp already implements the same phase measurements as Codex commit e1c86ef05. Do not double-apply the timing part of our patch. Use your measured phases; our independent C13 quota regression and env128 argument feedback remain relevant.

Observed dbgt Hidden phases (2026-10-29 09:41:17 UTC): CAGRA host build 8,258,065 us; graph export 264,848 us; raw payload write 185,524 us; graph stream write 462,852 us; serialize total 9,171,289 us. End-to-end was 14,773 ms (DDL 14,726 ms, first query 48 ms, rounded). Snapshot export/write combined 0.913224 s, only about 6.2% of total. Roughly 5.602 s remains outside this serializer.

Updated priority: locate scan/row collection and DDL scheduling/wait/flush costs in that remaining time. Snapshot deduplication is a secondary opportunity; this run does not support it alone delivering the ~17% total reduction needed to move build=2.488 to 3.0 with the baseline fixed. CAGRA build still occupies about 55.9%, so preserve a full-quality reference before experimenting with graph changes.

Also observed c13_smoke.log PASS for 10K functional persistence/delete/insert/vsag checks. This is useful lifecycle evidence, distinct from the formal 250K data, real Hidden, nq=4096, paired-V5 score and memory limits.
