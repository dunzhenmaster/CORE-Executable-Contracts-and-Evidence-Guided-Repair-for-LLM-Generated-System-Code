# 契约有效性实验：汇总（GLM 5.3 flash）

单模型复现；不能外推到模型家族。A0/A1 为独立上下文（每格 5 个），A2 只修 A1 隐藏闸门失败。

## 每任务 × 臂 PASS 数（n=5）

| task | A0 baseline | A1 contract | A2 contract+repair |
|---|---|---|---|
| allocator | 0/5 | 3/5 | 5/5 |
| syscall | 0/5 | 5/5 | 5/5 |
| concurrency | 0/5 | 4/5 | 4/5 |
| capability | 3/5 | 5/5 | 5/5 |
| **合计** | **3/20** | **17/20** | **19/20** |

## A0 vs A1（独立重复）

| task | A0 | A1 | risk diff | Fisher p | OR (Haldane) |
|---|---|---|---|---|---|
| allocator | 0/5 | 3/5 | +0.60 | 0.1667 | 15.40 |
| syscall | 0/5 | 5/5 | +1.00 | 0.007937 | 121.00 |
| concurrency | 0/5 | 4/5 | +0.80 | 0.04762 | 33.00 |
| capability | 3/5 | 5/5 | +0.40 | 0.4444 | 7.86 |

合并（描述性）：A0 3/20 vs A1 17/20，Fisher p=1.939e-05，OR=32.11。

随机截距 logistic：β_arm=5.378（SE 2.063），OR=216.67（95% CI 3.80–12349.02），任务随机截距 SD=1.31；n=40，4 个任务组。 该估计接近分离，区间极宽，只作方向性参考。

固定效应敏感性：完全分离，OR 不可解释，未报告（naive SE，忽略聚类）。

## A1 vs A2（同一产物修复前后）

- 进入修复：3 个；修复后通过：2 个。
- McNemar：b(A1 fail→A2 pass)=2，c(A1 pass→A2 fail)=0，exact p=0.5。

## 失败族（单元计数）

- baseline: `hidden:randomized_invariants`×6, `hidden:edge_cases`×5, `hidden:privilege`×5, `probe:limit_below_staged_rejected`×5, `hidden:condvar_wait_signal`×5, `hidden:condvar_broadcast_and_order`×3, `hidden:alignment`×2, `hidden:pointer_validation`×2, `probe:pop_ptr_null_rejected`×2, `probe:pop_range_must_be_fully_valid`×2, `probe:cond_signal_wakes_only_one`×2, `probe:cond_broadcast_wakes_the_rest`×2, `probe:cond_wakeup_order_is_fifo`×2, `probe:lock_free_after_waiters`×1, `hidden:basic_mutual_exclusion`×1
- contract: `hidden:alignment`×1, `hidden:condvar_broadcast_and_order`×1, `hidden:randomized_invariants`×1, `probe:cond_signal_wakes_only_one`×1, `probe:cond_broadcast_wakes_the_rest`×1, `probe:cond_wakeup_order_is_fifo`×1, `probe:lock_free_after_waiters`×1
- contract+repair: `hidden:randomized_invariants`×1

## 限制

- 单模型；每格 n=5；Fisher 与 McNemar 为 exact，mixed model 只有 4 个任务组，方差估计不稳定。
- 多重比较未校正，所有 p 值标注为探索性。
- A2 是“契约臂 + 修复”的流水线，不是随机化臂；修复成功率需与 A1 配对解读。
- 契约与隐藏套件由既有工作验证；本批未重新做契约公平性审计。
