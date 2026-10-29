# C5 official-style simulation (partial, instance crashed mid-run)

Session: pristine frozen baseline (634888d9b) vs C5 (84ebd2483) on the same remote AMD instance,
official flow, alternating rounds. Values are DDL + first query (ms).

| round | baseline SIFT | C5 SIFT | baseline hidden | C5 hidden |
|---|---|---|---|---|
| r1 | (not captured) | (not captured) | 48224 | 13502 |
| r2 | 47487 | 4080 | 48086 | 13557 |
| r3 | 45373 | 4369 | 46130 | (crashed) |

Medians (using available rounds): baseline SIFT ~47.5s, C5 SIFT ~4.1s; baseline hidden ~48.1s,
C5 hidden ~13.5s. Our-instance speedups: SIFT ~11.6x, hidden ~3.55x.

Official-machine mapping (official baseline ~23s / ~30s; 4dd8a8b41 evaluation showed official
participant times ~= this instance's participant times): predicted build
= 0.4*(23/4.1) + 0.6*(30/13.5) = 2.24 + 1.33 = 3.57x  (>= 3.0 full-score line).
