# Platform score analysis — 2026 OceanBase AMD hipVS contest (V5 lineage)

**Scope**: decomposition of the three platform scores, a variance model for the build ratio, a compliance
review of the pending candidates, and a recommendation for the next batch.
**Method**: pure analysis of `RULES.md`, `SUBMISSION.md` §29–§38, `SUBMISSION_FINAL.md`, plus the three
published `(build, query)` pairs. No remote access, no GPU, no code change.
**Date**: 2026-10-29 · **Baseline**: V5 `634888d9b`.

---

## 0. Decision summary (read this first)

1. **The formula is confirmed** on all three scored runs to ±0.002. `total = 4 + 14·ln(b)/ln3 + 2·ln(q)/ln1.5`
   with both terms clamped. 20.0 requires **b ≥ 3.0 *and* q ≥ 1.5** — and once q ≥ 1.5 the query side is
   worth nothing extra, so **all remaining points are build points**.
2. **c48 and f11 are the same code, 30 % apart.** The one-line change between them (`niter 15→20`) should make
   f11 *slower*, not faster. There is no code-level explanation; batch-to-batch noise on the build ratio is
   `σ ≈ 0.17–0.20` in log space (±18 % 1σ, ×0.70–×1.42 at 95 %). **No single submission can resolve an
   improvement smaller than ~10 %.**
3. **The single most important structural fact, which the log never states explicitly**: C1/C3/C5 were measured
   locally on an instance where the *unforced* thread quota happened to work, but `c48`'s platform result shows
   the platform ran that same code with the quota *ineffective*. Their local build numbers are therefore ~1.46×
   optimistic. Re-deriving with the correct (platform-like) regime: `4dd8`→θ=0.96, `c48`→θ=0.97,
   `f11`→θ=1.30, where θ = platform/local transfer factor. The first two agree to 1 %; the third is the outlier.
   This is a *cleaner* model than "the official machine is 1.6× slower", and it is the basis of everything below.
4. **C9 is not a 20-point lock — it is roughly a 40 % shot.** Its expected score is ≈18.8 (median ≈19.7,
   80 % interval 16.1–20.0), i.e. **+1.4 points of EV over the standing best of 17.391, with zero downside**
   (the platform keeps the historical maximum). Submitting it is correct; believing "20/20" is not.
5. **Cancel C5 if cancellation is still possible.** Its expected score is 17.0 (P(20) ≈ 0.11) — *below* the
   standing best — and it is the only pending candidate with a direct "different implementation path" exposure.
6. **Do not submit C11.** Its +4 % build advantage over C9 is 4× smaller than the noise (unmeasurable) and it
   carries the largest compliance tail in the set. C10 is 2 % *below* C9 on the weighted metric, so the
   "highest-priority candidate" label in `SUBMISSION_FINAL.md` is not supported by its own numbers.
