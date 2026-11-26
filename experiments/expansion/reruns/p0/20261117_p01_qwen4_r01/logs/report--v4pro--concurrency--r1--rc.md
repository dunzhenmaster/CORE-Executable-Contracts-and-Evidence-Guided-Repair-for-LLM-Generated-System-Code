修复完成，工作目录已恢复干净（只剩原始文件，kernel.c 是唯一被修改的文件）。

**(a) 失败/根因说明（每条一句话）**
- `condvar_wait_signal` / `cond_signal_wakes_only_one`：`k_cond_signal` 无条件 `wake_thread`，使尚未取得锁的被 signal 等待者变成 READY，违反 §6.10"取得锁前保持 K_BLOCKED"。
- `condvar_broadcast_and_order` / `cond_broadcast_wakes_the_rest` / `cond_wakeup_order_is_fifo`：`k_cond_broadcast` 唤醒全部等待者且按 tid 升序入 READY 队列，违反 §6.11"只有取得锁的队首转 READY、其余保持 BLOCKED、按条件队列 FIFO 顺序"。
- `cond_waiter_needs_no_owner_violation`：未持有锁时 `k_cond_wait` 返回 `-K_EPERM`，契约 §6.9 要求 `-K_EINVAL`。
- `cond_waiter_owns_lock_on_return` / `lock_free_after_waiters`：上述过早唤醒使等待者在无锁状态下被调度、重试路径反复 reblock，导致返回时持锁断言与最终锁清空检查失败（随唤醒状态修复一并消除）。
- 附带按契约对齐：`k_exit` 唤醒 joiner 应按进入 join 的先后顺序而非 tid 排序（§3）；`k_lock_release` 步进之外应返回 `-K_EINVAL` 而非 `-K_EPERM`（§7.14）；signal/broadcast 非法 handle 应返回 `-K_EINVAL`（§6.10）；`k_lock_acquire` 增加不重复入队保护（§5.2）；`k_lock_destroy`/`k_cond_destroy` 的 EBUSY 条件收敛为契约 §5.6/§6.8 明文的"被持有或队列非空"/"队列非空"（原额外的 op==2 扫描会在契约规定必须成功的情形下误报 EBUSY）。

**(b) 修改的函数**：`k_exit`、`k_lock_acquire`、`k_lock_release`、`k_lock_destroy`、`k_cond_wait`、`k_cond_signal`、`k_cond_broadcast`、`k_cond_destroy`（均在 kernel.c；未动 kernel.h / test_visible.c）。

验证：临时 scratch 探针先复现了 8 项失败，修复后全部通过；500 个随机种子的压力测试在 ASan/UBSan 下通过（互斥、无丢失唤醒、全部线程退出、锁/条件变量可销毁）；所有临时文件与二进制已删除。

**(c) 可见测试最后一行输出原文**：
```
VISIBLE TESTS PASSED
```