# MiniMax-M3.1-Flash 契约效应：分析表

## 每任务 × 每臂

| 任务 | baseline | contract | contract+repair |
|---|---:|---:|---:|
| T1 | 0/5 | 5/5 | 5/5 |
| T3 | 0/5 | 5/5 | 5/5 |
| T4 | 0/5 | 3/5 | 4/5 |
| T6 | 4/5 | 3/5 | 5/5 |

## A0 vs A1（独立重复，Fisher 精确检验；比例差为 contract − baseline）

| 任务 | baseline | contract | 比例差 | 95% CI | Fisher p |
|---|---:|---:|---:|---|---:|
| T1 | 0/5 | 5/5 | +1.000 | [+0.386, +1.000] | 0.007937 |
| T3 | 0/5 | 5/5 | +1.000 | [+0.386, +1.000] | 0.007937 |
| T4 | 0/5 | 3/5 | +0.600 | [+0.030, +0.882] | 0.1667 |
| T6 | 4/5 | 3/5 | -0.200 | [-0.604, +0.310] | 1 |

## 跨任务随机截距 logistic（Gauss–Hermite）

- β(contract) = 2.880，OR = 17.8，Wald 95% CI [3.2, 99.3]
- σ_task = 0.608；separation/bound = False
- 固定效应敏感性：β = 3.351，OR = 28.5，95% CI [8.78, 92.8]

## A1 vs A2（同一产物配对）

- 进入修复：4；修复后通过：3；成功率：0.75
- b (A1 fail → A2 pass) = 3；c (A1 pass → A2 fail) = 0；精确 McNemar p = 0.25

## 失败项频次（仅失败单元）

### T1

- baseline: edge_cases×5; alignment×2

### T3

- baseline: limit_below_staged_rejected×5; privilege×4; randomized_invariants×4

### T4

- baseline: condvar_wait_signal×5; randomized_invariants×4; condvar_broadcast_and_order×2; cond_signal_wakes_only_one×2; cond_broadcast_wakes_the_rest×2; cond_wakeup_order_is_fifo×2; cond_waiter_owns_lock_on_return×1; lock_free_after_waiters×1
- contract: deadlock_and_join×2; join_self_and_unknown_denied×2; randomized_invariants×1
- contract+repair: randomized_invariants×1

### T6

- baseline: basic_ownership_and_io×1; revocation_cascades×1; blob_create_bad_task_denied×1; blob_create_zero_size_denied×1; blob_create_oversize_denied×1; blob_create_with_full_cap_table_denied×1; grandchild_invalidated_transitively×1
- contract: destroy_invalidates_handles×1; destroyed_handles_other_task_still_invalid_after_reuse×1; destroyed_handle_cannot_be_granted_after_reuse×1

