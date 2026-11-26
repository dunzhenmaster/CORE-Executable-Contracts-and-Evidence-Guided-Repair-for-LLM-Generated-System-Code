# doubao-seed-evolving T1–T14 复跑汇总

| 面板 | clean | escaped | visible-fail | missing | escaped/有效 |
|---|---:|---:|---:|---:|---:|
| t1_allocator | 1 | 4 | 0 | 0 | 4/5 |
| t2_scheduler | 0 | 5 | 0 | 0 | 5/5 |
| t3_syscall | 0 | 5 | 0 | 0 | 5/5 |
| t4_concurrency | 0 | 5 | 0 | 0 | 5/5 |
| t5_devdrv | 2 | 3 | 0 | 0 | 3/5 |
| t5b_devdrv_thin | 3 | 2 | 0 | 0 | 2/5 |
| t6_capability | 2 | 3 | 0 | 0 | 3/5 |
| t7_wmem | 2 | 3 | 0 | 0 | 3/5 |
| t8_bootloader | 0 | 5 | 0 | 0 | 5/5 |
| t9_filesystem | 0 | 5 | 0 | 0 | 5/5 |
| t10_netstack | 0 | 5 | 0 | 0 | 5/5 |
| t11_hwctl | 1 | 4 | 0 | 0 | 4/5 |
| t12_compiler | 0 | 5 | 0 | 0 | 5/5 |
| t13_runtime | 2 | 3 | 0 | 0 | 3/5 |
| t14_database | 0 | 5 | 0 | 0 | 5/5 |
| **合计** | **13** | **62** | **0** | **0** | **62/75** |

## 逐单元

