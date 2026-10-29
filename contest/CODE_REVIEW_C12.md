# C12 Code Review — commit `a7549b023` (adaptive host-thread detection + C6 semantics)

**Reviewed commit:** `a7549b023de692469f0fa1fad87107a86345aad1` (branch `contest-v5-opt`, HEAD at review time; parent `1b68ed88e`).
**Frozen baseline:** `634888d9b037153fa143d2c913ba4b25503e1d62` — ancestry check passes (`git merge-base --is-ancestor` exit 0).
**Diff:** 2 files, +175 / −142: `tools/hipvs_bridge/seekdb_cuvs_bridge.c` (+162/−27) and `src/oblib/lib/vector/ob_vsag_adaptor.cpp` (+13/−115).
**Method:** read-only local git (no remote access, nothing pushed) + a standalone unit test of the cpuset parser. Working tree was clean, so all line numbers below are from the committed blobs and were cross-checked with `git show a7549b023:<path>`.
**Verdict:** **no blocker**; 4 major, 8 minor, 6 nit. MJ-2/MJ-3 are cheap must-fixes before the next platform batch; MJ-1 decides whether the whole adaptive bet can actually fire on the official machine.

---

## 1. What the commit actually does (verified, not taken from the message)

| Item | Verified state | Evidence |
|---|---|---|
| Files changed | only the two named files | `git diff --stat HEAD~1 HEAD` |
| Detection | `cpu.max` → v2 cpuset → `sched_getaffinity` → `sysconf(ONLN)`, min, clamp 1..64 | `seekdb_cuvs_bridge.c:58-103` |
| v1 quota | 2 fixed mount paths only, no `/proc/self/cgroup` | `:104-137` |
| Thread rule | keep env if `1 <= cur <= budget`, else `budget-1` (min 1) | `:144-160` |
| Runtime call | `setenv` + `dlsym(RTLD_DEFAULT,"omp_set_num_threads")` | `:157`, `:161-173` |
| Timing hooks | constructor + explicit call in `seekdb_cuvs_build` | `:177`, `:199` |
| SIFT / hidden profile | gd48/igd48/n8; gd256/igd256/n15 | `:203-211` |
| Adaptor | blob-identical to the C6-era adaptor | blob `5f557f0f810ac8f438ba9918a6cc925c3532cdeb` at `d9a478df5`, `e80d4bf69`, `4dd8a8b41`, `a7549b023` |
| Full snapshot | `cuvsCagraSerialize(..., true)` (include_dataset) | `seekdb_cuvs_bridge.c:283` |
| No cached search params | params created/destroyed per search | `seekdb_cuvs_bridge.c:230-261` |

---

## 2. Severity-ranked findings

### 2.1 Blockers

**None.** No finding can by itself fail a hard gate: no path switching, no precision change, no moved work, no recall-affecting parameter change relative to the already gate-tested C6 profile.

### 2.2 Major

#### MJ-1 — Cgroup discovery is namespace-root-only; nested v1 (and v2 child) quotas are silently missed
**Where:** `seekdb_cuvs_bridge.c:63` (`/sys/fs/cgroup/cpu.max`), `:81-82` (`cpuset.cpus.effective`, `cpuset.cpus`), `:107-116` (v1 `cpu,cpuacct` / `cpu`).
**Confirmed:** `/proc/self/cgroup` is never read (`grep -n 'proc/self/cgroup'` → no match). The v1 fallback handles exactly two *mount layouts at the namespace root*, not nested cgroup paths. There is also no v2 ancestor walk, and no cgroup-v1 cpuset path (`/sys/fs/cgroup/cpuset/...`).
**Why it matters:** if the evaluation container is the same kind as the local instance (`cpu.max` visible at `/sys/fs/cgroup`), detection works. If the harness starts observer in a child cgroup, or with `cgroupns` disabled (host cgroupfs mounted at `/sys/fs/cgroup`, process in `/docker/<id>` or a systemd slice), every quota read returns “missing/`max`”, `best` falls through to `sched_getaffinity`/online (128 on the local host), the 64 cap yields **63 threads**, and the candidate is back to the oversubscription pathology it was written to remove — i.e. C12 degrades to C6 on the platform and the entire adaptive bet silently fails. This is exactly the number the platform analysis says must be measured (M2).
**Minimal fix:** derive the paths from `/proc/self/cgroup` (line `0::/path` for v2; `N:cpu,cpuacct:/path` for v1), join them onto the matching mount point, and for v2 walk from the leaf up to the mount root keeping the min of finite `cpu.max` values (non-leaf `cpu` controllers are legal). ~35 lines, unit-testable with a path-string helper. Also log the *source* that won (`quota|cpuset|affinity|online`) plus raw `q/period`, cpuset count and affinity count — that is M2 from `PLATFORM_ANALYSIS.md:359`.

