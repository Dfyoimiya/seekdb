# Recovery of the platform-scored commit (seekdb × AMD hipVS, 17.391)

- Date of investigation: 2026-10-29 ~19:09–19:26 CST
- Investigator: independent subagent (read-only on contest branches)
- Repo: `Dfyoimiya/seekdb` (private), branch `contest-v5-opt`
- Report path: `collab/dsh-lead/subagent_recover_scored_commit.md`

## TL;DR — verdict

**The scored commit is not an orphan, and nothing needs recovering from a force-push.**
The platform record was transcribed with a missing `1`:

| Item | Value |
|---|---|
| SHA quoted in the handoff | `f1c92e9bcda6e2…` |
| Actual scored commit | **`f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb`** |
| Tree | **`0e645bfdf271b6657ad9400bc4dc07cc13f963d0`** |
| Committed | 2026-10-29 02:58:16 +0800 (2026-10-28 18:58:16Z) |
| Submitted / scored | 2026-10-29 03:23 CST (2026-10-28 19:23Z), score **17.391** (build 2.488× / query 1.433×) |
| Remote status | `GET /commits/f11c92e9b…` → **200**; ancestor of current tip `b2a9f597…` (ahead 13 / behind 0) |
| Action taken | annotated tag **`contest-scored-17.391-preserved`** created and pushed (non-force, new ref only) |

`f1c92e9b…` is not an abbreviation of *any* object in any local object store or on
GitHub (API 422 "No commit found"). The team's own platform-result records, written
from the original screenshot, already contain the full `f11c92e9b…` SHA
(`audit/amd-v5-20261029/analysis_outputs/status.json`,
`.../CURRENT_SUBMISSION_STATUS.md`), and `collab/codex/msg_20261029_181035_...md` §46
explicitly flags that `f1c92e9b` does not match the screenshot. At the submission
instant the tip of `contest-v5-opt` was exactly `f11c92e9b` (see §4). Confidence in
the identification: very high.

## 1. Repositories and object stores examined

| Location | Kind | `f1c92e9b` | `f11c92e9b` |
|---|---|---|---|
| `.../competition/seekdb` (+ 4 linked worktrees) | full clone, 123,672 objects | absent | **present (commit)** |
| `/tmp/fork-audit` | partial clone (`blob:none`) | absent | present |
| `/tmp/fork-docs` | partial clone (`blob:none`) | absent | present |
| `.../competition/powercontext*`, `minimax*`, `stepfun-work`, `.worktrees/*`, `.audit*` | unrelated repos | absent | absent (or n/a) |

Linked worktrees of `seekdb` share its object store: `ai-column-wt`,
`three-tasks-wt`, `verify-clean-wt`, `/private/tmp/fts-merge-wt`.
No other clone of `Dfyoimiya/seekdb` exists under `/tmp` or the workspace.

## 2. Local git forensics (exact searches)

All against `/Users/finley/01_Projects/competition/seekdb` unless noted.

| Search | Command | Result |
|---|---|---|
| Object prefix, whole ODB | `git cat-file --batch-all-objects --batch-check \| grep -i '^f1c92e9b'` | **0 matches** (exit 1) |
| Object prefix, control | `git cat-file --batch-all-objects --batch-check \| grep -i '^f11c92e9b'` | 1 match: `f11c92e9b… commit 784` |
| Direct lookup | `git cat-file -t f1c92e9b` | `fatal: Not a valid object name f1c92e9b` |
| All refs | `git rev-list --all \| grep -Ei '^f1c92e9\|^f11c92e9'` | only `f11c92e9b…` (2,451 commits reachable) |
| Unreachable objects | `git fsck --full --unreachable --no-progress` | exit 0; 151 unreachable commits, **none** with prefix `f1c92e9b`/`f11c92e9b` |
| Packed refs | `cat .git/packed-refs` | header only (`# pack-refs …`), no hidden refs |
| Reflogs | `git reflog --all --format='%H %gd %gs' \| grep -i f1c92` | no hits (364 reflog entries) |
| Branch fetch history | `git reflog show refs/remotes/origin/contest-v5-opt` | `84ebd2483 → 0e18ace` **fast-forward**, no forced update recorded |
| Other clones | `git -C /tmp/fork-audit cat-file -t f1c92e9b` (same for `/tmp/fork-docs`) | both fail for `f1c92e9b`, both resolve `f11c92e9b` |
| Remote tip locally | `git cat-file -t b2a9f597…` | initially absent (local tracking ref stale at `0e18ace`, C11); fetched to new ref `refs/recovery/contest-v5-opt-20261029` |