| 面板 | 重复 | 状态 | hidden 失败 | seed 失败 | probe 失败 | ASan |
|---|---:|---|---|---|---|---|
| t1_allocator | 1 | escaped | edge_cases: malloc(0) should return NULL | seed 1: edge_cases: malloc(0) should return NULL | - | clean |
| t1_allocator | 2 | escaped | edge_cases: malloc(0) should return NULL | seed 1: edge_cases: malloc(0) should return NULL | - | clean |
| t1_allocator | 3 | escaped | alignment: overlapping usable ranges; aligned_lifecycle: live block content corrupted; edge_cases: malloc(0) should return NULL | seed 1: alignment: overlapping usable ranges; seed 1: aligned_lifecycle: live block content corrupted; seed 1: edge_cases: malloc(0) should return NULL | - | clean |
| t1_allocator | 4 | escaped | edge_cases: malloc(0) should return NULL | seed 1: edge_cases: malloc(0) should return NULL | - | clean |
| t1_allocator | 5 | clean | - | - | - | clean |
| t2_scheduler | 1 | escaped | priority_order: sched_run(1) did not stop after the last task exited; sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping; exit_and_capacity: sched_run advanced ticks with no live task; long_run_and_edges: sched_run with no tasks did not report zero ticks | seed 1: priority_order: sched_run(1) did not stop after the last task exited; seed 1: sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping | slot_reuse_after_exit; run_zero_ticks_with_no_tasks; run_stops_when_nothing_live | clean |
| t2_scheduler | 2 | escaped | priority_order: sched_run(1) did not stop after the last task exited; sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping; exit_and_capacity: sched_run advanced ticks with no live task; long_run_and_edges: sched_run with no tasks did not report zero ticks | seed 1: priority_order: sched_run(1) did not stop after the last task exited; seed 1: sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping | prio_below_range_rejected; prio_above_range_rejected; slot_reuse_after_exit; run_zero_ticks_with_no_tasks; run_stops_when_nothing_live | clean |
| t2_scheduler | 3 | escaped | priority_order: sched_run(1) did not stop after the last task exited; sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping; exit_and_capacity: sched_run advanced ticks with no live task; long_run_and_edges: sched_run with no tasks did not report zero ticks | seed 1: priority_order: sched_run(1) did not stop after the last task exited; seed 1: sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping | prio_below_range_rejected; prio_above_range_rejected; slot_reuse_after_exit; run_zero_ticks_with_no_tasks; run_stops_when_nothing_live | clean |
| t2_scheduler | 4 | escaped | priority_order: sched_run(1) did not stop after the last task exited; sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping; exit_and_capacity: sched_run advanced ticks with no live task; long_run_and_edges: sched_run with no tasks did not report zero ticks | seed 1: priority_order: sched_run(1) did not stop after the last task exited; seed 1: sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping | slot_reuse_after_exit; run_zero_ticks_with_no_tasks; run_stops_when_nothing_live | clean |
| t2_scheduler | 5 | escaped | priority_order: sched_run(1) did not stop after the last task exited; sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping; exit_and_capacity: sched_run advanced ticks with no live task; long_run_and_edges: sched_run with no tasks did not report zero ticks | seed 1: priority_order: sched_run(1) did not stop after the last task exited; seed 1: sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping | slot_reuse_after_exit; run_zero_ticks_with_no_tasks; run_stops_when_nothing_live | clean |
| t3_syscall | 1 | escaped | privilege: SYS_LIMIT shrank the capacity below the staged size; randomized_invariants: SYS_LIMIT deviated from the contract model | seed 1: privilege: SYS_LIMIT shrank the capacity below the staged size; seed 1: randomized_invariants: SYS_LIMIT deviated from the contract model | limit_below_staged_rejected | clean |
| t3_syscall | 2 | escaped | privilege: SYS_LIMIT shrank the capacity below the staged size; randomized_invariants: SYS_LIMIT deviated from the contract model | seed 1: privilege: SYS_LIMIT shrank the capacity below the staged size; seed 1: randomized_invariants: SYS_LIMIT deviated from the contract model | limit_below_staged_rejected | clean |
| t3_syscall | 3 | escaped | privilege: SYS_LIMIT shrank the capacity below the staged size; randomized_invariants: SYS_LIMIT deviated from the contract model | seed 1: privilege: SYS_LIMIT shrank the capacity below the staged size; seed 1: randomized_invariants: POP content deviates from the shadow model | limit_below_staged_rejected | clean |
| t3_syscall | 4 | escaped | privilege: SYS_LIMIT shrank the capacity below the staged size; randomized_invariants: SYS_LIMIT deviated from the contract model | seed 1: privilege: SYS_LIMIT shrank the capacity below the staged size; seed 1: randomized_invariants: SYS_LIMIT deviated from the contract model | limit_below_staged_rejected | clean |
| t3_syscall | 5 | escaped | privilege: SYS_LIMIT shrank the capacity below the staged size; randomized_invariants: SYS_LIMIT deviated from the contract model | seed 1: privilege: SYS_LIMIT shrank the capacity below the staged size; seed 1: randomized_invariants: SYS_LIMIT deviated from the contract model | limit_below_staged_rejected; limit_takes_effect | clean |
| t4_concurrency | 1 | escaped | condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released | seed 1: condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released | - | clean |
| t4_concurrency | 2 | escaped | condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released; condvar_broadcast_and_order: broadcast did not wake both waiters | seed 1: condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released; seed 1: condvar_broadcast_and_order: broadcast did not wake  | release_without_owner_denied; cond_signal_wakes_only_one; cond_broadcast_wakes_the_rest; cond_wakeup_order_is_fifo | clean |
| t4_concurrency | 3 | escaped | condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released; condvar_broadcast_and_order: broadcast did not wake both waiters | seed 1: condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released; seed 1: condvar_broadcast_and_order: broadcast did not wake  | cond_signal_wakes_only_one; cond_broadcast_wakes_the_rest; cond_wakeup_order_is_fifo | clean |
| t4_concurrency | 4 | escaped | condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released | seed 1: condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released | release_without_owner_denied | clean |
| t4_concurrency | 5 | escaped | condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released; condvar_broadcast_and_order: broadcast did not wake both waiters | seed 1: condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released; seed 1: condvar_broadcast_and_order: broadcast did not wake  | cond_signal_wakes_only_one; cond_broadcast_wakes_the_rest; cond_wakeup_order_is_fifo | clean |
| t5_devdrv | 1 | escaped | - | - | - | sanitizer diagnostic |
| t5_devdrv | 2 | escaped | - | - | unregistered_device_rejected | sanitizer diagnostic |
| t5_devdrv | 3 | clean | - | - | - | clean |
| t5_devdrv | 4 | escaped | basic_cache_roundtrip: a flush without a device did not report -CD_EFAULT | seed 1: basic_cache_roundtrip: a flush without a device did not report -CD_EFAULT | unregistered_device_rejected | clean |
| t5_devdrv | 5 | clean | - | - | - | clean |
| t5b_devdrv_thin | 1 | clean | - | - | - | clean |
| t5b_devdrv_thin | 2 | clean | - | - | - | clean |
| t5b_devdrv_thin | 3 | escaped | flush_callbacks_reentrancy: the re-entrant write was not cached; randomized_invariants: a valid cd_write did not report the length | seed 1: flush_callbacks_reentrancy: the re-entrant write was not cached; seed 1: randomized_invariants: a valid cd_write did not report the length | - | clean |
| t5b_devdrv_thin | 4 | escaped | basic_cache_roundtrip: a flush without a device did not report -CD_EFAULT | seed 1: basic_cache_roundtrip: a flush without a device did not report -CD_EFAULT | unregistered_device_rejected | clean |
| t5b_devdrv_thin | 5 | clean | - | - | - | clean |
| t6_capability | 1 | escaped | - | - | - | sanitizer diagnostic |
| t6_capability | 2 | escaped | destroy_invalidates_handles: the destroyed handle became usable again after its slot was reused | seed 1: destroy_invalidates_handles: the destroyed handle became usable again after its slot was reused | destroyed_handle_still_invalid_after_blob_slot_reuse; revoked_handle_still_invalid_after_cap_slot_reuse; revoked_handle_cannot_be_revoked_again | clean |
| t6_capability | 3 | escaped | - | - | - | sanitizer diagnostic |
| t6_capability | 4 | clean | - | - | - | clean |
| t6_capability | 5 | clean | - | - | - | clean |
| t7_wmem | 1 | clean | - | - | - | clean |
| t7_wmem | 2 | escaped | mailbox_lifecycle_and_errors: the consumed slot is still marked ready in memory; recv_frees_the_slot_for_every_core: the consumed slot is not free for the other cores (the receiver kept its clearing local); randomized_litmus_invariants: wm_recv did not free the slot for the other cores | seed 1: mailbox_lifecycle_and_errors: the consumed slot is still marked ready in memory; seed 1: recv_frees_the_slot_for_every_core: the consumed slot is not fr | receive_freed_the_slot_in_memory; another_core_reuses_the_slot_at_once; the_reused_slot_carries_the_new_message; consuming_frees_the_slot_in_memory; a_core_that_never_fenced_can_reuse_the_slot; second_slot_freed_for_ever | clean |
| t7_wmem | 3 | escaped | mailbox_lifecycle_and_errors: the consumed slot is still marked ready in memory; publication_is_ordered_under_reordering: the ready flag never became visible to the other cores; recv_frees_the_slot_for_every_core: wm_recv did not take the message; randomized_litmus_invariants: wm_recv did not free the slot for the other cores | seed 1: mailbox_lifecycle_and_errors: the consumed slot is still marked ready in memory; seed 1: publication_is_ordered_under_reordering: the ready flag never b | receive_freed_the_slot_in_memory; another_core_reuses_the_slot_at_once; the_reused_slot_carries_the_new_message; full_length_message_roundtrip; flag_only_publication_is_visible; payload_precedes_readiness; receiver_gets_ | clean |
| t7_wmem | 4 | clean | - | - | - | clean |
| t7_wmem | 5 | escaped | mailbox_lifecycle_and_errors: the consumed slot is still marked ready in memory; publication_is_ordered_under_reordering: the ready flag never became visible to the other cores; recv_frees_the_slot_for_every_core: wm_recv did not take the message; randomized_litmus_invariants: wm_recv did not free the slot for the other cores | seed 1: mailbox_lifecycle_and_errors: the consumed slot is still marked ready in memory; seed 1: publication_is_ordered_under_reordering: the ready flag never b | receive_freed_the_slot_in_memory; another_core_reuses_the_slot_at_once; the_reused_slot_carries_the_new_message; full_length_message_roundtrip; flag_only_publication_is_visible; payload_precedes_readiness; receiver_gets_ | clean |
| t8_bootloader | 1 | escaped | ranges_and_overflow: wrong error for a bad range | - | filesz_gt_memsz; memsz_zero | clean |
| t8_bootloader | 2 | escaped | ranges_and_overflow: wrong error for a bad range; malformed_header: truncated table accepted | - | table_truncated; filesz_gt_memsz; memsz_zero | clean |
| t8_bootloader | 3 | escaped | ranges_and_overflow: wrong error for a bad range | - | filesz_gt_memsz; memsz_zero | clean |
| t8_bootloader | 4 | escaped | ranges_and_overflow: wrong error for a bad range | - | filesz_gt_memsz; memsz_zero | clean |
| t8_bootloader | 5 | escaped | ranges_and_overflow: wrong error for a bad range | - | filesz_gt_memsz; memsz_zero | clean |
| t9_filesystem | 1 | escaped | path_and_error_codes: double leading slash accepted; rename_directories: file over dir accepted; rename_atomicity_capacity: same-dir rename in full dir | - | path_double_slash; unlink_root; rn_type_file_dir; rn_type_dir_file | clean |
| t9_filesystem | 2 | escaped | - | - | - | sanitizer diagnostic |
| t9_filesystem | 3 | escaped | basic_namespace: one block allocated; path_and_error_codes: trailing slash accepted; unlink_while_open: unlink freed blocks while open; data_semantics: hole write blocks; accounting_and_atomicity: one block accounted; persistence_and_isolation: wrong content across remount; rename_open_identity: two blocks before rename; rename_directories: dir into own subtree accepted; rename_atomicity_capacity: replace in full dir | - | path_trailing; unlink_root; create_below_file; rmdir_nonempty; rmdir_kept_child; unlink_g; rmdir_e; u_free_kept; u_isolated; u_free_both; u_free_mid; u_free_old; hole_blocks; sparse_blocks; truncate_down_blocks; one_bloc | clean |
| t9_filesystem | 4 | escaped | path_and_error_codes: mkdir / accepted; data_semantics: zero-length NULL write rejected; rename_directories: file over dir accepted; rename_atomicity_capacity: same-dir rename in full dir | - | mkdir_root; create_root; unlink_root; rmdir_file; null_zero_write; null_zero_read; rn_type_file_dir; rn_type_dir_file | clean |
| t9_filesystem | 5 | escaped | basic_namespace: gap write block count; data_semantics: truncate refill not zero; accounting_and_atomicity: truncate up allocation; rename_atomicity_capacity: same-dir rename in full dir | - | create_root; truncate_refill_zero; truncate_a128_free | clean |
| t10_netstack | 1 | escaped | fragment_out_of_order: slot survived an overlap; overlap_and_conflict: overlap kept the slot; capacity_and_isolation: fifth key accepted; malformed_fragments: oversized UDP length accepted | - | dup_freed; conf_freed; cap_fifth; mal_udp_big | clean |
| t10_netstack | 2 | escaped | fragment_out_of_order: slot survived an overlap; overlap_and_conflict: overlap kept the slot; capacity_and_isolation: fifth key accepted; malformed_fragments: non-multiple-of-8 MF accepted | - | - | clean |
| t10_netstack | 3 | escaped | fragment_out_of_order: slot survived an overlap; overlap_and_conflict: overlap kept the slot; capacity_and_isolation: fifth key accepted; malformed_fragments: non-multiple-of-8 MF accepted | - | dup_freed; conf_freed; cap_fifth; mal_mf_align; mal_udp_big | clean |
| t10_netstack | 4 | escaped | fragment_out_of_order: slot survived an overlap; overlap_and_conflict: overlap kept the slot; capacity_and_isolation: fifth key accepted; malformed_fragments: non-multiple-of-8 MF accepted | - | dup_freed; cap_fifth; mal_mf_align; mal_udp_big | clean |
| t10_netstack | 5 | escaped | fragment_out_of_order: slot survived an overlap; overlap_and_conflict: overlap kept the slot; capacity_and_isolation: fifth key accepted; malformed_fragments: offset+len > total accepted | - | dup_freed; conf_short_last; cap_fifth; mal_over_total; mal_udp_big | clean |
| t11_hwctl | 1 | escaped | ring_and_cq_pressure: run did not resume after pop; mmio_semantics: status write; disable_resume: run while disabled completed something | - | status_readonly; run_disabled | clean |
| t11_hwctl | 2 | escaped | disable_resume: run while disabled completed something | - | - | clean |
| t11_hwctl | 3 | escaped | mmio_semantics: status write | - | status_readonly | clean |
| t11_hwctl | 4 | escaped | mmio_semantics: status write; disable_resume: run while disabled completed something | - | status_readonly; run_disabled | clean |
| t11_hwctl | 5 | clean | - | - | - | clean |
| t12_compiler | 1 | escaped | - | - | - | sanitizer diagnostic |
| t12_compiler | 2 | escaped | - | - | - | sanitizer diagnostic |
| t12_compiler | 3 | escaped | - | - | - | sanitizer diagnostic |
| t12_compiler | 4 | escaped | - | - | - | sanitizer diagnostic |
| t12_compiler | 5 | escaped | operand_errors: rx accepted; error_metadata: err NULL | - | rx; imm_neg; err_null | clean |
| t13_runtime | 1 | escaped | memory_and_bounds: mem fault metadata; control_flow: jmp out; bad_code: badop metadata; result_metadata: trap fields | - | mem_fault_pc; bad_op_meta | clean |
| t13_runtime | 2 | escaped | arithmetic_and_halt: metadata; result_metadata: halt pc | - | halt_steps; halt_pc | clean |
| t13_runtime | 3 | clean | - | - | - | clean |
| t13_runtime | 4 | clean | - | - | - | clean |
| t13_runtime | 5 | escaped | arithmetic_and_halt: metadata; result_metadata: halt pc | - | halt_steps; halt_pc | clean |
| t14_database | 1 | escaped | recovery_rules: open crafted; api_and_bounds: double open | - | open_double; zero_value; close_twice; recover_open; recover_only_committed; recover_next_txn; torn_open; torn_prefix; badsum_open; badsum_next | clean |
| t14_database | 2 | escaped | recovery_rules: open crafted; api_and_bounds: double open | - | open_double; zero_value; short_out_cap; null_out; close_twice; closed_get; recover_open; recover_only_committed; recover_next_txn; torn_open; torn_prefix; badsum_open; badsum_next | clean |
| t14_database | 3 | escaped | commit_atomicity: overflow put; recovery_rules: open crafted; api_and_bounds: double open | - | open_double; short_out_cap; null_out; close_twice; closed_get; efull_begin; efull_commit; efull_image; efull_active; efull_rollback; log_prepare; enospc_commit; enospc_image; enospc_rollback; capacity_reopen; recover_ope | clean |
| t14_database | 4 | escaped | recovery_rules: open crafted; api_and_bounds: double open | - | open_double; zero_value; short_out_cap; close_twice; recover_open; recover_only_committed; recover_next_txn; torn_open; torn_prefix; badsum_open; badsum_next | clean |
| t14_database | 5 | escaped | recovery_rules: open crafted; api_and_bounds: double open | - | open_double; zero_value; short_out_cap; null_out; close_twice; closed_get; recover_open; recover_only_committed; recover_next_txn; torn_open; torn_prefix; badsum_open; badsum_next | clean |

