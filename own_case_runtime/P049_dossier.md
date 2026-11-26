# P049 coding dossier — runtime VM baseline artifact

## Artifact

- Suite: `own_case_runtime/` (T13, tiny bytecode VM)
- Generation: deepseek-flash, baseline arm (thin prompt: `task/SPEC.md` + `task/vm.h` + `task/test_visible.c` only), run 1 of 5. The baseline agent works in the isolated task directory, compiles and runs the visible test, and may iterate until it passes; the same protocol was used for T8–T12 (all their baseline cases are `iterative_agent`).
- Artifact: `own_case_runtime/runs/run1/vm.c` (isolated generation dir `/tmp/vm_gen/run1/task/vm.c`)
- Date: 2026-10-31

## Visible / hidden outcome

- Visible test: PASS (`VISIBLE TESTS PASSED`)
- Hidden suite (`harness/test_hidden.c`): 2/6 tests fail
  - `memory_and_bounds: mem fault metadata`
  - `control_flow: jmp out`
  - `bad_code: badop metadata`
  - `result_metadata: trap fields`
  - (`arithmetic_and_halt`, `step_budget` pass)
- Probe suite (`harness/probe_edges.c`, 28 checks): 2 fail
  - `mem_fault_pc`
  - `bad_op_meta`
- ASan/UBSan build of the hidden suite: no sanitizer diagnostic; same 4 logical failures.
- Reference implementation: hidden 6/6, probes 28/28. Five single-point variants all pass visible and are caught by hidden tests, so the suite discriminates.

## Contract text available to the generator (visible)

`task/SPEC.md` (excerpt):

> Registers are `r0`..`r7` (the rd/rs bytes); registers start at 0. `pc` is a byte
> offset. A normal instruction advances pc by 4. `halt` also counts as one step.
>
> `vm_run` returns 0 on halt, or a negative `-VM_E*` trap code; `res->code` holds
> the positive code, `res->pc`/`res->steps`/`res->regs` are always filled.

The visible test exercises only successful programs: `li`, arithmetic, a store/load,
an in-range branch, and halt; it checks final registers, memory byte, return code,
`pc`, and `steps` on success. It never inspects `res` after a trap.

## Contract text in the hidden harness (`harness/requirements.md`, not visible to the generator)

> 4. 循环顶部先检查步数预算：`steps >= max_steps` → `-VM_ESTEP`（pc 指向下一条未执行指令，
>    steps 为已执行数）；`max_steps == 0` 立即 ESTEP（pc=0, steps=0）。
> 5. 取指要求 `pc + 4 <= len`，否则 `-VM_EFAULT`（pc 指向取指失败的指令，steps 未增加）。
> 6. opcode 必须是 1..10，否则 `-VM_EBADOP`（steps 加 1）。
> ...
> 12. trap 时：`res->code` 为正的 VM_E*，`res->pc` 指向出错的指令，`res->steps` 包含出错的指令，
>     `res->regs` 是 trap 时刻的快照；trap 之前已产生的寄存器/内存副作用保留。

## Observed behavior of run1

Relevant code, `runs/run1/vm.c`:

```c
/* fetch trap: contract says steps must NOT increase here */
if (pc > len || len - pc < 4) {
    vm_fill(res, VM_EFAULT, pc, steps, regs);
    return -VM_EFAULT;
}
...
case 7: /* st rd, [imm] */
    ...
    if ((size_t)imm >= mem_len) {
        vm_fill(res, VM_EFAULT, pc, steps, regs);   /* steps not incremented */
        return -VM_EFAULT;
    }
...
case 9: /* jmp imm */
    if (target < 0 || (uint64_t)target + 4u > (uint64_t)len) {
        vm_fill(res, VM_EFAULT, pc, steps, regs);   /* steps not incremented */
        return -VM_EFAULT;
    }
...
case 10: /* halt */
    steps++;
    vm_fill(res, VM_OK, pc + 4, steps, regs);
    return 0;

default:
    vm_fill(res, VM_EBADOP, pc, steps, regs);       /* steps not incremented */
    return -VM_EBADOP;
}
steps++;                                            /* only reached on non-trap ops */
```

So on every trap raised inside an opcode handler (`ld`/`st` memory fault, branch target
out of range, bad opcode), `res->steps` is one less than the contract requires: the
faulting instruction is not counted. `res->pc` is the faulting instruction (correct),
`res->regs` is the pre-trap snapshot (correct), and trap-side memory/register effects
before the fault are retained. The fetch-failure path (`pc + 4 > len`) intentionally
does not increment steps and is correct there. Successful halt counts and reports
`pc + 4`.

Example: code = `[7,0,0,0xFF]` (st r0, [255]), `mem_len = 0`, `max_steps = 4`.
Contract: return `-VM_EFAULT`, `res.code = VM_EFAULT`, `res.pc = 0`, `res.steps = 1`.
run1: same code/pc, `res.steps = 0`.

The hidden tests and probes compare `res.steps` against the contract on these trap
paths. `visible_test` cannot see the defect because it has no trap case and does not
read `res` on failure.

## What is NOT the defect

- No crash, no out-of-bounds host access, no sanitizer diagnostic.
- Error codes, `res->code`, `res->pc`, register snapshots, and trap-side effects are
  correct.
- Successful executions are correct (halt steps and pc included).
- `step_budget`, `max_steps == 0`, and infinite-loop termination pass hidden and probes.

## Coding task

Act as an independent coder. Do not read any existing `cases.csv` row, any prior coding
of this artifact, or other coders' answers. Use only this dossier and `codebook.md`
(allowable values; rules R1–R16 are summarized in `paper_draft_v0.3_three_rqs.md`
Table 1, lines 190–210). Assign exactly one primary value for each field (a `;`-joined
union is allowed only where the codebook permits multiple values and the evidence
requires it):

`system_domain, generation_mode, tests_passed, runtime_manifestation,
trigger_condition, technical_mechanism, generation_root_cause,
test_escape_reason, detection_method, repair_type, confidence, terf_fit`

Also give:
- `first_divergence_point`: file:line plus the behavior, one or two sentences.
- `reproducer`: the shortest hidden test / probe that shows it.
- `rationale`: 3–6 sentences, citing rules R1–R16 where a boundary choice is made.

Return JSON only, with those keys plus `rationale`.