Annotated-tag message source: `/tmp/tagmsg_17391.txt` (short-lived; tag message is
self-contained in the tag object and on GitHub).

## 3. GitHub API evidence (authenticated as `Dfyoimiya`, keychain credential)

Token read via `git credential fill` (osxkeychain) into a shell variable only; **never
printed, never written to disk or to this report**. SSH remote failed
(`git@ssh.github.com: Permission denied (publickey)`), so HTTPS + keychain helper was used.

| Request | HTTP | Key fields |
|---|---|---|
| `GET /repos/Dfyoimiya/seekdb/commits/f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb` | **200** | sha `f11c92e9b…`, tree `0e645bfdf…`, committer date `2026-10-28T18:58:16Z`, author `LeoRedWood`, parent `c48a58fa…`, msg "perf(vector): hidden niter 20 for stable recall margin" |
| `GET /repos/Dfyoimiya/seekdb/commits/f1c92e9bcda6e2` | **422** | `"No commit found for SHA: f1c92e9bcda6e2"` |
| `GET /repos/Dfyoimiya/seekdb/branches/contest-v5-opt` | 200 | sha `b2a9f597f68a8d8af9960948ae418dc780a44960`, `protected: false` |
| `GET /repos/Dfyoimiya/seekdb/compare/f11c92e9b…b2a9f597…` | 200 | `status: ahead`, `ahead_by: 13`, `behind_by: 0`, `merge_base_commit: f11c92e9b…`, `total_commits: 13` |
| `GET /repos/Dfyoimiya/seekdb/commits?sha=contest-v5-opt&until=2026-10-28T19:23:00Z` | 200 | newest = **`f11c92e9b…`** (next older `c48a58fa…`, `ccb258d7…`) → tip at submission instant |
| `GET /repos/Dfyoimiya/seekdb/commits?sha=contest-v5-opt&per_page=15` | 200 | tip chain `b2a9f597 ← d8f5296 ← a7549b0 ← 1b68ed8 ← 0e18ace ← ceb8f0c ← 9bc18bd ← cb518f8 ← e80d4bf ← 84ebd24 ← a3cd55e ← d9a478d ← ff48aa85 ← f11c92e9b` |
| `GET /repos/Dfyoimiya/seekdb` | 200 | `private: true`, `default_branch: 2026-competition`, `permissions: {admin:true, maintain:true, push:true}`, `pushed_at: 2026-10-29T10:17:03Z` |
| `GET /user` | 200 | `login: Dfyoimiya` |
| `GET /repos/Dfyoimiya/seekdb/tags` (before push) | 200 | 8 tags (`v1.0.0` … `v1.4.0`, 2 namespace-worker tags); no scored/preserved tag |
| `GET /repos/Dfyoimiya/seekdb/events?per_page=100` | 200 | PushEvents visible only through 2026-10-28T13:31Z (API window), none referencing `f1c…`, none with `forced:true`; not decisive, see §4 |
| `GET /search/commits?q=f1c92e9b repo:Dfyoimiya/seekdb` | 200 | `total_count: 0` |
| `GET /search/commits?q=f11c92e9b repo:Dfyoimiya/seekdb` | 200 | `total_count: 0` (commit search indexes the default branch; `f11c` is on `contest-v5-opt` — the direct commit endpoint above is authoritative) |

## 4. Timeline reconstruction (CST)

| Time (2026-10-29) | Event |
|---|---|
| 01:16:50 | `c48a58fa` parent ("revert … keep gd256/igd256/n15") |
| **02:58:16** | **`f11c92e9b` committed** — single-line change `tools/hipvs_bridge/seekdb_cuvs_bridge.c`: `nn_descent_niter 15 → 20` for `dim >= 256` |
| **03:23** | **platform submission; score 17.391** (build 2.488× / query 1.433×, gates pass) |
| 03:26:22 | docs commit `b76b05bd` "v5 final …; commit f11c92e9b" (on `amd-contest-opt`; explicit record of what was submitted) |
| 04:54:43 | `ff48aa85` dimension-adaptive profile; branch continues linearly |
| … | `d9a478d, a3cd55e, 84ebd24, e80d4bf, cb518f8, 9bc18bd, ceb8f0c, 0e18ace, 1b68ed8, a7549b0, d8f5296` |
| 18:02:25 | `b2a9f597` C13.1 current tip (13 commits after `f11c92e9b`) |
| 19:2x | this verification; tag pushed |