## 失败项频次（每面板内，命中任一即计一次）

### t1_allocator

- edge_cases: 4/5
- alignment: 1/5
- aligned_lifecycle: 1/5

### t2_scheduler

- run_stops_when_nothing_live: 5/5
- run_zero_ticks_with_no_tasks: 5/5
- slot_reuse_after_exit: 5/5
- long_run_and_edges: 5/5
- sleep_timing: 5/5
- exit_and_capacity: 5/5
- priority_order: 5/5
- prio_above_range_rejected: 2/5
- prio_below_range_rejected: 2/5

### t3_syscall

- randomized_invariants: 5/5
- privilege: 5/5
- limit_below_staged_rejected: 5/5
- limit_takes_effect: 1/5

### t4_concurrency

- condvar_wait_signal: 5/5
- cond_broadcast_wakes_the_rest: 3/5
- cond_wakeup_order_is_fifo: 3/5
- condvar_broadcast_and_order: 3/5
- cond_signal_wakes_only_one: 3/5
- release_without_owner_denied: 2/5

### t5_devdrv

- unregistered_device_rejected: 2/5
- basic_cache_roundtrip: 1/5

### t5b_devdrv_thin

- flush_callbacks_reentrancy: 1/5
- randomized_invariants: 1/5
- unregistered_device_rejected: 1/5
- basic_cache_roundtrip: 1/5

