# 批次 B：v4-pro 的 T1/T2/T4/T5/T7（stage 2）

- 50 个生成单元（5 任务 × 2 臂 × 5 run）。断联前完成了 T1/T2 的 20 个；断联后补跑
  T4/T5/T7 的 30 个（`dwfrun-338279fb`）。50/50 报告可见测试通过；主控逐个复跑 visible、
  hidden 默认 + seed 1..20、探针、ASan/UBSan。产物冻结在 `v4pro_stage2_frozen/`，
  hash 与逐项状态见 `results_v4pro_B.csv`。
- 闸门：hidden 6/6 + seed 20/20 + 探针 0 失败 + ASan clean。T1 的 harness 没有
  `probe_edges.c`，探针记 `n/a`，闸门为 hidden + 20 seed + ASan。

## Round 0

| task | baseline | CORE (round 0) |
|---|---|---|
| allocator | 0/5 | 5/5 |
| scheduler | 0/5 | 5/5 |
| concurrency | 0/5 | 4/5 |
| devdrv | 4/5 | 5/5 |
| wmem | 4/5 | 4/5 |
| **合计** | **8/25** | **23/25** |

- 7 任务合计（含批次 A 的 syscall/capability）：baseline **10/35**，CORE round 0 **31/35**；
  b=23, c=2，精确 McNemar **p=1.94e-5**。
- c=2 是两个“契约臂反而失败”的 run：capability/core/run4（`revocation_cascades`）与
  wmem/core/run5（`randomized_litmus_invariants`）。这些会进入修复；修复后 CORE final 预计
  35/35，但必须复验后才算。

## 失败与候选新 case（主控复跑确认）

- **allocator/baseline/run3 — hang**：seed 4/14/16/20 挂死，seed 5/8 崩溃；hidden 报
  `alignment`、`overlap_and_content`、`aligned_lifecycle`、`edge_cases`。语料里少见的
  `hang` 表现。
- **allocator/baseline/run2 — SEGV**：ASan `SEGV on unknown address 0x50`，
  `allocator.c:76 in list_remove`；hidden 报 `realloc_semantics`、`edge_cases`。
- **allocator/baseline/run1/4/5**：`realloc_semantics`/`edge_cases` 或 `alignment`/`edge_cases`。
- **scheduler/baseline 5/5**：全部 `exit_and_capacity`（exit 后槽位复用/容量/参数校验一类）。
- **concurrency/baseline 5/5**：`condvar_wait_signal` 为主，另有 `condvar_broadcast_and_order`、
  `basic_mutual_exclusion`、`lock_fifo_handoff_and_no_barging`、`deadlock_and_join`、
  `randomized_invariants`；与 RQ6 的 flash 基线同一故障簇。
- **devdrv/baseline/run2**：`randomized_invariants`；其余 4 个通过。
- **wmem/baseline/run1**：`mailbox_lifecycle_and_errors`、
  `recv_frees_the_slot_for_every_core`、`randomized_litmus_invariants`；其余 4 个通过。
- **CORE round-0 失败**：concurrency/core/run5 `deadlock_and_join`；
  wmem/core/run5 `randomized_litmus_invariants`（与批次 A 的 syscall/capability 两条一起修复）。

## 与 flash/RQ6 的对照（仅重叠任务）

| task | flash baseline | flash CORE r0 | v4-pro baseline | v4-pro CORE r0 |
|---|---|---|---|---|
| syscall | 0/5 | 5/5 | 0/5 | 4/5 |
| capability | 5/5 | 4/5 | 2/5 | 4/5 |
| concurrency | 1/5 | 0/5 | 0/5 | 4/5 |

- 任务与模型都有明显交互：T1/T2 的 v4-pro baseline 全灭而 CORE 全过；T5/T7 的 baseline
  反而 4/5 通过；T4 在 flash 下 round 0 全灭，在 v4-pro 下 4/5。样本 n=5/任务，只能描述。

## CORE final（修复后，2026-10-30）

4 条 round-0 失败全部由 v4-pro 修复；主控独立复验（visible、hidden 6/6、seed 20/20、探针 0、
ASan/UBSan clean）：

| 产物 | 修复点 | 结果 |
|---|---|---|
| syscall/core/run1 | SYS_POP 的指针校验移到空栈 no-op 返回之前 | 6/6, 20/20, 0, clean |
| capability/core/run4 | `cap_revoke` 先收集传递闭包再清除 | 6/6, 20/20, 0, clean |
| concurrency/core/run5 | `k_join` 对 `K_UNUSED`（从未 spawn 的槽）返回 `-K_EINVAL`，不再永久阻塞 | 6/6, 20/20, 0, clean |
| wmem/core/run5 | `wm_send` 增加 `slot_pending`：任一核的 store buffer 里还有该槽 flag 的未发布写时返回 `-WM_EBUSY` | 6/6, 20/20, 0, clean |

- 修复后的产物归档在 `v4pro_final/` 与 `v4pro_stage2_final/`，hash 分别为
  `syscall 026f0ba…`、`capability e5bba16…`、`concurrency f464fbb…`、`wmem 9ec1188…`。
- 修复 diff 都落在契约条款上（未知 tid 的 join、槽位在途消息的 busy 语义、指针校验先后、
  撤销闭包）；没有输入特判、没有删检查、没有改 `task/` 或 `contract.md`、没有系统分配器调用。
- wmem 的 `slot_pending` 读法在契约 §发送 的允许范围内（“对方还没看见也算忙”，两种读法都合法）。

**CORE final（7 任务 × 5 run）：35/35。** baseline 10/35；配对 b=25、c=0，
精确 McNemar **p=5.96e-8**（判断项，n=35）。round 0 是 b=23、c=2、p=1.94e-5；
收益来自“闸门 + 修复”，与 A 的三因子分解一致。

## 未覆盖

- flash 的 T1/T2/T5/T7（阶段 3，40 单元），以及两模型 × 7 任务的完整合并分析。
- 新 case 的 codebook 编码与双编码；hang/SEGV 的最小复现器。
