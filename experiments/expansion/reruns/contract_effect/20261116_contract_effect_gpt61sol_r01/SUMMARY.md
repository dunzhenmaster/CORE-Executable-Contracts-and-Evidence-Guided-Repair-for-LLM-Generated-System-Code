# 契约有效性实验：汇总（单一模型面板 gpt-6.1-sol$enabled，40 单元）

全部 40 个单元均由 openai/gpt-6.1-sol$enabled 生成；2026-11-17 把早期复用的 3 个
gpt-6-astra 单元（T1 baseline r1、T1 contract r1、T3 baseline r1）用同一模型、同一
提示词/输入重新生成并覆写，原 astra 产物归档于 archive_astra_replaced_20261117/。
A0/A1 为独立上下文（每格 5 个）；A2 只修 A1 隐藏闸门失败（本批 A1 20/20，无修复单元）。

## 每任务 × 臂 PASS 数（n=5）

| task | A0 baseline | A1 contract | A2 contract+repair |
|---|---|---|---|
| allocator | 4/5 | 5/5 | 5/5 |
| syscall | 0/5 | 5/5 | 5/5 |
| concurrency | 3/5 | 5/5 | 5/5 |
| capability | 5/5 | 5/5 | 5/5 |
| **合计** | **12/20** | **20/20** | **20/20** |

## A0 vs A1（独立重复）

| task | A0 | A1 | risk diff | Fisher p | OR (Haldane) |
|---|---|---|---|---|---|
| allocator | 4/5 | 5/5 | +0.20 | 1 | 3.67 |
| syscall | 0/5 | 5/5 | +1.00 | 0.007937 | 121.00 |
| concurrency | 3/5 | 5/5 | +0.40 | 0.4444 | 7.86 |
| capability | 5/5 | 5/5 | +0.00 | 1 | 1.00 |

合并（描述性）：A0 12/20 vs A1 20/20，Fisher p=0.003276，OR=inf。

随机截距 logistic：β_arm=161.071（SE 0.000），OR=完全分离，不具解释性（95% CI 完全分离），任务随机截距 SD=1.80；n=40，4 个任务组。 该估计接近分离，区间极宽，只作方向性参考。

固定效应敏感性：完全分离，OR 不可解释，未报告（naive SE，忽略聚类）。

## A1 vs A2（同一产物修复前后）

- 进入修复：0 个；修复后通过：0 个。
- McNemar：b(A1 fail→A2 pass)=0，c(A1 pass→A2 fail)=0，exact p=1。

## 失败族（单元计数）

- baseline: `hidden:randomized_invariants`×7, `hidden:privilege`×5, `probe:limit_below_staged_rejected`×5, `hidden:alignment`×1, `hidden:condvar_broadcast_and_order`×1, `probe:cond_signal_wakes_only_one`×1, `probe:cond_broadcast_wakes_the_rest`×1, `probe:cond_wakeup_order_is_fifo`×1, `probe:cond_waiter_owns_lock_on_return`×1
- contract: 无
- contract+repair: 无

## 限制

- 单模型；每格 n=5；Fisher 与 McNemar 为 exact，mixed model 只有 4 个任务组，方差估计不稳定。
- 多重比较未校正，所有 p 值标注为探索性。
- A2 是“契约臂 + 修复”的流水线，不是随机化臂；修复成功率需与 A1 配对解读。
- 契约与隐藏套件由既有工作验证；本批未重新做契约公平性审计。