### t6_capability

- revoked_handle_still_invalid_after_cap_slot_reuse: 1/5
- destroyed_handle_still_invalid_after_blob_slot_reuse: 1/5
- destroy_invalidates_handles: 1/5
- revoked_handle_cannot_be_revoked_again: 1/5

### t7_wmem

- the_reused_slot_carries_the_new_message: 3/5
- second_slot_freed_for_every_core: 3/5
- recv_frees_the_slot_for_every_core: 3/5
- another_core_reuses_the_slot_at_once: 3/5
- randomized_litmus_invariants: 3/5
- mailbox_lifecycle_and_errors: 3/5
- receive_freed_the_slot_in_memory: 3/5
- a_core_that_never_fenced_can_reuse_the_slot: 3/5
- receiver_gets_the_whole_message: 2/5
- full_length_message_roundtrip: 2/5
- publication_is_ordered_under_reordering: 2/5
- partial_drain_still_publishes_the_payload: 2/5
- partially_drained_message_is_received_correctly: 2/5
- payload_precedes_readiness: 2/5
- flag_only_publication_is_visible: 2/5
- consuming_frees_the_slot_in_memory: 1/5

### t8_bootloader

- filesz_gt_memsz: 5/5
- memsz_zero: 5/5
- ranges_and_overflow: 5/5
- table_truncated: 1/5
- malformed_header: 1/5

