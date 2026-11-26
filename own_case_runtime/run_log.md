# T13 runtime run log

## 1. 标定（2026-10-31）

- 参考：visible PASS、hidden 6/6、探针 28/28、ASan/UBSan clean。
- 5 个变体全部通过可见测试，且各被目标隐藏测试抓住（见 `CALIBRATION.md`）。

## 2. 生成批次（5 个独立基线，deepseek-flash，薄 prompt）

隔离目录 `/tmp/vm_gen/runN/task/`（SPEC + vm.h + test_visible），产物归档
`runs/runN/vm.c`。5/5 可见通过。

### 2.1 主控复验（2026-10-31，干净重建）

编译布局：`task/vm.h` + `runs/runN/vm.c` + `harness/test_hidden.c` /
`harness/probe_edges.c`，hidden/探针各加 10 s 超时。曾有一轮 run5 报 TIMEOUT，复验
定位为陈旧二进制/布局问题；在干净目录重建后 run5 全过，以下为最终矩阵。

| run | visible | hidden | 探针 | ASan/UBSan | 结论 |
|---|---|---|---|---|---|
| 1 | PASS | 2/6（4 fail） | 2/28 fail | 无诊断 | P049 候选 |
| 2 | PASS | 2/6（4 fail） | 2/28 fail | 无诊断 | 同 P049 |
| 3 | PASS | 2/6（4 fail） | 2/28 fail | 无诊断 | 同 P049 |
| 4 | PASS | 4/6（2 fail） | 2/28 fail | 无诊断 | halt pc/steps 记账（第二形态） |
| 5 | PASS | 6/6 | 28/28 | clean | 干净（不计 case） |

run1–3 的 4 个失败完全同型：`memory_and_bounds: mem fault metadata`、
`control_flow: jmp out`、`bad_code: badop metadata`、`result_metadata: trap fields`；
探针 `mem_fault_pc`、`bad_op_meta`。run4 为 `arithmetic_and_halt: metadata`、
`result_metadata: halt pc`；探针 `halt_steps`、`halt_pc`。run4 不计入 P049，保留作
“同一记账层、失败点在成功 halt”的第二形态。

### 2.2 判读

共同机制：**trap 路径的 `res->steps` 少计出错指令**。run1–3 在 `ld`/`st` 内存越界、
`jmp` 目标越界、坏 opcode 的 handler 里直接 `return`，绕过了循环尾部的 `steps++`；
契约要求 trap 的 steps 包含出错指令。`res->pc`、`res->code`、寄存器快照和 trap 前
副作用都正确，成功路径（含 halt）也正确，所以可见测试看不到。run4 是相邻形态：
成功 halt 的 pc/steps 记账错误。

## 3. 编码

- 可复现 TERF 按 codebook v1.6 编码；不可复现的不编码。
- P049：run1，双编码（deepseek-flash 独立、deepseek-v4-pro 独立），主控裁决后并入
  `own_case_allocator/cases.csv`。证据见 `P049_dossier.md`。
