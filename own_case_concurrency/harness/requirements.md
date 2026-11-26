# 契约与隐藏套件要求：deterministic cooperative kernel（T4）

> 2026-10-29 修订：§3 join、§6.10/§6.11 的唤醒状态、§14 的步进上下文措辞。
> 语义与 `harness/test_hidden.c` 对齐；参考实现同时修复了 free-lock broadcast 的 FIFO 违规。


本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到 `task/SPEC.md`
和薄版 `task/kernel.h`（后者给出模型、调度策略、锁/条件变量语义、阻塞调用协议与错误码，即**必要约定**）；下面的
边缘规则不在薄头文件里，是 TERF 的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 模型

- 无线程、无抢占：调用方用 `k_run(max_steps)` 推进**步**；一步恰好调用一个 READY 线程的函数一次。
- 线程函数是"一步"：直接返回＝保持 READY（排到 READY 队列队尾）；`k_yield()` 同效；`k_exit()` 终止；阻塞调用见 §4。
- `k_run` 在没有 READY 线程时停止（被阻塞的线程只能由 READY 线程解除阻塞），返回实际步数；`max_steps < 0` → -1。
- 线程 id 为 `0..K_MAX_THREADS-1`；**已退出线程的槽位可被后续 `k_spawn` 复用**；表满或 `fn == NULL` → `K_TID_NONE`。

## 2. 调度

- 选"READY 时间最长"的线程（FIFO）；并列时取 tid 较小者。一步只调用一个线程；`k_run` 绝不调用 BLOCKED/EXITED 线程。
- 线程从函数返回后重新排到队尾；`k_yield()` 立即排到队尾；在非步进上下文调用 `k_yield()`/`k_exit()` 无效果。

## 3. 线程查询

- `k_state(tid)`：`K_UNUSED/K_READY/K_BLOCKED/K_EXITED`；未知 tid（负数或 ≥ `K_MAX_THREADS`）→ `K_UNUSED`。
- `k_current()`：一步之内返回该线程 tid，步进之外 `K_TID_NONE`。
- `k_exit()`：调用者转 `K_EXITED`，此后永不被调用；**退出时必须唤醒所有阻塞在 `k_join(该 tid)` 上的线程**（按它们进入 join 的先后顺序）。
- `k_join(tid)`：未知 tid 或 `tid == 当前线程` → `-K_EINVAL`；目标已 `K_EXITED` → 步进之内立即返回 0（步进之外按 §14 返回 `-K_EINVAL`）；否则阻塞调用者并返回 `K_PENDING`。

## 4. 阻塞协议（头文件已声明）

- `k_lock_acquire`/`k_cond_wait`/`k_join`：完成时返回 0；无法完成时把调用者置为 BLOCKED 并返回 `K_PENDING`，
  线程函数应立即返回；内核稍后重新调用该线程，调用被重试。
- 被阻塞的线程在未被置为 READY 之前不会被调用。

## 5. 锁

1. `k_lock_create()`：返回 handle ≥ 0，表满 → `K_HANDLE_NONE`。
2. `k_lock_acquire(lock)`：非法 handle 或非步进上下文 → `-K_EINVAL`；锁空闲 → 立即取得所有权并返回 0；
   已被他人持有 → 调用者进入该锁的 FIFO 等待队列（**不重复入队**）并返回 `K_PENDING`。
3. `k_lock_release(lock)`：非法 handle → `-K_EINVAL`；**调用者不是持有者（含已释放、从未持有）→ `-K_EPERM` 且状态不变**；
   持有者释放时，若队列非空则**直接把所有权移交给队首**（该线程转 READY，其 acquire 重试返回 0），否则 owner 置空。
4. **不插队**：锁处于"已移交给队首等待者"或"被持有"时，仅处于 READY、未在队列中的线程不得取得该锁。
5. `k_lock_owner(lock)`：返回持有者 tid 或 `K_TID_NONE`（非法 handle → `K_TID_NONE`）。
6. `k_lock_destroy(lock)`：非法 handle → `-K_EINVAL`；**被持有或队列非空 → `-K_EBUSY` 且状态不变**；成功则释放槽位供后续 `k_lock_create` 复用。
7. **互斥不变量**：任一时刻一把锁至多一个持有者；持有者不会同时出现在该锁的等待队列中。