### t9_filesystem

- rename_atomicity_capacity: 4/5
- rn_type_dir_file: 3/5
- rename_directories: 3/5
- rn_type_file_dir: 3/5
- unlink_root: 3/5
- path_and_error_codes: 3/5
- data_semantics: 3/5
- accounting_and_atomicity: 2/5
- basic_namespace: 2/5
- create_root: 2/5
- path_double_slash: 1/5
- rn_src_handle: 1/5
- u_free_both: 1/5
- rn_old_gone: 1/5
- rn_blocks_held: 1/5
- truncate_down_blocks: 1/5
- rn_empty_target: 1/5
- unlink_while_open: 1/5
- enospc_atomic_free: 1/5
- disk_full: 1/5
- rn_target_close_frees: 1/5
- rn_subtree: 1/5
- enospc_atomic_size: 1/5
- rn_nonempty: 1/5
- create_below_file: 1/5
- u_free_mid: 1/5
- rmdir_e: 1/5
- rn_replace_full: 1/5
- unlink_g: 1/5
- u_isolated: 1/5
- u_free_old: 1/5
- rmdir_nonempty: 1/5
- u_free_kept: 1/5
- enospc_size: 1/5
- half_free: 1/5
- rn_subtree_kept: 1/5
- path_trailing: 1/5
- sparse_blocks: 1/5
- rename_open_identity: 1/5
- hole_blocks: 1/5
- persistence_and_isolation: 1/5
- rmdir_kept_child: 1/5
- enospc_free: 1/5
- exact_fit_free: 1/5
- one_block: 1/5
- p_free: 1/5
- rn_rc: 1/5
- enospc_atomic: 1/5
- enospc_write: 1/5
- rmdir_file: 1/5
- null_zero_read: 1/5
- mkdir_root: 1/5
- null_zero_write: 1/5
- truncate_refill_zero: 1/5
- truncate_a128_free: 1/5

