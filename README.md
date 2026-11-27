# CORE — Executable Contracts and Evidence-Guided Repair for LLM-Generated System Code

**English** | [简体中文](README_zh.md)

> LLM-generated system code — allocators, schedulers, kernels, drivers, file systems — routinely **passes every visible test and is still wrong**. This repository is the research artifact behind **CORE**: a study of those faults, a taxonomy for classifying them, and a contract-first pipeline that catches and repairs them.

**Status:** research in progress, paper in preparation. Every number below is recomputed from files in this repository — none is quoted from memory.

---

## 1. The problem

Coding agents are very good at making a test suite go green. On system-level tasks, a green suite is a *weak* signal: it exercises legal inputs, one interleaving, one configuration. The defects that matter live in the space the visible suite never enters — error paths, capacity edges, identity reuse, weak-memory visibility, recovery from a corrupt tail.

We name the failure precisely:

**TERF — Test-Escaping Runtime Fault.** A case that satisfies all four:

1. the code was generated (or actively modified) by an LLM or a coding agent;
2. it passed at least one development or test gate;
3. it fails at runtime;
4. the gate it passed was unable to detect that failure.

The object of study is the **escape**, not just the bug. That is why every case in this repository ships with the gate that missed it *and* the gate that caught it.

---

## 2. What CORE is

`CORE` = **C**ontract · **O**bservable construction · **R**untime evidence · **E**volution.

Four principles, applied in a fixed order:

> Contract before code. Evidence before trust. Small observable slice before complete system. Failure knowledge before next generation.

```
thin prompt + weak visible tests
        │
        ├─ A0  baseline       → generate
        └─ A1  + contract.md  → generate        ← the only variable
                 │
                 ▼
   independent gates (the implementer never sees them)
   visible → hidden suite → per-rule probes → ASan/UBSan → 20 seeds
                 │ fails
                 ▼
   EVIDENCE.md   failing check · observed vs expected · seed · reproducer
                 │
                 ▼
   A2  fresh-context repair agent (implementation changes only)
                 │
                 └──► re-run every gate ──► final artifact
```

Two design choices make this a *measurement* rather than a tool:

- **The contract is the only thing that varies** between the baseline and CORE arms.
- **Gates are re-run by the experiment driver.** A model's self-report is never accepted as a result.

---

## 3. Headline results

### 3.1 An executable contract is associated with large gains — on six independent models

4 task families × 5 independent contexts per cell. `A0` = thin prompt only. `A1` = same task plus `contract.md`. `A2` = evidence-guided repair of the A1 failures. *Full-gate pass* means hidden suite **+** per-rule probes **+** sanitizers **+** seed sweep, all clean.

| Model (one model per batch; exploratory) | A0 baseline | A1 contract | A2 + repair | Fisher p (A0→A1) |
|---|---:|---:|---:|---:|
| Doubao-seed-evolving | 3/20 | **20/20** | 20/20† | 2.6e-8 |
| GPT-6.1-sol | 12/20 | **20/20** | 20/20† | 0.0033 |
| GLM-5.3-flash | 3/20 | 17/20 | 19/20 | 1.9e-5 |
| MiniMax-M3.1-Flash | 4/20 | 16/20 | 19/20 | 3.6e-4 |
| Qwen4-Max | 6/20 | 14/20 | 19/20 | 0.026 |
| Kimi-K2.8-preview | 1/20 | 10/20 | 18/20 | 0.0033 |

`† A1 already passed 20/20, so no repair units were dispatched — A2 equals A1 here. That is a saturation artifact, not evidence for the repairer.`

`n = 5` per cell. All six new batches have a significant *pooled* A0→A1 Fisher test **without multiplicity correction**; per-task tests are much weaker (e.g. GLM's T1 p=0.17, Qwen's T1 p=0.44). We therefore report the **direction**, not a per-model significance claim, and we do not extrapolate to a model family. Two DeepSeek panels ran the same protocol earlier (legacy, 2 repair rounds allowed): v4-pro 2/20 → 17/20 → 20/20; flash 6/20 → 12/20 → 20/20 with pooled p=0.11 (not significant).

Counterexamples are kept deliberately, because they are the honest edge of the claim:

