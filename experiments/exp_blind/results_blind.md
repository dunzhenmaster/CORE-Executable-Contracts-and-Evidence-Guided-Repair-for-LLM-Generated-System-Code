# 盲写普通测试器的结果

两个测试器由全新上下文的 agent 只凭 `contract.md` + 头文件 + `SPEC.md` 写出，未见过隐藏套件、产物、变体或任何故障描述。源码 hash：`t4/blind_test.c 6e5e84ae…`、`t6/blind_test.c aa403729…`。

## T6（capability）：干净的正结果

| 实现 | 总检查 | 失败 |
|---|---|---|
| ref | 16 | 无 |
| run1 | 16 | 无 |
| run2 | 16 | 无 |
| run3 | 16 | 无 |
| run4 | 16 | permanence_after_destroy, random_model_2 |
| run5 | 16 | 无 |

run4（P039）的失败检查：`permanence_after_destroy`（iteration 0: old granted handle still reports size 1）; `random_model_2`（random: a dead handle reports size 15）。

seed 1..10 上 run4 的失败检查集合：
- seed 1: permanence_after_destroy
- seed 2: permanence_after_destroy
- seed 3: permanence_after_destroy
- seed 4: permanence_after_destroy, random_model_2
- seed 5: permanence_after_destroy, random_model_2
- seed 6: permanence_after_destroy
- seed 7: permanence_after_destroy
- seed 8: permanence_after_destroy
- seed 9: permanence_after_destroy
- seed 10: permanence_after_destroy

参考实现与 4 个干净产物全过；run4 在 `permanence_after_destroy` 和随机模型场景上稳定失败。**结论：盲写测试器在不认识 P039 的情况下检出了它**，B 的 oracle 泄漏威胁对 T6 基本解除。

## T4（kernel）：参考实现自身有 bug，且契约文本有歧义

| 实现 | 失败检查 |
|---|---|
| ref | join_exited_immediate, broadcast_first_owns, broadcast_first_ready, broadcast_fifo_order, signal_waiter_ready, signal_waiter_retried |
| fixed1 | join_exited_immediate, signal_waiter_ready, signal_waiter_retried |
| fixed2 | join_exited_immediate, signal_waiter_ready, signal_waiter_retried |
| fixed3 | join_exited_immediate, signal_waiter_ready, signal_waiter_retried |
| fixed4 | join_exited_immediate, signal_waiter_ready, signal_waiter_retried |
| fixed5 | join_exited_immediate, signal_waiter_ready, signal_waiter_retried |
| r0_1 | join_exited_immediate, lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy |
| r0_2 | join_exited_immediate, lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy |
| r0_3 | join_exited_immediate |
| r0_4 | join_exited_immediate, lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy |
| r0_5 | join_exited_immediate, lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy |

- 5 个 repaired 产物都失败的检查（契约文本/实现惯例不一致，不是产物故障）：join_exited_immediate, signal_waiter_ready, signal_waiter_retried。
- 只有参考实现失败、repaired 产物都通过的检查（参考实现的 bug）：broadcast_fifo_order, broadcast_first_owns, broadcast_first_ready。
- 5 个 repaired 产物通过、round-0 产物失败的检查（§14 步进上下文措辞不明确，先记为差异，需裁决）：
  - r0_1: lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy
  - r0_2: lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy
  - r0_3: （无）
  - r0_4: lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy
  - r0_5: lock_destroy_free_ok, lock_slot_reuse, lock_slot_reuse_is_fresh, cond_destroy_free_ok, cond_slot_reuse, cond_unused_no_waiter, cond_wait_error_no_waiter, cond_destroy_busy, cond_destroy_empty_ok, cond_fifo_two_waiters_busy

minimal reproducer for the reference bug: `t4/bcast_repro.c` / `.out`：free-lock broadcast 后 owner 依次是 2,0,1，而契约 §6.10/§6.11 要求 FIFO（0,1,2）。隐藏套件的 broadcast 场景在 signaller 持有锁时进行，覆盖不到 free-lock 分支。

## 解读与限制

1. T6 是干净的正结果：盲测器只读契约就写出了“销毁/撤销后旧句柄永久不可用”的检查，并在 run4 上稳定检出 P039。B 的检出不依赖“测试者知道故障”。
2. T4 不能用来支持“盲测器能检出 CORE 的 handoff 故障”：它的 signal/broadcast 检查与两处契约文本歧义纠缠（§6.10 说 signal 后“转 READY”，所有实现和隐藏套件都用 BLOCKED；§14 的步进上下文措辞与 create/destroy/join 的实际约定不一致）。因此 round-0 上那些destroy/slot-reuse 差异只能记为“待裁决差异”，不能算已确认的产物故障。
3. T4 反而产出了两个更硬的发现：(a) **参考实现有 free-lock broadcast 的 FIFO 违规**，隐藏套件和 41 项探针都没覆盖；(b) 契约文本需要修订，否则盲写测试器无法产出稳定 oracle。
4. 样本量：T4/T6 各一个盲写 agent；结果按案例报告，不外推“盲写测试器平均能检出多少”。
5. 隔离仍是指令级的：盲写 agent 被禁止读取工作目录之外的文件，但没有文件系统权限隔离。

