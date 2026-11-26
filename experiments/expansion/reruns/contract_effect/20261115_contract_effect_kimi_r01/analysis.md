# Kimi 契约效应：分析表

## 每任务 × 每臂

| 任务 | baseline | contract | contract+repair |
|---|---:|---:|---:|
| T1 | 0/5 | 4/5 | 5/5 |
| T3 | 0/5 | 2/5 | 5/5 |
| T4 | 1/5 | 1/5 | 3/5 |
| T6 | 0/5 | 3/5 | 5/5 |

## A0 vs A1（独立重复，Fisher 精确检验；比例差为 contract − baseline）

| 任务 | baseline | contract | 比例差 | 95% CI | Fisher p |
|---|---:|---:|---:|---|---:|
| T1 | 0/5 | 4/5 | +0.800 | [+0.193, +0.964] | 0.04762 |
| T3 | 0/5 | 2/5 | +0.400 | [-0.118, +0.769] | 0.4444 |
| T4 | 1/5 | 1/5 | +0.000 | [-0.455, +0.455] | 1 |
| T6 | 0/5 | 3/5 | +0.600 | [+0.030, +0.882] | 0.1667 |

## 跨任务随机截距 logistic（Gauss–Hermite）

- β(contract) = 2.944，OR = 19，Wald 95% CI [2.12, 170]
- σ_task = 0.000335；separation/bound = False
- 固定效应敏感性：β = 3.105，OR = 22.3，95% CI [8.97, 55.5]

## A1 vs A2（同一产物配对）

- 进入修复：10；修复后通过：8；成功率：0.8
- b (A1 fail → A2 pass) = 8；c (A1 pass → A2 fail) = 0；精确 McNemar p = 0.007812

## 失败项频次（仅失败单元）

### T1

- baseline: alignment×2; free_and_coalesce×2; edge_cases×1

### T3

- baseline: randomized_invariants×5; privilege×4; limit_below_staged_rejected×4; limit_takes_effect×3; capacity_and_errors×1; push_beyond_capacity_enospc×1; failed_push_is_not_partial×1; failed_push_with_room_is_not_partial×1; pop_more_than_staged_copies_staged×1; pop_from_empty_returns_zero×1; denied_limit_keeps_capacity×1
- contract: randomized_invariants×3

### T4

- baseline: cond_signal_wakes_only_one×4; cond_broadcast_wakes_the_rest×4; cond_wakeup_order_is_fifo×4; cond_waiter_owns_lock_on_return×2; condvar_broadcast_and_order×2; randomized_invariants×2; lock_free_after_waiters×2; deadlock_and_join×1; release_without_owner_denied×1; cond_waiter_needs_no_owner_violation×1; join_self_and_unknown_denied×1; basic_mutual_exclusion×1
- contract: join_self_and_unknown_denied×4; deadlock_and_join×3; lock_fifo_handoff_and_no_barging×1; condvar_wait_signal×1; condvar_broadcast_and_order×1; randomized_invariants×1; handoff_is_fifo×1; lock_free_at_end×1; destroy_idle_lock×1; destroyed_handle_invalid×1; handle_is_reusable×1
- contract+repair: deadlock_and_join×2; join_self_and_unknown_denied×2

### T6

- baseline: revocation_cascades×3; rights_are_enforced×2; other_task_handle_is_not_valid_here×2; granted_handle_is_not_usable_by_the_caller×2; revoke_of_an_invalidated_capability_denied×2; revoked_from_capability_survives×1; direct_child_invalidated×1; grandchild_invalidated_transitively×1; other_branch_of_the_same_root_invalidated×1; use_after_revocation_is_einval_not_eperm×1; revoke_without_derivations_is_ok×1; re_grant_after_revocation_ok×1; revoking_own_derived_capability_ok×1; granter_unaffected_by_the_targets_revocation×1; capability_survives_its_own_revocation×1; mid_chain_revoke_keeps_the_middle×1; mid_chain_revoke_invalidates_the_grandchild×1; capability_slot_reused_after_revocation×1; revoked_handle_still_invalid_after_cap_slot_reuse×1; revoked_handle_cannot_be_revoked_again×1
- contract: rights_are_enforced×2; revocation_cascades×2; other_task_handle_is_not_valid_here×2; granted_handle_is_not_usable_by_the_caller×2; revoke_of_an_invalidated_capability_denied×2; grandchild_invalidated_transitively×1