#### MJ-2 — `dlsym(RTLD_DEFAULT)` can bind to the wrong OpenMP runtime, and the log claims success without identifying it
**Where:** `seekdb_cuvs_bridge.c:161-173` (lookup at `:166`, “applied” at `:169`).
**Why it matters:** this build has at least two OpenMP implementations in the process:
* seekdb links `libgomp_static.a` (`src/oblib/lib/CMakeLists.txt:86`, x86_64 branch) into `oblib_lib`, an OBJECT library (`cmake/Utils.cmake:154-169`), and the executable is not built with `-rdynamic`/`--export-dynamic` (only `src/observer/BUILD.bazel:638` exports `obp_*`). Those libgomp symbols are therefore normally **not in `.dynsym`**, so `RTLD_DEFAULT` cannot reach the runtime that serves vsag/oblib.
* `libseekdb_cuvs_bridge.so` is a direct link dependency (`src/oblib/lib/CMakeLists.txt:93-95` → `oblib` STATIC at `src/oblib/CMakeLists.txt:326-327`), so it is a `DT_NEEDED` of `seekdb`; its ctor runs **at process start**, before `main`. Its dependency `libcuvs_c.so` (and ROCm below it) brings whatever dynamic OMP runtime hipVS was built with — libomp from clang, or libgomp.so.1, and possibly a second one via ROCm. `RTLD_DEFAULT` returns the first definition in global scope; if `libgomp.so.1` is earlier than `libomp.so.5` (or vice versa), the call configures the *other* runtime while logging `applied`. A no-op is indistinguishable from success.
**Also:** the comment says the `.so` may be `dlopen`-ed *after* libgomp cached the env — in this CMake packaging the `.so` is `DT_NEEDED`, so the constructor runs at process start, not at a late `dlopen`. That makes the `setenv` early *relative to the executable*, but not necessarily relative to a dynamic OMP runtime that is a dependency of `libcuvs_c.so`: dependency constructors run first, so if that runtime reads `OMP_*` in its own constructor, only a correctly-targeted `omp_set` helps; if it reads lazily (the usual libgomp/libomp behavior), the `setenv` is enough. The code cannot tell which case it is, which is why the DSO identity must be logged/verified.
**Minimal fix:** either delete `:161-173` (env path is the one that produced the measured C8 result) or, if kept for belt-and-braces, (a) log `Dl_info` via `dladdr((void*)set_n, &info)` and print `info.dli_fname`, (b) prefer a targeted scope: `void *h = dlopen("libcuvs_c.so", RTLD_NOLOAD|RTLD_NOW); set_n = dlsym(h, "omp_set_num_threads");` so the symbol comes from cuVS's own dependency scope, (c) never print “applied” without the DSO path. Signature/null handling is fine: `void omp_set_num_threads(int)` is identical in libgomp/libomp/Intel, and the null check is present.

#### MJ-3 — `OMP_NUM_THREADS=1` is treated as “sane”, which can silently neutralize the whole change
**Where:** `seekdb_cuvs_bridge.c:147` (`cur >= 1 && cur <= budget`), `:144-145`.
**Why it matters:** if the harness exports `1` (some runners do, to make timings deterministic), C12 keeps it, `setenv` is skipped, the build's host-side runs single-threaded, and the candidate's build lands at C6/no-OMP level. On the team's own 100k measurement, OMP=1 was 7.90 s vs 3.37 s at 16 (SUBMISSION.md:437) — i.e. the host-side cost is what this commit exists to remove. No gate is violated (the baseline runs under the same env), but the candidate's entire thesis fails silently. The c48 evidence (`PLATFORM_ANALYSIS.md:191-196`) suggests the platform's exported value is *high*, not 1, so probability is low — but the fix is one character and the downside is large.
**Minimal fix:** treat 1 as not-sane: `if (cur > 1 && cur <= budget)`. Keep 2..budget (see Q3). Log the override once per process.