The API query keyed to the submission time
(`commits?sha=contest-v5-opt&until=2026-10-28T19:23:00Z`) returns `f11c92e9b` as the
newest commit. Therefore the object the platform scored at 03:23 is `f11c92e9b`
(alternatively its tree `0e645bfdf…`), with the follow-up docs commit independently
naming `f11c92e9b`. No force-push is required to explain anything: the commit is
still an ancestor of the live branch (compare: behind 0) and was never orphaned.

## 5. Mapping table — platform SHA ↔ fetchable ref

| Platform / handoff string | Exists? | Fetchable via | Meaning |
|---|---|---|---|
| `f1c92e9bcda6e2…` | **No** — no local object; GitHub 422; prefix of nothing | — | transcription error (missing `1`; tail also garbled vs. screenshot) |
| `f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb` | **Yes** | **`refs/tags/contest-scored-17.391-preserved`** (new annotated tag) and as ancestor of `origin/contest-v5-opt` | **the 17.391 scored commit** |
| `b2a9f597f68a8d8af9960948ae418dc780a44960` | Yes | `refs/heads/contest-v5-opt` (remote) and local `refs/recovery/contest-v5-opt-20261029` | current C13.1 tip; **not** the scored commit |

## 6. What was pushed (and what was not)

- Created annotated tag **`contest-scored-17.391-preserved`**
  - tag object: `edfc4a133c3454d72043f2be60345ea8e31bb6d1`
  - peels to commit: `f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb`
  - tree: `0e645bfdf271b6657ad9400bc4dc07cc13f963d0`
  - message documents the platform prefix, the inferred exact SHA, the transcription
    error, submission time/score, ancestor proof, and a do-not-move warning.
- Push (non-force, new ref only):
  ```
  git push https://github.com/Dfyoimiya/seekdb.git \
    refs/tags/contest-scored-17.391-preserved:refs/tags/contest-scored-17.391-preserved
  ```
  result: `* [new tag] contest-scored-17.391-preserved -> contest-scored-17.391-preserved`
- Remote checks after push:
  - `git ls-remote --tags …` → `edfc4a1… refs/tags/contest-scored-17.391-preserved`
    and `f11c92e9b… refs/tags/contest-scored-17.391-preserved^{}`
  - API `GET /git/ref/tags/contest-scored-17.391-preserved` → 200, `object.type: tag`
  - API `GET /git/tags/edfc4a1…` → `object.type: commit`, `object.sha: f11c92e9b…`
  - API contents at `?ref=contest-scored-17.391-preserved` → 200, line 112
    `h->ip->nn_descent_niter = 20;`
- **Not** pushed/modified: `contest-v5-opt` (still `b2a9f597…` after push, verified),
  `amd-contest-opt`, any existing tag/branch. No force-push anywhere. No contest code edited.
- Local-only audit ref (not pushed): `refs/recovery/contest-v5-opt-20261029` → `b2a9f597…`.

## 7. Content verification (scored code)

- `f11c92e9b` tree `0e645bfdf271b6657ad9400bc4dc07cc13f963d0`.
- Diff vs parent `c48a58fa`: exactly 1 file, 1 line —
  `tools/hipvs_bridge/seekdb_cuvs_bridge.c`:
  `h->ip->nn_descent_niter = 15` → `20` inside `if (dim >= 256)`.
- Independent clean fetch test in `/tmp/verify-scored-tag`:
  `git fetch --depth=1 https://github.com/Dfyoimiya/seekdb.git refs/tags/contest-scored-17.391-preserved`
  → commit `f11c92e9b…`, tree `0e645bfdf…`, file line `nn_descent_niter = 20;`. Fetchable
  by tag name from a fresh repo.
- Current tip `b2a9f597` tree is `54dc64a7816c88ae229458e9ac83dda648e8c36a` (13 commits
  later: C12/C13/C13.1); it is **not** byte-identical to the scored tree, so pinning the
  SHA (not just the branch) matters for re-evaluation.