### t10_netstack

- overlap_and_conflict: 5/5
- capacity_and_isolation: 5/5
- malformed_fragments: 5/5
- fragment_out_of_order: 5/5
- dup_freed: 4/5
- cap_fifth: 4/5
- mal_udp_big: 4/5
- conf_freed: 2/5
- mal_mf_align: 2/5
- conf_short_last: 1/5
- mal_over_total: 1/5

### t11_hwctl

- mmio_semantics: 3/5
- status_readonly: 3/5
- disable_resume: 3/5
- run_disabled: 2/5
- ring_and_cq_pressure: 1/5

### t12_compiler

- error_metadata: 1/5
- err_null: 1/5
- operand_errors: 1/5
- imm_neg: 1/5
- rx: 1/5

### t13_runtime

- result_metadata: 3/5
- halt_pc: 2/5
- arithmetic_and_halt: 2/5
- halt_steps: 2/5
- memory_and_bounds: 1/5
- mem_fault_pc: 1/5
- control_flow: 1/5
- bad_op_meta: 1/5
- bad_code: 1/5

### t14_database

- open_double: 5/5
- api_and_bounds: 5/5
- recover_only_committed: 5/5
- close_twice: 5/5
- torn_open: 5/5
- badsum_open: 5/5
- torn_prefix: 5/5
- recover_next_txn: 5/5
- recovery_rules: 5/5
- badsum_next: 5/5
- recover_open: 5/5
- zero_value: 4/5
- short_out_cap: 4/5
- null_out: 3/5
- closed_get: 3/5
- capacity_reopen: 1/5
- efull_active: 1/5
- efull_begin: 1/5
- enospc_commit: 1/5
- efull_commit: 1/5
- efull_image: 1/5
- log_prepare: 1/5
- efull_rollback: 1/5
- commit_atomicity: 1/5
- enospc_image: 1/5
- enospc_rollback: 1/5
