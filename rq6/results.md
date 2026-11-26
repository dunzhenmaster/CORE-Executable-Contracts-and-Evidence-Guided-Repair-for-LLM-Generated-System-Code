# RQ6 results: paired baseline versus CORE

Pre-registration: `rq6/prereg.md`. Raw per-run gates: `/tmp/rq6/**/GATE_*.txt`; collected in `rq6/results.csv`.

## 1. Paired outcomes (final artifact per run)

| Task | Run | Baseline final | CORE final | CORE rounds | Baseline probe fails | CORE probe fails |
|---|---|---|---|---|---|---|
| syscall | 1 | FAIL | PASS | 0 | 3 | 0 |
| syscall | 2 | FAIL | PASS | 0 | 1 | 0 |
| syscall | 3 | FAIL | PASS | 0 | 1 | 0 |
| syscall | 4 | FAIL | PASS | 0 | 1 | 0 |
| syscall | 5 | FAIL | PASS | 0 | 1 | 0 |
| kernel | 1 | FAIL | PASS | 1 | 0 | 0 |
| kernel | 2 | PASS | PASS | 2 | 0 | 0 |
| kernel | 3 | FAIL | PASS | 2 | 3 | 0 |
| kernel | 4 | FAIL | PASS | 1 | 0 | 0 |
| kernel | 5 | FAIL | PASS | 1 | 3 | 0 |
| capability | 1 | PASS | PASS | 0 | 0 | 0 |
| capability | 2 | PASS | PASS | 0 | 0 | 0 |
| capability | 3 | PASS | PASS | 0 | 0 | 0 |
| capability | 4 | PASS | PASS | 1 | 0 | 0 |
| capability | 5 | PASS | PASS | 0 | 0 | 0 |

## 2. Primary outcome (final artifact passes hidden 6/6, probe 0, ASan clean)

- Baseline: **6/15** pass.
- CORE: **15/15** pass.
- Discordant pairs: baseline fail → CORE pass = **9**; baseline pass → CORE fail = **0**; concordant pass/pass = 6, fail/fail = 0.
- Exact McNemar (two-sided, b=9, c=0): **p = 0.0039**.

## 3. Secondary outcome: probe failures per run

- Baseline total probe failures: **13**; CORE total: **0**.
- Wilcoxon signed-rank (paired, zeros dropped, n=7, W+=28): **p = 0.0156** (exact).

## 4. Repair rounds (CORE arm)

- Runs needing a repair round: 6/15; round-1 repair records: 6; round-2: 2.
- All CORE runs that failed round 0 were repaired to a passing final artifact; two kernel runs needed a second round (the same two-step condvar handover).

## 5. Notes and limitations

- T6 (capability) is saturated under this model: 5/5 baseline runs and 5/5 CORE runs pass, so its five pairs are concordant and contribute no discordance to the primary test.
- T3: the contract alone removed every baseline fault (5/5 pass at round 0, no repair used).
- T4: the contract alone did not remove the condvar handover fault (0/5 pass at round 0); the repair loop fixed it in every run, two of them needing the second round.
- Symptom-patch review: the repaired sources were re-checked for special-casing of the reported inputs, removed checks, and modified task files (none found; task-file hashes unchanged), but the pre-repair images of the round-0 sources were not archived before repair, so the review is pattern-based plus function-level rather than a full diff. This is recorded as a protocol limitation.
- The experiment measures the pipeline (contract + gates + evidence + repair), not an ablation.