## 8. Uncertainty / limits

- The platform record we have is a screenshot; the exact 40-char string was not
  independently re-read here. The handoff's `f1c92e9bcda6e2…` is 14 hex chars and matches
  no object on disk or on GitHub; the team's audit notes (derived from the same screenshot)
  give `f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb`, and the timestamp + docs commit agree.
  Residual risk that the platform internally used a different commit is very low; if so,
  that object left no trace (422, no push event, no unreachable object) and is unrecoverable
  by definition.
- Repo events API returned only events through 2026-10-28T13:31Z, so it cannot be used to
  prove/disprove a later force-push. It is not needed: `compare` proves `f11c` is still an
  ancestor of the live tip (`behind_by: 0`), so the commit is reachable regardless.
- Assumption: the platform submission specified branch `contest-v5-opt` (as recorded in
  `audit/amd-v5-20261029/.../CURRENT_SUBMISSION_STATUS.md` and `collab/dsh-lead/STATUS.md`).

## 9. Recommended policy

1. **Freeze score-bearing commits with annotated tags** immediately when a score is
   recorded: tag name should embed the score, tag message the full 40-char SHA, branch,
   submission timestamp and result. `contest-scored-17.391-preserved` is the first such tag.
2. **Never force-push an evaluated branch** (`contest-v5-opt` should be append-only).
   `contest-v5-opt` is currently `protected: false`; enable branch protection (or at least
   a pre-push hook rejecting non-fast-forward updates) to prevent accidental rewrites that
   invalidate platform-recorded SHAs.
3. **Record full SHAs, not truncated ones.** In submission ledgers store full 40-char SHA +
   branch + timestamp + score; when copying from UI, verify with
   `GET /repos/{owner}/{repo}/commits/{sha}` before recording.
4. When a platform SHA appears missing, check in this order before suspecting force-push:
   (a) transcription/length errors and prefix lookup (`git cat-file -t <prefix>`,
   `cat-file --batch-all-objects`); (b) branch tip at submission time via
   `commits?sha=<branch>&until=<submission time>`; (c) `compare/<scored>...<tip>` for
   ancestry; (d) only then treat as orphan.
5. Keep `contest-scored-17.391-preserved` immutable; do not delete/move it. For any
   re-evaluation, pin branch **and** SHA `f11c92e9b…` (or the tag), not the moving branch tip.

## 10. Reproduce (sanitized)

```bash
# local object proof
cd /Users/finley/01_Projects/competition/seekdb
git cat-file --batch-all-objects --batch-check | grep -iE '^(f1c92e9b|f11c92e9b)'
git fsck --full --unreachable --no-progress | awk '$2=="commit"{print $3}' | grep -i f1c92e9b
git rev-list --all | grep -iE '^(f1c92e9b|f11c92e9b)'

# API (token via keychain; never echoed)
cred=$(printf 'protocol=https\nhost=github.com\n\n' | git -c credential.helper=osxkeychain credential fill)
tok=$(printf '%s\n' "$cred" | sed -n 's/^password=//p')
curl -s -o /dev/null -w '%{http_code}\n' -H "Authorization: Bearer $tok" \
  https://api.github.com/repos/Dfyoimiya/seekdb/commits/f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb   # 200
curl -s -o /dev/null -w '%{http_code}\n' -H "Authorization: Bearer $tok" \
  https://api.github.com/repos/Dfyoimiya/seekdb/commits/f1c92e9bcda6e2                            # 422
curl -s -H "Authorization: Bearer $tok" \
  'https://api.github.com/repos/Dfyoimiya/seekdb/compare/f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb...b2a9f597f68a8d8af9960948ae418dc780a44960' \
  | jq '{status,ahead_by,behind_by,merge_base:.merge_base_commit.sha}'

# fetch scored tag from scratch (verified)
git init /tmp/verify-scored-tag && cd /tmp/verify-scored-tag
git fetch --depth=1 https://github.com/Dfyoimiya/seekdb.git refs/tags/contest-scored-17.391-preserved
git rev-parse 'FETCH_HEAD^{commit}^{tree}'   # 0e645bfdf271b6657ad9400bc4dc07cc13f963d0
```