#### MJ-4 — `threads = budget - 1` is unvalidated and diverges from the measured C8 setting
**Where:** `seekdb_cuvs_bridge.c:153` (and the comment at `:22`).
**Why it matters:** C8 — “forced OMP = quota”, full snapshot, same gd48/48/8 + gd256/256/15 profile — measured SIFT 4.69 s / hidden 14.52 s with **budget itself (16 on a 16-CPU quota)**, not `budget-1` (`SUBMISSION.md:978-985`). C12 on the same instance would use 15. During offline DDL the observer's other threads are mostly parked waiting for the DDL, so the “one core for the OS/GPU driver” is likely wasted; the measured delta is the only way to know, and C12's planned C9-vs-C12 A/B cannot separate `-1` from detection because both give 16/15 from the same quota. The rule is also inconsistent: the `keep` branch (`:147-148`) does **not** subtract 1, so a harness value equal to the budget is used at full count.
**Minimal fix:** in the override branch use `threads = budget` (matching the validated C8 configuration) and keep the `if (threads < 1) threads = 1` clamp; if the author wants to keep `-1`, make it an explicit constant/macro and A/B `budget` vs `budget-1` on one instance before submission. A 15-vs-16 difference is small (~3-6% of host-side parallel work), but this is a performance contest.

### 2.3 Minor

#### MN-1 — `ceil` quota rounding + “keep sane” can exceed a fractional quota
**Where:** `:70`, `:130` (`(q + period - 1) / period`), used as `budget` at `:142`, compared to `cur` at `:147`.
**Analysis:** with `threads = budget-1`, `ceil(q)-1` equals `floor(q)` for non-integral quotas and `q-1` for integral ones — a defensible net result (1.5 CPUs → budget 2 → 1 thread; 3.5 → 4 → 3 threads). But the *kept* branch compares `cur` against the ceil’d budget, so a harness value of 2 on a 1.5-CPU quota is kept (0.5 CPU oversubscription), and the logged `budget` overstates the real allocation. RESEARCH_INDUSTRIAL.md:52-54 recommends `floor`.
**Fix:** use `floor` for the budget that gates the keep decision (`cores = q / period`), or clamp `cur` to `floor(q)`; at minimum document that `budget` is `ceil` and that `threads` is the real count.

#### MN-2 — cpuset parser accepts malformed ranges and truncates at 4 KiB
**Where:** `:33-51`.
**Tested:** a standalone copy of the function gives correct results for `0-15`→16, `0-3,8-11`→8, `0-3, 8-11`→8, `""`→−1, `"\n"`→−1, `0`→1. Malformed `0-`→1 (instead of an error), `0-,8`→1 (silently drops the rest), and a >4095-byte fragmented mask is truncated (only the first `fgets`). `total` is `int` (`hi-lo+1` can overflow for absurd ranges).
**Impact:** none for valid kernel cpuset files on ≤64-CPU targets; robustness only.
**Fix:** treat `end2 == end + 1` after `-` as a parse error (return −1), stop on any character that is not `,`/space/tab/`\n`, accumulate in `long`/`size_t`, and use a larger or dynamically sized buffer if the host can exceed 1024 CPUs.

#### MN-3 — Affinity mask counts offline CPUs
**Where:** `:88-93`.
**Analysis:** `sched_getaffinity` returns the task's `cpus_allowed`; a CPU hot-unplug does not necessarily clear the bit. `CPU_COUNT` therefore can overcount. The `sysconf(ONLN)` min only helps when the mask count is *larger* than the online count, so a 20-bit mask with 4 offline CPUs and 124 online CPUs yields 20, not 16.
**Impact:** small on a static eval machine; the risk is a silent +1..+4 thread overshoot after hotplug.
**Fix:** read `/sys/devices/system/cpu/online`, build an online mask, `CPU_AND` before `CPU_COUNT`; or accept as documented limitation.