- MiniMax: the contract arm was **worse** than baseline on T6 (4/5 → 3/5).
- DeepSeek-flash: two negative cells — T4 1/5 → 0/5 and T6 5/5 → 4/5.
- Qwen: T1 2/5 and T4 2/5 under contract, i.e. a contract does not rescue a model that won't follow it.

Contract-first is **not** a monotone per-task gain, and it is not a universal one.

### 3.2 The contract also helps during *repair*, on frozen artifacts

Same failing artifacts, two repair arms, one round each:

| Repair model | No contract | With contract | Paired McNemar |
|---|---:|---:|---|
| deepseek-flash | 10/32 | **25/32** | b=15, c=0, p=1e-4 |
| GPT-6.1-sol | 19/32 | **27/32** | b=8, c=0, p=0.0078 |

### 3.3 Full generation matrix: 2 models × 7 task families × 5 contexts = 140 units

| | v4-pro baseline | v4-pro CORE r0 | v4-pro final | flash baseline | flash CORE r0 | flash final |
|---|---:|---:|---:|---:|---:|---:|
| 7 task families | **10/35** | **31/35** | **35/35** | **15/35** | **27/35** | **35/35** |

Round 0 vs baseline — v4-pro: b=23, c=2 (p=1.9e-5); flash: b=14, c=2 (p=0.0042). CORE final reaches 35/35 for both models.

### 3.4 Paired ablation: which component actually does the work?

15 paired baseline/CORE runs, pre-registered in [`rq6/prereg.md`](rq6/prereg.md):

| Arm | Final-gate pass |
|---|---:|
| Thin prompt (baseline) | 6/15 |
| + contract only | 9/15 — p=0.45, **not significant**, task-dependent |
| + contract + evidence-guided repair | **15/15** — p=0.031 |

Probe failures went **13 → 0** (exact Wilcoxon p=0.0156). Crucially, finer detectors add **localization, not detection**: whenever the hidden suite passes, the seed sweep, probes, and sanitizers pass too. That is a negative result for detector novelty, and it is reported as one in [`experiments/exp_a`](experiments/exp_a).

### 3.5 Cross-domain finding: models can spot "reject" but not "which error code"

In three independently designed domains — bootloader (T8), hardware controller (T11), compiler (T12) — **15 of 15 baseline artifacts** wrote the rejection branch, validated the condition correctly, and then returned the *wrong* error code (capacity overflow → `EINVAL` instead of `ENOSPC`, and so on). The visible suite only walks legal paths, so this entire class is invisible to it. This is a statement about contract quality, not three isolated bugs — see [`CROSS_DOMAIN_FINDINGS.md`](experiments/expansion/CROSS_DOMAIN_FINDINGS.md).

---

## 4. Repository layout

```
own_case_*/              15 self-built task suites (T1–T14 + one thin-contract control)
  task/                    the thin prompt: SPEC.md + header + weak visible test
  harness/                 the strong oracle: hidden suite, per-rule probes, run_*.sh
  reference/               calibrated correct implementation
  variants/                ≥4 single-point-broken variants, each caught by its target test
  runs/                    archived generated artifacts
  CALIBRATION.md           evidence that the harness catches each intended fault class
  run_log.md               per-batch narration, negative results included

experiments/             ablations, blind-test studies, cross-model reruns
  exp_a/                   contract / detector / repair factorization
  exp_b/                   conventional strong stateful testers vs CORE obligations
  exp_c/                   repair reliability against a sealed, pre-registered audit
  exp_blind/               fresh-agent test writers (oracle-leak control)
  expansion/               pre-registered 140-unit matrix, reruns, batch reports

rq6/                     the pre-registered paired baseline-vs-CORE experiment
codebook_v1.1.md         TERF coding manual (v1.6 rules R1–R16)
evidence_table_*.csv     literature corpus: 79 coded records → 45 terf_fit=yes
own_case_allocator/cases.csv   first-hand corpus: 39 TERF cases across 11 domains
```

Every claim above has a CSV or a `REPORT.md` behind it. Batches distorted by a contract gap or a protocol deviation are archived and explicitly marked **not counted** (`runs_convention_gap/`, `runs_protocol_deviation/`).

---

## 5. Reproduce it in under a minute

Requires `gcc` and `bash` only. No build system, no dependencies, no network.

