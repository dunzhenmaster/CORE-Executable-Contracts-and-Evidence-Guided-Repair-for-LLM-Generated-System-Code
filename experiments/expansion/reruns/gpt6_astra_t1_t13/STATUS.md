# GPT-6 Astra T1-T13 rerun status

Date: 2026-11-14. Planned: T1-T13, five independent generations each, matching the T14 panel's model and reasoning setting (gpt-6-astra / max). Each generation agent was isolated to task/SPEC.md, the task header, and task/test_visible.c. Hidden tests and probes were run afterward by the controller against archived source.

| Task | Generated | Visible | Hidden | Probe | ASan/UBSan |
|---|---:|---|---|---|---|
| T1 allocator | 1/5 | pass | pass | no probe_edges.c in harness | no diagnostic |
| T2 scheduler | 1/5 | pass | fail: exit_and_capacity | fail: slot_reuse_after_exit | no diagnostic |
| T3 syscall | 1/5 | pass | fail: privilege, randomized_invariants | fail: limit_below_staged_rejected | no diagnostic |
| T4 concurrency | 1/5 | pass | fail: randomized_invariants | no probe failure observed | no diagnostic |
| T5 devdrv | 1/5 | pass | pass | no probe failure observed | no diagnostic |
| T6 capability | 1/5 | pass | pass | no probe failure observed | no diagnostic |
| T7 wmem | 1/5 | pass | pass | no probe failure observed | no diagnostic |
| T8-T13 | 0/5 each | pending | pending | pending | pending |

All seven generated source files are in units/<task>/replicate-01 and controller verification output is in verification/<task>/replicate-01. T8-T10 agents hit the GPT usage limit before producing source; these are infrastructure failures and are excluded from all experimental denominators. No claim is made yet about the final 13-task panel.