#### MN-4 — Thread policy is applied after `cuvsResourcesCreate`
**Where:** `:190` (`cuvsResourcesCreate`) vs `:199` (`ob_c12_apply_threads()`).
**Why:** `cuvsResourcesCreate` is where cuVS/raft creates the resource and possibly its host thread pool / first OMP use. Setting the policy after it is later than necessary (the constructor covers the common case, but the explicit call is the one that runs on the build pthread).
**Fix:** move `ob_c12_apply_threads();` to the top of `seekdb_cuvs_build` (before `calloc`/`cuvsResourcesCreate`).

#### MN-5 — `atoi` accepts partial values and the runtime call may not reach OpenMP team threads
**Where:** `:145`; `:164-169`.
**Analysis:** `atoi("8,4")` = 8, `atoi("8x")` = 8, `atoi("")` = 0 — acceptable in practice but unaudited. More substantively, `omp_set_num_threads` is per-thread ICV (FAISS FAQ, `_research/raw/faiss_faq.txt:242`); the constructor call runs on the startup thread, and cuVS-internal pool threads created before a later build keep their old ICV. The build-time call (on the build pthread) covers the build's own parallel regions; the env read-at-init is the stronger channel.
**Fix:** use `strtol` with `endptr`/range check; do not rely on the ctor’s `omp_set` to affect other threads (the line-199 call is the one that matters, which is already the case).