```bash
git clone https://github.com/dunzhenmaster/CORE-Executable-Contracts-and-Evidence-Guided-Repair-for-LLM-Generated-System-Code
cd CORE-Executable-Contracts-and-Evidence-Guided-Repair-for-LLM-Generated-System-Code/own_case_bootloader/harness

# 1. the correct implementation must pass every hidden check
./run_hidden.sh ../reference/boot.c            # → ALL HIDDEN TESTS PASSED

# 2. a one-line-broken variant must be caught
./run_hidden.sh ../variants/filesz_gt_memsz.c # → 1 HIDDEN TEST(S) FAILED
```

Every suite exposes the same three entry points — `run_hidden.sh <impl.c> [seeds…]`, `probe_edges.c` (one check per contract rule), and `run_asan.sh <impl.c>`. This is the exact protocol the experiment driver uses, so any reported number can be re-derived locally.

---

## 6. Corpus and method

- **First-hand corpus:** 39 TERF cases, all from a single model (`deepseek-flash`), spanning 11 of 12 targeted OS domains. The corpus is single-model **by design**: an earlier 50-case table mixed three models, so it was *rebuilt by re-running gates and re-coding*, not relabelled. The old table is archived, not deleted — see [`DSFLASH_REBUILD_20261124.md`](DSFLASH_REBUILD_20261124.md).- **Literature corpus:** 79 coded records from 56 sources; 45 records are `terf_fit=yes`, drawn from 23 of those sources. Two snowballing rounds (42 seeds → 1,993 candidates), full-text checked.
- **Coding:** a written codebook (16 boundary rules) applied to every case on four orthogonal axes — runtime manifestation, technical mechanism, generation root cause, test-escape reason — plus repair type and detection method. Coder disagreements are adjudicated with a per-field decision log, never silently averaged.
- **Fairness discipline:** a case is encoded only if an independent main-driver rerun reproduces it; contract wording is revised rather than allowed to produce coin-flip failures; batches distorted by a contract gap are voided.

---

## 7. Limitations, stated plainly

- Per-cell `n = 5`. The cross-model claim is directional; only one batch is individually significant.
- `device_driver` (T5) produced **zero** first-hand cases on `deepseek-flash`. A pre-registered negative result, so the corpus covers **11/12** domains, not 12/12.
- The repair-reliability arm ran on the *old* allocator artifacts and has not been re-run against the rebuilt corpus.
- Human double-coding agrees strongly on categorical fields (`terf_fit` κ=1.0) but weakly on mechanism (κ=0.27) and root cause (κ=0.05). The final table is an **adjudicated hybrid**, not pure human coding; both raw coder tables are preserved so the disagreement stays auditable.
- Isolation of the model under test is prompt-enforced, not a sandbox.

---

## 8. Where to go next

| If you want… | Read |
|---|---|
| the fault taxonomy and coding rules | [codebook_v1.1.md](codebook_v1.1.md) · [evidence_table_schema.md](evidence_table_schema.md) |
| the task contracts as data (YAML) | [contracts/README.md](contracts/README.md) · `contracts/yaml/` |
| the pipeline design | [harness_design.md](harness_design.md) |
| the strongest single result | [rq6/results.md](rq6/results.md) · [MATRIX.md](experiments/expansion/MATRIX.md) |
| a cross-model replication report | [experiments/expansion/reruns/](experiments/expansion/reruns/) |
| the current corpus and what changed | [DSFLASH_REBUILD_20261124.md](DSFLASH_REBUILD_20261124.md) · [corpus_gap_report.md](corpus_gap_report.md) |
| the literature review | [vibe_coding_os_runtime_failures_review_zh.md](vibe_coding_os_runtime_failures_review_zh.md) |
| full Chinese file index and handoff | [README_zh.md](README_zh.md) · [HANDOFF.md](HANDOFF.md) |

## Citation

Paper in preparation. Until it exists, cite the artifact by URL:

```bibtex
@misc{core_terf_artifact,
  title        = {CORE: Executable Contracts and Evidence-Guided Repair for
                  LLM-Generated System Code},
  author       = {{dunzhenmaster}},
  year         = {2026},
  howpublished = {\url{https://github.com/dunzhenmaster/CORE-Executable-Contracts-and-Evidence-Guided-Repair-for-LLM-Generated-System-Code}}
}
```

## License

Not declared yet — please contact the repository owner before redistributing.