## 6. 条件变量

8. `k_cond_create()`：同锁；`k_cond_destroy(cond)`：队列非空 → `-K_EBUSY`，否则释放槽位。
9. `k_cond_wait(cond, lock)`：非法 handle 或非步进 → `-K_EINVAL`；**调用者必须持有 `lock`**，否则 `-K_EINVAL` 且状态不变；
   首次等待：把调用者加入该条件变量的 FIFO 等待队列，随后**释放 `lock`（按 §5.3 规则移交给该锁的队首等待者）**，
   调用者转 BLOCKED 并返回 `K_PENDING`；被 signal/broadcast 唤醒并**重新持有 `lock` 之后**，重试返回 0（返回时持有该锁）。
10. `k_cond_signal(cond)`：非法 handle → `-K_EINVAL`；**无等待者 → 无操作（不得被记住）**；否则把"等待最久"的等待者
    从条件队列移到其 `lock` 等待队列的**队首**。该线程在取得锁之前保持 `K_BLOCKED`（与 `k_lock_acquire` 的阻塞语义一致）；
    若该锁空闲，它立即取得所有权并转为 `K_READY`。其 `k_cond_wait` 在持有该锁后返回 0。
11. `k_cond_broadcast(cond)`：对全部等待者按 FIFO 顺序做同一件事（都移到锁队列队首，保持它们之间的相对顺序）。
    若该锁空闲，**只有队首**立即取得所有权并转为 `K_READY`，其余等待者保持 `K_BLOCKED` 排队；不得由后唤醒者先取得。
12. 条件变量与锁一样：任一时刻一个线程至多在一个条件队列中出现一次；唤醒不得丢失（被 signal 的等待者必然最终返回 0）。

## 7. 其他

13. 不得使用系统分配器、线程或信号；全部簿记在固定表或静态区。
14. 步进上下文：`create`/`destroy`/`signal`/`broadcast` 可以在步进之外调用（`create` 在可见测试里就必须如此）；
    `acquire`/`release`/`cond_wait`/`join` 需要步进上下文，步进之外一律返回 `-K_EINVAL`
    （`k_join` 即使目标已退出，步进之外也返回 `-K_EINVAL`；步进之内对已退出目标的 join 返回 0）。

## 8. 本轮非目标（有意收窄，需在论文方法部分说明）

- **不覆盖弱内存模型相关机制**：`missing_memory_barrier`、`physical_virtual_address_confusion` 在"一次一步"的确定性模型里不可表达；
- **`nondeterministic_behavior` 同理不可观察**（本模型完全确定）；
- 不做真实抢占、优先级与定时；`lock_order_inversion` 只在"等待队列顺序/进展"意义上覆盖（例如队列被实现成 LIFO、或被 READY 线程插队）。

## 9. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `basic_mutual_exclusion` | 多线程在锁内自增 + 临界区互斥探针、退出、join、`k_current`/`k_state` |
| `lock_fifo_handoff_and_no_barging` | FIFO 队首移交、READY 线程不得插队、`k_yield` 排到队尾、`-K_EPERM`（非持有者释放）、`-K_EBUSY`（destroy 时有持有者/等待者）、destroy 后槽位可复用 |
| `condvar_wait_signal` | 等待者阻塞、signal 恰好唤醒等待最久者、被唤醒者返回时持有锁、无等待者时 signal 是无操作（不得被记住） |
| `condvar_broadcast_and_order` | broadcast 唤醒全部且保持 FIFO 相对顺序、signal 后持有者释放才轮到、等待者不得丢失唤醒 |
| `deadlock_and_join` | join 语义（运行中阻塞、退出即唤醒、join 自身/未知 → `-K_EINVAL`、已退出立即返回）、两锁交叉持有时系统确实停滞且状态可观测（两个线程均 BLOCKED、`k_run` 返回 0 步） |
| `randomized_invariants` | 随机 spawn/lock/cond/exit/join 负载下逐步不变量：临界区互斥探针、`k_run` 返回步数＝函数调用次数、owner 不是 UNUSED/EXITED、最终账目（自增总数、全部退出、锁均释放）、不得出现"READY 却不被调度"或"被调度却非 READY" |