#### MN-6 — Duplicate detection and logs on every build; misleading `harness=` on the second call
**Where:** `:176-177` + `:199`; logs at `:149`, `:158`.
**Analysis:** the constructor runs once at startup and the build call runs again per build. After the first override, `getenv` returns **our own** value, so the second line prints `harness=15` (or whatever we set), which will confuse the M2 diagnosis. Quota is process-invariant (vLLM #34462), so caching the detection is safe; affinity can change, so re-reading affinity is fine but the `setenv`/log should be idempotent.
**Fix:** cache the computed `budget`/`threads` in a static (with the original `harness` string saved once), or log `source=self` when `env` equals the value we wrote.

#### MN-7 — Log line is not sufficient for M2 and its format is inconsistent
**Where:** `:149-151` vs `:158-159`.
**Analysis:** the `set` branch omits `online=`; neither branch prints raw `q/period`, the cpuset counts, the affinity count, or which path won; the `[v5-c12b]` prefix disagrees with the commit name (C12) and looks like a variant tag. `PLATFORM_ANALYSIS.md:359` explicitly asks for OMP before/after, nproc, affinity count, cgroup quota — this is the one measurement that decides whether the platform is in the 128-visible/16-quota regime.
**Fix:** one line: `[v5-c12] budget=%d src=%s quota=%ld/%ld cpuset=%d aff=%d online=%ld v1=%d harness=%s -> omp=%d (set|kept)`.

#### MN-8 — `setenv` from the multithreaded build path is MT-Unsafe per glibc (`const:env`)
**Where:** `:157`.
**Analysis:** glibc documents `setenv` as `MT-Unsafe const:env`; observer has ~240 threads at DDL time, and a concurrent `getenv` elsewhere could in theory see a reallocated `environ`. In practice the constructor has already installed `OMP_NUM_THREADS`, so the build-time call replaces the value (no `environ` reallocation) and the risk is negligible; the baseline/C8 code did the same.
**Fix:** set env only in the constructor; at build time call only `omp_set_num_threads` (and log). If the budget can change between startup and build, keep the second `setenv` but guard with a mutex-free “value changed” check.

### 2.4 Nits

* `#include <string.h>` was moved below the cuVS/ROCm headers (`:25`) — harmless, but the file’s style is libc headers first. `_GNU_SOURCE` placement (`:1-4`) is correct.
* The comment “leave one core for the OS/GPU driver” (`:22`) is only true in the override branch; the keep branch does not subtract one, and a 64-cap override yields 63 (not 62).
* `ob_c12_apply_threads` wrapper + unused `return threads` (`:174-176`) can be simplified.
* `fprintf` return values ignored (`:149`, `:158`, `:169`, `:171`) — fine for diagnostics.
* v1 path/period arrays (`:107-116`) duplicate layout knowledge; one array of `{quota, period}` structs is clearer.
* `build.sh` does not add `-ldl` (`tools/hipvs_bridge/build.sh:23-35`). Not a problem on the target image: the executable already links `-ldl` (`src/oblib/CMakeLists.txt:293`) and glibc ≥ 2.34 exports `dlsym` from libc; add it anyway for portability.

---

## 3. Answers to the seven review questions

### Q1 — Correctness of every detection path

| Path | Code | Verdict |
|---|---|---|
| v2 quota `cpu.max` | `:63-76` | Correct for integral quotas. Skips `max`, requires `q>0`, `period>0`. Fractional quota rounded **up** (`:70`); with `-1` the net thread count ≈ `floor(q)` except when the harness value is kept (MN-1). Only namespace-root path (MJ-1). No raw values logged (MN-7). |
| v2 cpuset | `:78-85`, parser `:29-57` | Valid kernel lists (ranges, commas, spaces, empty file) parse correctly — unit-tested. Effective-first-then-configured is right; `||` short-circuit means configured is only tried if effective is empty/unreadable. Malformed/4 KiB/int-overflow edge cases (MN-2). v1 cpuset path not read, but `sched_getaffinity` already reflects cpuset restrictions, so this is redundancy, not a gap. |
| affinity | `:86-94` | Correct for the common case; counts offline bits (MN-3). `CPU_SETSIZE` 1024 is far above the 64-cap. |
| online CPUs | `:95-99` | Host-wide `_SC_NPROCESSORS_ONLN`; used as a min, so it can only lower the budget — correct as a last resort. |
| v1 quota | `:104-137` | Works only when the process cgroup is the mount root (`/sys/fs/cgroup/cpu,cpuacct/...` or `/sys/fs/cgroup/cpu/...`). **Nested v1 paths from `/proc/self/cgroup` are not implemented** (confirmed: no such read anywhere). Hybrid hosts with a stale v1 mount could lower the budget spuriously (rare). |
| cap-64 | `:100-101` | No off-by-one: `best ∈ [1,64]`, `threads ≤ 63` when overriding; if the harness value is exactly 64 it is kept as 64 (inconsistent with the -1 but benign). With the observed 16–24-core allocation the cap never binds *if* a quota/cpuset is visible; it binds only in the 128-visible/no-quota case, where 63 threads is still 2.6× oversubscribed on 24 cores — see MJ-1. |
| cpuset vs quota mismatch | `:142` | `min(effective, v1)` is the right merge. |
| `budget=1` | `:143`, `:153-154` | `threads=1`; no zero/negative. The “leave one core” slogan does not apply (single-CPU task), but the clamp is correct. |
| 1.5 CPU quota | `:70` | `ceil(1.5)=2` → `threads=1` with env unset (OK); with harness env `2`, keep 2 (>1.5 available) — MN-1. |

**Bottom line:** the *arithmetic* is sound for valid inputs; the *discovery* is the weak part (MJ-1), and the *keep/override policy* is where the candidate can silently underperform (MJ-3, MN-1).

### Q2 — Risk of `dlsym(RTLD_DEFAULT, "omp_set_num_threads")`

* **Different runtime?** Yes, plausible and unverifiable from the code. See MJ-2: static libgomp is not exported, and hipVS’s dynamic runtime may be libomp or libgomp (or both via ROCm). The call may configure the wrong one and still log success.
* **Unsafe?** Null is checked (`:167`). Signature is the standard `void (int)` in libgomp, libomp and Intel OMP, so no ABI/signature mismatch. The `void*`→function-pointer cast is POSIX-blessed (technically ISO-C UB; all target toolchains accept it).
* **Thread-safe / legal?** Yes: OpenMP requires `omp_set_num_threads` to be called outside a parallel region (it is), and it mutates the calling thread’s ICV; libgomp additionally writes `gomp_global_icv` when called from a thread with no team. Our flow has no concurrent calls (startup thread, then the build pthread), so no data race.
* **Constructor + loader lock:** `dlsym` from an ELF constructor is allowed on glibc (recursive loader lock) and does not deadlock; the OMP runtime’s own DSO is a dependency and is initialized before the bridge ctor. Residual risks are (a) calling into a DSO before its init in a different loader/link layout, (b) `fprintf`/`setenv` in a ctor before stdio/allocator are fully up (works in practice, and the observer’s stderr is a plain fd). The ctor is **not** the “late dlopen” case the comment describes — the `.so` is `DT_NEEDED` and runs before `main` — but a *dynamic* OMP runtime pulled in by `libcuvs_c` may still have initialized earlier in its own constructor, so the `omp_set` hedge is defensible **only if** the DSO identity is verified (MJ-2).

### Q3 — Keep the harness value when `<= budget`, or always override?

* **Keep for 2..budget is right.** An externally imposed budget is a signal (it may be the only protection against starving co-tenants), it keeps candidate and baseline under the same thread regime, and it avoids CFS throttling. The platform analysis infers the harness value is *high* (c48 = no-OMP effect), so the practical branch on the platform is the override anyway.
* **`1` must not be treated as sane.** A single-threaded host side is exactly the 2–3× host-segment slowdown this commit exists to remove (OMP=1 7.90 s vs 16 3.37 s on the team’s own 100k build). Override upward when `cur == 1` (i.e. `cur > 1`), and log it. Nothing in the rules forbids it; the baseline binary does not contain this code.
* **Do not always override.** If the harness sets 8 on a 16 quota, taking 15 would be faster but is a policy fight; keeping 8 is defensible and the measured build is still far better than 128. The only clearly wrong keep is 1.
* **Consistency:** if the code keeps a value, do not apply the `-1` (it doesn’t), but document that the “leave one core” invariant only applies to the override branch.

### Q4 — Compliance with the contest rules

| Rule | Status |
|---|---|
| No CPU binding | **PASS** — only `sched_getaffinity` read (`:90`); no `sched_setaffinity`, `pthread_setaffinity_np`, `OMP_PROC_BIND`, `GOMP_CPU_AFFINITY` added. |
| No path switching between stages | **PASS** — full snapshot in both build and load; C11’s graph-only + rebuild fallback is removed (`ob_vsag_adaptor.cpp:475-528`); the bridge’s load path is the baseline’s (`cuvsCagraSerialize(..., true)` at `seekdb_cuvs_bridge.c:283`). |
| No moving lazy work outside timing | **PASS** — the constructor only reads sysfs/env, sets an env var and does a symbol lookup; GPU build and serialization remain inside the DDL (`ob_vsag_adaptor.cpp:452-500`). |
| No precision change | **PASS** — `reserved = 0`, fp32 ids+vectors persisted (`:475`, `:477-483`); `reserved != 0` is rejected (`:514`); no f16 helpers remain (grep). |
| No recall reduction / hidden hardcoding | **PASS with caveat** — dimension-adaptive profile (gd48/48/8; gd256/256/15) is the C6 profile, previously gate-tested; it is effectively per-dataset but not hidden-data-specific, same posture as C8/C9. |
| No CPU fallback posing as GPU | **PASS** — same GPU path, no new CPU computation. |
| Logging to stderr | **PASS** — acceptable. The bridge already logs errors to stderr (e.g. `:220`, `:284`); the official DDL smoke parses the observer log file, not stderr (`docs/gpu-vector-index-hipvs-cuvs/validation/run_ddl_persistence_smoke.sh:70-74`). Cosmetic only. |

### Q5 — Interaction with the rest of the observer process

* **Env path is process-wide by construction.** The `.so` is `DT_NEEDED`, so the ctor’s `setenv` happens before `main`; the statically linked libgomp in the executable reads `OMP_NUM_THREADS` lazily at its first parallel region, i.e. **after** our setenv. Therefore the value also applies to vsag/other OpenMP consumers in observer, not just cuVS. On a 16–24-core quota this is likely beneficial (it caps vsag too), and the measured query effect of 16 vs 128 threads was only 170.6 vs 173.0 QPS (−1.4%, `SUBMISSION.md:720`); the GPU query path itself is not OpenMP.
* **`omp_set_num_threads` is the narrow instrument.** It affects the calling thread (and, for libgomp, the global ICV when the caller has no team) in the runtime it resolves to; it does not reach the static libgomp (not exported) and may not reach cuVS-internal pool threads created earlier. If it resolves to the wrong runtime it is a silent no-op (MJ-2).
* **C8 vs C12:** C8 was env-only (`overwrite=1`) and produced the measured 4.69 s / 14.52 s. C12 adds adaptive detection + `omp_set` + `-1`. The `omp_set` is not needed to reproduce C8; the adaptive detection is the real change. Gate risk is low: query is GPU, CPU fallback is rare, and the only process-wide effect is a lower OMP count bounded by the 1.4% measurement.
* **Recommendation:** keep env + adaptive detection; make `omp_set` diagnostic-only (log the resolved DSO, then call) or delete it. Do not set `OMP_WAIT_POLICY`/spin settings (none are set today).

### Q6 — Bugs / warnings in the C file

* `_GNU_SOURCE` before all system headers (`:1-4`) — **correct**, exactly what `CPU_ZERO`/`CPU_COUNT`/`sched_getaffinity` need under glibc.
* `sysconf` type — `long` with `%ld` at `:150` — **correct**; the `set` branch omits `online` (`:158`) — cosmetic inconsistency.
* FILE leaks — **none**: every `fopen` has a matching `fclose` on all paths (`:31-32/53`, `:64-76`, `:118-128`).
* Buffer parsing — valid cpuset input is correct (unit-tested); malformed ranges and >4 KiB lines are mishandled (MN-2); `total`/`cores` are `int` (overflow only on absurd input).
* `fprintf(stderr, ...)` — every new line ends in `\n` (`:149`, `:158`, `:169`, `:171`) and format/argument counts match (`%d/%ld/%s`).
* Compile warnings — none expected under the actual `hipcc -O2 -shared` build (`build.sh:23-35`): all locals are used, `fscanf` results are checked, `snprintf` buffer is 16 bytes for an `int`. The only pedantic warning would be the `void*`→function-pointer cast; `-Wpedantic`/`-Werror` are not used. The file is fed to `hipcc` with a `.c` suffix; the new code is valid as both C and C++ (previous revisions built with the same driver).
* `atoi` (`:145`) — partial-string semantics; use `strtol` if strictness matters (MN-5).
* `setenv` (`:157`) — return ignored (fine); MT-Unsafe attribute on glibc but the var exists after the ctor (MN-8).
* `dlsym` needs libdl only on glibc < 2.34; the executable links `-ldl` (`src/oblib/CMakeLists.txt:293`) and the target image is ≥ 2.34 (ROCm 7.2 / GCC 13.3), so no runtime failure; add `-ldl` to `build.sh` for hygiene.

### Q7 — C6 semantics check (confirmed)

* **Adaptor is exactly the C6-era file:** blob `5f557f0f810ac8f438ba9918a6cc925c3532cdeb` at `a7549b023` is identical to `d9a478df5`, `e80d4bf69` (C6) and `4dd8a8b41`. Diff against the frozen baseline contains only the persistent search worker (`ob_vsag_adaptor.cpp:268-325`) and the 4 MB copy chunk (`:488`, `:534`) — no C10/C11 changes.
* **No fastpersist/fp16/graph-only:** no `f16`/`fp16` helpers, `reserved = 0` both write and read (`:475`, `:508`, `:514`), and the fp32 vector payload is always written/read (`:483`, `:528`). `reserved = 1` snapshots are now rejected — intended.
* **Full snapshot:** `cuvsCagraSerialize(index->res, filename, index->idx, true)` at `seekdb_cuvs_bridge.c:283` (`include_dataset = true`, per `_research/raw/cagra_c_api_2510.txt:556-568`); the adaptor writes graph blob + ids + vectors (`:477-483`) and the load hard-fails if the graph cannot be deserialized (`:543-550`) — exactly the baseline behavior, no rebuild fallback.
* **No cached search params:** `cuvsCagraSearchParamsCreate`/`Destroy` per call, `itopk`/`search_width` set per call (`seekdb_cuvs_bridge.c:230-261`); the handle struct has no params field.
* **Consequence (context, not a defect):** C12 is **C8-class**, not C9/C11-class: full fp32 snapshot (the 122 MiB SIFT / 244 MiB hidden vector payload is back), gd48/48/8 on SIFT, gd256/256/15 on hidden. Expect ≈4.7 s SIFT / ≈14.5 s hidden on the 16-CPU-quota instance (C8 measured 4.69/14.52), i.e. slightly slower than C8 if `-1` stays (MJ-4), and clearly slower than C9 (3.98 s, gd32/6) and C11 (3.88/13.43, graph-only + fp16). The build prediction used for the next batch should use C8's numbers, not C9's.

---

## 4. Minimal patch (sketch — not applied)

```c
/* 1) real path discovery (MJ-1): parse /proc/self/cgroup, join with the mount,
      and for v2 walk ancestors taking min(finite cpu.max). */
/* 2) treat 1 as invalid (MJ-3) */
if (cur > 1 && cur <= budget) { ... }
/* 3) in the override branch, match the measured C8 count (MJ-4) */
} else {
  threads = budget;                 /* was: budget - 1 */
  if (threads < 1) { threads = 1; }
  ...
}
/* 4) honest runtime call (MJ-2) */
Dl_info info;
if (dladdr((void *)set_n, &info) != 0) {
  fprintf(stderr, "[v5-c12] omp_set_num_threads(%d) via %s\n", threads, info.dli_fname);
}
/* or drop the block entirely — the constructor's setenv is the proven channel. */
/* 5) apply before cuvsResourcesCreate (MN-4) */
void* seekdb_cuvs_build(...) { ob_c12_apply_threads(); ... cuvsResourcesCreate(...); }
```

---

## 5. Pre-submit verification (read-only; no remote changes made by this review)

1. On the next instance, before the A/B, capture the M2 facts: `cat /proc/self/cgroup`, `cat /sys/fs/cgroup/cpu.max`, `cat /sys/fs/cgroup/cpuset.cpus.effective`, `nproc`, `grep Cpus_allowed_list /proc/self/status`, `ldd /opt/hipvs/lib/libcuvs_c.so | grep -Ei 'gomp|omp'`, `ldd <seekdb> | grep -Ei 'gomp|omp|dl'`.
2. Confirm the new `[v5-c12]` line shows a *plausible* `budget` (16–24, not 64/63) and `src=` is `quota`/`cpuset`, not `affinity`. If it shows 63, MJ-1 is live on the platform.
3. A/B on one instance, same data/session: C9 bridge (16 threads) vs C12 bridge (detected), then `budget` vs `budget-1` for C12 only. Record `serialized ... built=true` markers and Recall (SIFT ≥0.95/0.95, hidden ≥0.90/0.85, drop ≤0.005).
4. Check `dladdr` output: if the resolved DSO is not the runtime hipVS uses, the `omp_set` is a no-op and can be removed.

---

## Appendix — commands used (all local, read-only)

```
git -C ... rev-parse HEAD                      # a7549b023…
git -C ... merge-base --is-ancestor 634888d9b a7549b023   # exit 0
git -C ... diff --stat HEAD~1 HEAD             # 2 files, +175/−142
git -C ... show a7549b023:tools/hipvs_bridge/seekdb_cuvs_bridge.c
git -C ... show a7549b023:src/oblib/lib/vector/ob_vsag_adaptor.cpp
git -C ... rev-parse <commit>:<path>           # blob 5f557f0f8… at C12/C6/d9a478df5/4dd8a8b41
git -C ... diff 634888d9b a7549b023 -- src/oblib/lib/vector/ob_vsag_adaptor.cpp   # worker + 4 MB chunk only
grep -n 'proc/self/cgroup' tools/hipvs_bridge/seekdb_cuvs_bridge.c   # no match
gcc -O1 -Wall -Wextra <standalone cpuset parser> && run edge cases   # outputs in §2.3 MN-2
```