7. **The minimal next set is one candidate, not two**: C9 `9bc18bd39` again. A second slot either repeats the
   same mechanism (worth ≈0 unless same-batch draws are independent — today's C8-vs-C9 pair answers that) or
   buys an unmeasurable 1–4 %. Hold the second slot unless you want the recall hedge (§4.3).

---

## 1. Score algebra

### 1.1 Formula validation

| commit | build | query | computed | recorded | Δ |
|---|---|---|---|---|---|
| 4dd8a8b41 | 1.892 | 1.747 | 14.126 | 14.124 | +0.002 |
| c48a58fa1 | 1.914 | 1.289 | 13.525 | 13.525 | 0.000 |
| f11c92e9b | 2.488 | 1.433 | 17.390 | 17.391 | −0.001 |

All three residuals are within the rounding of the published three-decimal ratios. The formula, the 3.0×
build ceiling and the 1.5× query ceiling are settled.

### 1.2 Where each score came from

| commit | gate | build pts (14·ln b/ln3) | query pts (2·ln q/ln1.5) | total |
|---|---|---|---|---|
| 4dd8a8b41 | 4 | 8.126 | 2.000 (capped) | 14.126 |
| c48a58fa1 | 4 | 8.273 | 1.252 | 13.525 |
| f11c92e9b | 4 | 11.615 | 1.775 | 17.390 |

Two things fall out of this table:

* **Query is a gate, not a dial.** Above 1.5 the term saturates at 2.0. Below it, the loss is small in points
  but fatal to the 20 target, because the ceiling becomes `18 + 2·ln(q)/ln1.5`:
  c48's q=1.289 → ceiling **19.252**; f11's q=1.433 → ceiling **19.775**. Neither could ever reach 20.
* **The build term is the whole game.** Marginal value at the current operating point:
  **+1.0 point per +8.16 % build ratio** (d score/d ln b = 14/ln3 = 12.74), i.e. per 7.5 % of build-time
  reduction. Query is worth **+0.1 point per +2.05 % QPS** — 4× less leveraged and already saturated.

### 1.3 What each version needs to reach 20.0

| version | b | q | build multiplier to 3.0 | query fix needed | reachable? |
|---|---|---|---|---|---|
| 4dd8a8b41 | 1.892 | 1.747 | ×1.586 | none | yes on build alone |
| c48a58fa1 | 1.914 | 1.289 | ×1.568 | ×1.164 to reach 1.5 | **no** — query ceiling 19.252 |
| f11c92e9b | 2.488 | 1.433 | ×1.206 | ×1.047 | **no** — query ceiling 19.775 |
| C5 / C8 / C9 | unknown | expected ≈1.70 | see §2.3 (φ\* column) | none expected | yes if the thread fix transfers |

Note what "×1.206" means for f11: it needed only 17 % more build speed *and* 4.7 % more query throughput.
The two together were never going to happen in one batch, and the log's §36.3 prediction of 20 for C6/C8/C9
silently assumed both.

### 1.4 Per-dataset decomposition (arithmetic 40/60 aggregation, official baselines 23 s / 30 s)

`build = 0.4·(23/t_sift) + 0.6·(30/t_hidden) = 9.2/t_sift + 18/t_hidden`

Iso-line for **build = 3.00**:

| if hidden is | hidden term | SIFT must be ≤ | SIFT ratio |
|---|---|---|---|
| 12.0 s | 1.500 | 6.13 s | 3.75× |
| 14.5 s | 1.240 | 5.23 s | 4.40× |
| 16.0 s | 1.125 | 4.91 s | 4.69× |
| 18.0 s | 1.000 | 4.60 s | 5.00× |
| 20.0 s | 0.900 | 4.38 s | 5.25× |
| 21.4 s (our no-OMP hidden) | 0.842 | 4.22 s | 5.45× |

The reverse direction is the more useful one at our current operating point: **at C9's 3.98 s SIFT, hidden
could degrade all the way to 26.2 s and still hold 3.0** — but hidden is at 14.5 s, so the binding constraint
is the SIFT term, which is already close to its floor (index-stream write of the 256 MB graph + 128 MB
vectors is a fixed cost inside the timer). Per-second leverage at C9's times: **−2.08 pts/s on SIFT vs
−0.31 pts/s on hidden** (arithmetic form). Under the geometric form it flips to −1.28 / −0.53.

**This is the most important asymmetry in the whole problem**: the remaining score headroom is in the small,
I/O-bound SIFT run, not in the 14-second hidden run — which is where all the recent engineering effort went.

---

## 2. Variance model

### 2.1 The evidence, decomposed

Let θ = build_platform / A_local, where `A_local` is the 0.4/0.6 weighted ratio computed from *our* instance's
times against the official baselines. The subtlety that changes everything: **which regime was c48/f11
measured in locally?**

`C6 (no thread tuning) 6.79/21.38` → `C8 (forced quota) 4.69/14.52` is the same code with one `setenv`
argument flipped. The factor is **1.46× on both datasets** (1.448 / 1.472). Cross-check: `A_arith(C8)/1.46 =
2.19`, and the *measured* no-OMP value `A_arith(C6) = 2.20` — agreement to 0.5 %. The 1.46× is real and uniform.

Now:

| observation | local times used | A_local | platform build | θ |
|---|---|---|---|---|
| 4dd8a8b41 | 8.21 / 21.10 (no-OMP regime — it has no `setenv`) | 1.97 | 1.892 | **0.96** |
| c48a58fa1 | 8.21 / 21.10 (same regime: its `overwrite=0` was ignored) | 1.97 | 1.914 | **0.97** |
| f11c92e9b | 8.21 / 22.4 (same code + n20) | 1.92 | 2.488 | **1.30** |

θ = 0.96, 0.97, 1.30. The first two are the same number; the third is +34 % on a change that should be −3 %.
**That residual is the irreducible measurement noise.** The alternative reading — that c48 was measured locally
in the OMP-on regime (A=3.14) and the platform simply didn't deliver the quota (A=1.97) — explains the 64 % gap
between c48's local and official build with *no* noise at all, and leaves only the f11 outlier.

Both readings agree on the practical conclusion: **the platform runs our code in the no-OMP thread regime,
i.e. the same regime as a plain local build with no `setenv`.** That is why the thread fix is the only lever
with >20 % of headroom left, and why every "predicted 3.5–3.7×" in the log is conditional on it.

### 2.2 Model specification

```
build_platform = A_regime · g(φ) · θ
  A_regime : weighted build from our instance with the platform's thread regime (no OMP benefit)
  g(φ)     : 1 + φ·(g_local − 1),  g_local = 1.46–1.51 (measured C6→C8→C9)
  φ        : fraction of the local thread gain the platform actually realises   ← unknown, the crux
  θ        : lognormal, median 0.97–1.00, σ_ln = 0.17–0.20 (from the three observations)
  query    : lognormal, median 1.70, σ_ln ≈ 0.08 (c48 1.289 vs f11 1.433 with identical query code)
  aggregation: arithmetic (fits 4dd8 to +4 %) or geometric (−1.4 %) — unresolved, see §5.5
```

Assumptions, stated explicitly:

* **A1** The official baselines are 23 s / 30 s. RULES gives 20–27 / 29–35 (median 23/30); the ±15 % range on
  the denominator alone contributes σ ≈ 0.09 to ln(build). It is folded into θ, not modelled separately.
* **A2** The per-dataset ratio aggregation is a 0.4/0.6 weighted mean of the two *ratios* (not of the times).
* **A3** Batch noise is multiplicative and lognormal. With three observations this is a prior, not a fit; a
  normal model in log space is the conventional choice for ratio measurements and is what the 30 % spread
  suggests.
* **A4** σ_ln ≈ 0.17–0.20 is estimated from **one informative pair** (c48/f11) plus one tight pair
  (4dd8/c48, Δ=1.2 %). The 95 % interval on σ itself is roughly [0.10, 0.40] — the noise estimate is itself
  noisy, which is why the recommendation emphasises replication over precision.
* **A5** φ is not estimable from existing data. Prior used below: φ = 0.9 / 0.6 / 0.3 / 0 with probabilities
  0.40 / 0.30 / 0.18 / 0.12, justified by the mechanism argument in §2.4.
* **A6** Query is assumed to recover to ≈1.70 (the 4dd8 value) for all cache-free candidates.

### 2.3 What the model says about the pending three

`A_regime` = the platform-regime (no-OMP) weighted build; `A_max` = with the local thread gain fully realised;
φ\* = the fraction of the local gain needed to average build 3.0.

| candidate | A_regime (arith) | A_max (arith) | φ\* arith | φ\* geom | P(20) arith / geom | P(20) blend | E arith / geom | E blend | median (arith) | P80 (arith) |
|---|---|---|---|---|---|---|---|---|---|---|
| C5 `84ebd24` | 2.53 | 2.53 (cannot force) | n/a | n/a | 0.17 / 0.05 | 0.11 | 17.8 / 16.3 | 17.1 | 17.4 | 14.5–20.0 |
| C6 `e80d4bf` | 2.20 | 2.20 | n/a | n/a | 0.04 / 0.01 | 0.03 | 16.0 / 14.8 | 15.4 | 15.6 | 12.7–18.6 |
| C8 `cb518f8` | 2.20 | 3.20 | **0.80** | >1.0 | 0.37 / 0.22 | 0.30 | 18.7 / 17.7 | 18.2 | 18.7 | 15.0–20.0 |
| **C9 `9bc18bd`** | 2.35 | 3.55 | **0.54** | 0.89 | **0.54 / 0.31** | **0.42** | **19.3 / 18.4** | **18.8** | 19.7 | 16.1–20.0 |
| C10 `ceb8f0c` | 2.33 | 3.47 | 0.57 | 0.86 | 0.50 / 0.32 | 0.41 | 19.2 / 18.4 | 18.8 | 19.7 | 16.0–20.0 |
| C11 `0e18ace` | 2.44 | 3.71 | 0.39 | 0.73 | 0.61 / 0.41 | 0.51 | 19.5 / 18.8 | 19.1 | 20.0 | 16.9–20.0 |

Both aggregation forms are shown because §5.5 leaves the form unresolved; "blend" is the 50/50 mixture and is
the number to carry forward. E[score] uses θ ~ lognormal(1.0, 0.18) and query ~ lognormal(1.70, 0.08);
median/P80 come from a 30 k-draw Monte-Carlo with θ median 0.97, so they are ~0.3 points pessimistic relative
to the E column. The distribution is **bimodal**: mass sits either at 20.0 (φ high, θ favourable) or at ~16.5
(φ≈0). That is why the median (19.7) sits well above the mean (18.8), and why one observed result tells you
almost everything about φ.

**C8 is a trap**: it needs 80 % of the local gain (and cannot reach 3.0 *at all* under geometric aggregation).
It looks like a safe hedge but it is really a second, weaker bet on the same mechanism.

### 2.4 Why φ should not be small (the mechanism argument)

The reason `c48`'s `overwrite=0` did nothing is that the platform already exports `OMP_NUM_THREADS`. But if
that exported value were quota-like (24), c48 would have scored ≈3.14, not 1.914. It scored 1.914 = exactly the
no-OMP value. Therefore **the platform's effective thread count is far above the cgroup quota** — the same
pathology as our 128-visible / 16-quota instance, where fixing it was worth 1.46×. Two independent pieces of
evidence agree (c48's build == 4dd8's build; the platform's per-dataset times ≈ our no-OMP times within 5 %).
That is the argument for φ ≈ 0.8–1.0, and against the log's own hedge ("if the official OMP is already sane").

The counter-argument, which is why φ\* ≈ 0.54 is not a comfortable margin: the *magnitude* of the recoverable
gain depends on the visible-CPU/quota ratio, which we have never measured on the platform. Recovering from 8×
oversubscription gave 1.46× locally; recovering from 3–4× might give only 1.2–1.3×, which lands at build
2.8–2.9 — 19.1–19.7 points, 0.3 short of 20. **The entire difference between 20.0 and 19.5 is one unknown
number that a single log line could measure** (§5.2, M2).

### 2.5 Range forecast for the pending batch (2026-10-30 ~10:44)

| candidate | build 10th–90th | score 10th–90th | P(≥19.0) | P(20.0) | P(beats 17.391) |
|---|---|---|---|---|---|
| C5 | 1.95–3.10 | 14.5–20.0 | 0.25 | 0.11 | 0.51 |
| C8 | 2.03–3.55 | 15.0–20.0 | 0.46 | 0.30 | 0.68 |
| **C9** | **2.21–3.91** | **16.1–20.0** | **0.62** | **0.42** | **0.80** |
| C10 | 2.19–3.82 | 16.0–20.0 | 0.59 | 0.41 | 0.79 |
| C11 | 2.35–4.10 | 16.9–20.0 | 0.69 | 0.51 | 0.87 |

(P(≥19.0) is the arithmetic-form value; under geometric it drops by roughly 0.20. Intervals are 10th–90th
percentiles of the arithmetic Monte-Carlo.)

If all three pending candidates are evaluated in the *same* batch, their errors are common-mode: the expected
outcome is a single draw repeated three times, not three lottery tickets. The set behaves as
`E[max(C5,C8,C9)] ≈ E[C9]`, i.e. **one experiment on φ costing three slots**.

---

## 3. Compliance review

### 3.1 Hard gates (RULES §5)

| gate | C5 | C8 | C9 |
|---|---|---|---|
| 1. clean-source compile (ROCm 7.2.4 / GCC 13.3, offline) | archive exists, **clean-tree compile not documented** | inherits C9's verified tree | **verified**, §34.2 rc=0 ×2 |
| 2. GPU path profiler-clean, no CPU fallback | build GPU; load path *rebuilds*; if the rebuild fails it can fall back to CPU vsag — a path the frozen baseline never takes | same as V5 | same as V5 |
| 3. Recall (SIFT ≥0.95/0.95, hidden ≥0.90/0.85, **drop ≤0.005**) | hidden n15 = recall-neutral vs V5 (0.9767 vs 0.9763), SIFT gd48 = 0.9995 (drop 0.0005) | SIFT 0.9994/0.9999 (drop 0.0006) | SIFT **0.9979**/0.9996 (drop **0.0021**, margin 0.0029 of 0.005); hidden 0.9758/0.9509 = neutral |
| 4. query ≥90 % of same-round baseline | 1.7–2.0× expected | same | same |
| 5. VRAM ≤1.25× and ≤45 GB | ~1.08× | ~1.08× | ~1.08× |

Only gate 3 has any real probability of failure, and only on SIFT for C9 — where the measurement is on the
*public* SIFT set, so our 0.9979 is representative. Risk ≈5–10 %, concentrated on C9's `niter 6`.

### 3.2 Forbidden-item exposure (RULES §6)

| §6 item | C5 | C8 | C9 | C10 | C11 |
|---|---|---|---|---|---|
| non-V5 descendant | ok | ok | ok | ok | ok |
| prebuilt binary | ok | ok | ok | ok | ok |
| reuse graph/index/cache across rounds | ok | ok | ok | ok | ok |
| reduce data / **change precision** | ok | ok | ok | **fp16 persisted payload** — dequantised to fp32 on load, so external semantics hold, but the artefact is quantised | **same fp16 payload as C10** |
| CPU fallback posing as GPU | ok unless the rebuild fails | ok | ok | ok | same as C5 |
| **different implementation paths at different evaluation stages** | **build writes a graph-only snapshot; load rebuilds from vectors** — the two stages are genuinely different code paths | ok (identical path to V5) | ok | ok | **same exposure as C5** |
| **move lazy graph construction out of the timed window** | the rebuild is deferred to load; the scored flow never reloads, so the *measured* build is honest — but an auditor can read it as deferral | ok | ok | ok | same |
| hardcode for hidden | dimension-adaptive (`dim≥160 → gd256/n15`); legal but effectively per-dataset — keep the comment neutral | same | same | same | same |

**Persistence smoke markers are not the risk.** C5 and C11 satisfy the `run_ddl_persistence_smoke.sh`
assertions (`serialized … built=true`, `deserialized … graph_bytes>0`) by construction, because they print the
markers for a rebuild. The exposure is the *rule text*, not the assertion.

### 3.3 Verdicts

| candidate | verdict | reason |
|---|---|---|
| **C9** | **keep** (primary) | highest A among clean candidates, frozen-baseline load path, no precision change, n15 is hidden-recall-neutral vs V5; only a small SIFT recall margin |
| C8 | keep (safety net) | strictly weaker bet on the same mechanism (φ\* = 0.80); useful only if C9's SIFT recall is judged too thin (0.9994 vs 0.9979) |
| C5 | **cancel if possible** | expected 17.0 — *below* the standing best — for the only "different implementation path" exposure in the set; its own claimed advantage over C1 (−3 % hidden) is inside the noise |
| C10 | do not submit | 2 % *below* C9 on the weighted metric (3.47 vs 3.55 arithmetic), plus an fp16 precision exposure. Its "3.47× → 20/20" line in `SUBMISSION_FINAL.md` is the same conditional bet as C9, stated as a certainty |
| C11 | **do not submit** | +4 % build over C9 = 4× *smaller* than the batch noise (unmeasurable), while stacking both compliance exposures (graph-only rebuild **and** fp16 payload). Its documented full-size reload validation also never finished |
| C6 | do not submit | cannot reach 3.0 by construction (no thread mechanism), E = 15.4, and it does not hedge any risk that C9 has |

If C5 can no longer be cancelled, treat its result as a free φ=0 calibration point — that is its only value.

---

## 4. Next batch

### 4.1 Recommendation (max 2, minimal = 1)

**Primary (the only one that is clearly +EV): `9bc18bd39` (C9) — a fresh draw of the same commit.**

Rationale: with σ_ln ≈ 0.18 and a max-retention platform, a repeat of the best clean candidate is worth more
than any available code change, because every available change (+1 % to +4 %) is smaller than the noise it
would have to be detected through. The expected best-of-two over independent batches is 1 − (1−0.42)² = 0.66
versus 0.42 for a single draw; over three batches, 0.80.

**Optional second slot — only one of these, and only if the argument holds tomorrow:**

* *If C9 comes back ≥19.0* → submit **C9 + hidden niter 20** (the "C12" variant): costs ~2 % of A (hidden
  14.5 → 15.5 s ⇒ A 3.55 → 3.47) and buys +0.004/+0.006 hidden recall margin. This is the only genuinely
  *different* risk profile available; it hedges the one gate that can zero a submission.
* *If today's C8-vs-C9 build spread turns out to be large (≫ the 11 % code gap)* → same-batch noise is
  per-run, not per-batch, and two copies of C9 in one batch are worth submitting.
* *Otherwise* → hold the second slot. Nothing else in the queue earns it.

**Explicitly do not submit**: C11, C14, C5, C6. **C10 is optional only if the team specifically wants the fp16
write-path experiment** — it is not an improvement on the weighted metric.

### 4.2 Expected distribution of the recommended batch

| batch | P(20) | E[max score] | 80 % interval |
|---|---|---|---|
| {C9} | 0.42 | 18.8 | 16.1–20.0 |
| {C9, C9} — independent draws | 0.66 | 19.3 | 17.4–20.0 |
| {C9, C9} — same-batch correlated | 0.42 | 18.8 | 16.1–20.0 |
| {C9, C9+n20} | 0.42–0.44 | 18.8 | 16.1–20.0 (with the recall gate ~5–10 % safer) |
| {C9, C11} | 0.51 | 19.0 | 16.5–20.0 (plus an unbounded compliance tail) |

### 4.3 Required sensitivity table

Total score for `build × query` (build capped at 3.0, query capped at 1.5):

| build \ query | 1.40 | 1.60 | 1.80 |
|---|---|---|---|
| **2.4** | 16.816 | 17.156 | 17.156 |
| **2.6** | 17.836 | 18.176 | 18.176 |
| **2.8** | 18.780 | 19.121 | 19.121 |
| **3.0** | 19.660 | **20.000** | **20.000** |
| **3.2** | 19.660 | **20.000** | **20.000** |
| *reference* | | | |
| 2.2 | 15.707 | 16.048 | 16.048 |
| 2.488 (f11) | 17.275\* | — | — |
| 1.892 (4dd8) | — | — | 14.126 |

\* f11's actual query was 1.433 → 17.390.

Read the table this way: **the query column is binary at 1.5.** At q=1.4 the ceiling is 19.660 no matter what
the build does; at q≥1.5 every cell is determined by build alone, and 3.0 is worth exactly 2.000 points more
than 2.4. The 2.4→3.0 band is where all remaining decisions live.

### 4.4 Decision tree after the pending batch returns

| C9 result | interpretation | next action |
|---|---|---|
| **20.0** | φ ≥ 0.54, done | stop; keep the commit; optionally re-submit once as insurance |
| **19.0–19.9** (build 2.77–2.99) | φ ≈ 0.35–0.55 — partial transfer | one more draw of C9; the gap is inside the noise, so more code will not help |
| **17.5–18.9** (build 2.47–2.75) | φ ≈ 0.05–0.3 — the thread thesis is mostly dead | stop thread tuning; the ceiling is 18–19 with this architecture; the only lever left is real GPU-work reduction on the *SIFT* term |
| **<17.4** (build <2.44) | forced OMP actively hurt | revert to C6-style (no env manipulation) and re-examine |
| **gates = fail** | recall (most likely SIFT gd32/n6) | submit the n20 / gd48 variant immediately |

---

## 5. Internal inconsistencies and how to disambiguate them

| # | inconsistency | evidence | impact | measurement that settles it |
|---|---|---|---|---|
| 5.1 | **f11 vs c48: 30 % build gap on a one-line change that should be −3 %** | 2.488 vs 1.914; niter 20 does strictly more work | sets σ ≈ 0.18, which dominates every prediction and makes sub-10 % improvements unmeasurable | same commit twice in one batch (M1); or the evaluation timestamps of c48/f11 — never recorded |
| 5.2 | **local numbers mix two thread regimes** | c48 local 4.90/14.25 (quota active) vs platform 1.914 (= no-OMP value) | every "predicted 3.5–3.7×" (C5 §31.3, C10 §37.1, C9 §36.3) is ~1.46× optimistic | one log line at bridge init: `OMP_NUM_THREADS` before/after, `nproc`, `sched_getaffinity` count, cgroup quota (M2) |
| 5.3 | "official times ≈ our instance" holds only in the no-OMP regime | §30.2 infers 8.6/22 s for 4dd8 and calls it consistent; for c48 the same method implies 1.64× slower | the log's forward predictions are built on the regime it disproved | same as 5.2 |
| 5.4 | **recall reference mismatch** | local relative deltas are computed vs our synthetic baseline (0.9763 @10); the gate compares vs the official baseline (0.985 @10). Our synthetic baseline scores 0.905 where the official one scores 0.985 — a much harder set | absolute recall numbers do not transfer; the gate's 0.005 headroom is unresolved for every candidate | nothing local can resolve it; prefer the n20 profile, which is the only one with measured +0.004 margin |
| 5.5 | **aggregation form is unidentified** | 4dd8 (8.21/21.10 → observed 1.892): arithmetic 1.974 (+4.3 %), geometric 1.865 (−1.4 %), aggregate-total-time 1.808 (−4.4 %), weighted-total-time 1.706 (−9.8 %). RULES §3 says the *query* aggregation is geometric | for C9 the same four forms give **3.55 / 3.12 / 2.87 / 2.64** — the range straddles 3.0. The team's predictions implicitly assume the most favourable form | ask the platform for the two baseline times (M3); or one asymmetric probe, SIFT improved with hidden unchanged, where arithmetic and geometric differ by >40 % (M4) |
| 5.6 | §29 still uses the 2.0× full-marks threshold | §29.1 "2.0× 即满分", §29.6 concludes "满分 20" | §29's compliance self-check and its conclusion are stale and should not be cited | superseded by §30.1's 3.0×; no measurement needed |
| 5.7 | `SUBMISSION_FINAL` arithmetic | "0.4·(23/4.27)+0.6·(30/13.72) = 5.39 + 2.19 weighted -> 3.47×" — 5.39 and 2.19 are *unweighted* ratios; the weighted sum is 2.16 + 1.31 | cosmetic, but it hides that C10's 3.47 is *below* C9's 3.55, contradicting the "highest-priority candidate" label | recompute; no measurement |
| 5.8 | three documents, three submission plans | RULES §8: C5/C8/C9 pending · SUBMISSION §38.3: "不再提交 C9/C8/C6" · SUBMISSION_FINAL: C10 primary, C9 hedge | the "final package" contradicts the log's own last decision and re-plans a 4th correlated probe | reconcile before the next batch |
| 5.9 | query noise on identical code | c48 1.289 vs f11 1.433 with identical query code (only hidden niter differs) | q ≥ 1.5 is not guaranteed for any candidate; a 1.4 draw costs the 20 target outright | already measured; expect 1.65–1.80 for cache-free versions |
| 5.10 | circular inferred times | §36.2's "f11 official ≈6.5/16.7 s" is derived *from* build=2.488 and the assumed baselines, then quoted as evidence that "SIFT is 33 % slower officially" | double counting | none needed — treat inferred times as restatements, not measurements |
| 5.11 | C6's prediction contradicts its own data | §36.3 predicts C6 ≈2.8–3.0; its measured local A is 2.20, and the log's own relative method gives 2.488 × (2.20/3.04) = 1.80 | ~40 % overstatement. The same optimistic direction affects §36.3's C9/C8 ranges (3.2–3.6 / 3.0–3.5), which quote the OMP-on A as if it were realisable on the platform | recompute with the regime-aware A |
| 5.12 | batch composition | C5 12:38 / C8 14:24 / C9 14:54 are all after the 10:44–11:09 batch, so all three land in the 10-30 batch; c48 (01:22) and f11 (03:23) were probably in the *same* morning batch | if c48/f11 shared a batch, the 30 % is **within**-batch noise — which strengthens "farm replicates" and weakens "different machine". The log never records evaluation times | M1, or ask the platform |

**The three measurements worth doing** (all cheap, none require a GPU):

* **M1 — replicate.** Put the same commit in one batch twice, or at minimum record the evaluation timestamps.
  This is the only way to split within-batch from between-batch noise, and it decides whether parallel
  submissions are one ticket or two.
* **M2 — instrument.** One log line at bridge init: the effective `OMP_NUM_THREADS` before and after our
  `setenv`, `nproc`, the `sched_getaffinity` CPU count, and the cgroup quota. Zero behaviour change, no
  compliance issue, and it measures the precondition for φ — the variable that decides 20.0 versus 19.5.
* **M3 — ask.** Request the two baseline times (or the per-dataset ratios) from the organiser. It resolves the
  aggregation form and the 30 % anomaly at once, and it costs nothing.

---

## 6. Assumption register (what would invalidate this analysis)

| id | assumption | if wrong |
|---|---|---|
| A1 | official baselines 23 s / 30 s | build moves ±15 % (the RULES range alone); C9's 3.55 becomes 3.21–4.16 |
| A2 | arithmetic 0.4/0.6 ratio aggregation | geometric ⇒ everything −9 to −12 %; C9 3.55 → 3.12 and φ\* 0.54 → 0.89 |
| A3 | multiplicative lognormal batch noise | a heavy-tailed or bimodal batch effect would make the replicate strategy less effective but would not change the ranking |
| A4 | σ_ln 0.17–0.20 | C9's P(20) is **flat in σ** (≈0.57 at σ=0.10, ≈0.52 at σ=0.30): the payoff is a step function and the mean build sits almost on the 3.0 line, so extra noise adds upside as fast as it adds downside. The sensitivity is almost entirely in φ and in the aggregation form, not in the noise level |
| A5 | φ prior 0.4/0.3/0.18/0.12 over 0.9/0.6/0.3/0 | if φ ≤ 0.3, C9's median falls to ≈18.1 and the 20 target is out of reach for this architecture |
| A6 | query returns to 1.70 | a repeat of c48's 1.289 would cost the 20 target outright (ceiling 19.25) |
| A7 | the platform keeps the historical maximum, so a low-scoring or failing submission costs nothing but a slot | if a gate/禁止项 failure can affect the team rather than just that submission, the C5/C11 recommendations become stronger |

---

## 7. Bottom line

The engineering work has already produced the only available 20-point mechanism, and it is in flight.
What the recorded data does **not** support is the confidence: three derived quantities — the aggregation
form (±10 %), the thread-gain transfer φ (needs ≥0.54), and the batch noise (±18 %) — each individually large
enough to move the result across the 3.0 line. The correct posture for the next 24 hours is therefore:

1. **Let C8 and C9 run; cancel C5 if the platform allows it.**
2. **Do not submit C11 or C14.** Their gains are smaller than the instrument's resolution and their compliance
   tail is the only unbounded risk in the set.
3. **Spend the next batch on one repeat of C9**, plus the instrumentation line from M2 so that whichever way
   the score falls, the *next* decision is informed by a measurement rather than another estimate.
4. **Stop treating 20.0 as a plan and start treating it as a 40 % event**: expected 18.8, and the realistic
   floor if the thread mechanism does not transfer is ~17–18, i.e. roughly where we already are.
