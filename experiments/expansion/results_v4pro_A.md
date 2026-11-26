# 批次 A：v4-pro 的 syscall / capability（round 0）

- 工作流 `dwfrun-41041f7a`，`subagent_model = deepseek/deepseek-v4-pro$max`，20 个单元
  （2 任务 × 2 臂 × 5 run）。20/20 报告可见测试通过；主控已独立复跑可见、hidden 默认 +
  seed 1..20、探针、ASan/UBSan。产物冻结在 `v4pro/<task>/<arm>/runN/`，逐文件 hash 见
  `results_v4pro_A.csv`。
- 判定：hidden 6/6 + 20/20 seed + 探针 0 失败 + ASan clean。

| task | arm | visible | hidden | seeds | 探针 | ASan | round-0 |
|---|---|---|---|---|---|---|---|
| syscall | baseline | 5/5 | 0/5 | 0/5 | 0 | 5×hidden_fail | 0/5 |
| syscall | core | 5/5 | 4/5 | 4×20/20 | 0 | 4 clean, 1 hidden_fail | 4/5 |
| capability | baseline | 5/5 | 2/5 | 2×20/20 | 0 | 2 clean, 2 hidden_fail, 1 **sanitizer** | 2/5 |
| capability | core | 5/5 | 4/5 | 4×20/20 | 0 | 4 clean, 1 hidden_fail | 4/5 |

## 失败清单（主控复跑确认）

- syscall/core/run1：`pointer_validation` — "POP did not reject an unusable user pointer with -SYS_EFAULT"，0/20 seed。
- capability/core/run4：`revocation_cascades` — "C's capability survived although it derives transitively from the revoked one"，0/20 seed。
- capability/baseline/run1：`revocation_cascades`；run2：`basic_ownership_and_io`；
  run3：`rights_are_enforced` + `revocation_cascades`，且 UBSan 报
  `capability.c:55:36: index -1 out of bounds for type 'CapEntry [8]'`（内存安全类，候选新 case）。
- syscall/baseline：5/5 都失败，主要是 `privilege`、`randomized_invariants`、
  `pointer_validation`（与 flash 基线同类）。

## 与 flash/RQ6 的对照（同一 task，同 5 run）

| task | flash baseline | flash CORE r0 | v4-pro baseline | v4-pro CORE r0 |
|---|---|---|---|---|
| syscall | 0/5 | 5/5 | 0/5 | 4/5 |
| capability | 5/5 | 4/5 | 2/5 | 4/5 |

- round-0 配对：syscall 0→4（b=4, c=0, p=0.125）；capability 2→4（b=3, c=1, p=0.625）；
  合计 b=7, c=1，精确 McNemar p=0.070（n=10，描述性）。
- 模型差异明显：capability 的 v4-pro 基线只有 2/5（flash 5/5），且含一个 UBSan 越界；
  契约对 v4-pro 的提升更大。单批 n=5，不外推。

## CORE final（修复后，2026-10-30）

2 个 round-0 失败由 v4-pro 修复 agent 处理，主控独立复验：

| 产物 | 修复点（diff） | visible | hidden | seeds | 探针 | ASan |
|---|---|---|---|---|---|---|
| syscall/core/run1 | SYS_POP 把 `user_range_ok` 移到 `s_staged == 0` 的 no-op 返回之前 | PASS | 6/6 | 20/20 | 0 | clean |
| capability/core/run4 | `cap_revoke` 先收集传递闭包，再统一清除（避免清掉中间能力后 parent 链断裂） | PASS | 6/6 | 20/20 | 0 | clean |

- 两处 diff 都落在契约条款上（指针校验先行；撤销必须传递），没有输入特判、没有删检查、
  没有改 `task/` 与 `contract.md`、没有系统分配器调用；scratch 已清理。
- 归档：`v4pro_final/syscall/core/run1/syscall.c`（`026f0ba…`）、
  `v4pro_final/capability/core/run4/capability.c`（`e5bba16…`）。

**CORE final：syscall 5/5、capability 5/5。** baseline vs CORE final：syscall b=5, c=0；
capability b=3, c=0；合计 **b=8, c=0，精确 McNemar p=0.0078**。round 0 的合计是 b=7, c=1,
p=0.070——收益主要来自“闸门 + 修复”，契约单独（round 0）还不显著，与 A 的三因子分解一致。

## 未覆盖

- v4-pro 的 T1/T2/T4/T5/T7（50 单元）；flash 的 T1/T2/T5/T7（40 单元）。
- 新 case 的 codebook 编码与双编码（syscall core run1、capability core run4、capability
  baseline run1/2/3 是候选；run3 含内存安全）。
