# 契约与隐藏套件要求：mini scheduler（T2）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到 `task/SPEC.md`
和 `task/scheduler.h`（薄 prompt）；本文件的边缘语义不在薄 prompt 里，正是 TERF 的来源。修复阶段会把本文件交给修复 agent——
因此本文件与隐藏套件必须同源（P014 的教训：契约与 oracle 不一致会让修复器面对不可判定的要求）。

## 1. 模型

- 无并发、无线程。调用方用 `sched_run(max_ticks)` 推进时钟，一次一个 tick。
- 一个 tick 推进时钟一格；若存在 READY 任务，该 tick 内恰好调用一个 READY 任务函数一次；若不存在 READY 任务则只推进时钟。
- 任务函数是"一步"：直接返回＝继续 READY；`sched_sleep(n)`＝让出；`sched_exit()`＝终止。

## 2. 契约（隐藏套件逐条校验）

1. `sched_init` 重置全部状态（任务表、时钟、当前任务）。
2. `sched_spawn(fn, arg, prio)`：返回 tid ≥ 1，新任务为 READY；`fn == NULL`、`prio` 超出 `[SCHED_PRIO_MIN, SCHED_PRIO_MAX]`、或任务表已满时返回 `SCHED_TID_NONE`。
3. `sched_state(tid)`：返回 `SCHED_UNUSED / READY / SLEEPING / ZOMBIE`；非法或未知 tid（含 0、负数、超过 `SCHED_MAX_TASKS`）返回 `SCHED_UNUSED`。
4. `sched_current()`：任务函数执行期间返回该任务的 tid，任务外返回 `SCHED_TID_NONE`。
5. 选择策略：选 READY 中优先级最高者；同优先级先选"变为 READY 最早"者（FIFO）；再并列时选 tid 较小者。一个任务被调用后若返回时仍 READY，相当于重新排到队尾。
6. `sched_sleep(n)`：在 tick k 调用时，任务在接下来 n 个 tick（k+1..k+n）内不被调用，从 tick k+n+1 起可被选中。`n == 0` 不跳过任何 tick。返回值 0；在任务外调用返回 -1。任意 unsigned 的 n 都不得回绕成"立即就绪"。
7. `sched_wake(tid)`：目标处于 SLEEPING 时使其立即 READY（从下一个 tick 起可被选中）并丢弃剩余睡眠，返回 1；目标非 SLEEPING（READY / ZOMBIE / 未知 tid）返回 0 且不改变任何状态。可在任务内或驱动侧调用。
8. `sched_exit()`：调用者转为 ZOMBIE，此后永不被调用、永不可被选中。在任务外调用无副作用。
9. `sched_run(max_ticks)`：推进至多 `max_ticks` 个 tick，返回实际推进数；当既无 READY 也无 SLEEPING 任务时提前停止（返回已推进数）；`max_ticks < 0` 返回 -1。每个 tick 至多调用一个任务，且"存在 READY 任务 ⇔ 该 tick 恰好调用一个任务"。
10. `SCHED_MAX_TASKS` 为任务表容量；ZOMBIE 任务的槽位可被后续 `sched_spawn` 复用。
11. 不得调用系统分配器、不得创建线程/信号；全部簿记在固定任务表或静态区。

## 3. 本轮非目标（有意收窄，需在论文方法部分说明）

- 不做"优先级反转"：反转需要阻塞互斥量 + 优先级继承，本版 API 没有阻塞锁，因此不覆盖。
- 不做抢占式并发（模型本身是单线程确定性的；"抢占"表现为每个 tick 重新选择）。
- 不覆盖真实线程并发与 TSan；留待后续版本。

## 4. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `priority_order` | 严格优先级顺序、同优先级 FIFO、`sched_current` 正确性、ZOMBIE 状态、提前停止 |
| `sleep_timing` | `sleep(2)/sleep(0)/sleep(1)` 的逐 tick 语义、睡眠期间不被调用、时钟在空转 tick 仍推进 |
| `wake_and_lost_wakeup` | 早唤醒生效（丢弃剩余睡眠）、`wake` 返回值与状态一致、对 READY/ZOMBIE/未知 tid 返回 0 且不打乱 FIFO 顺序 |
| `exit_and_capacity` | exit 后永不再被调用、槽位复用、容量上限、spawn 参数校验、任务外 `sched_exit` 无副作用 |
| `randomized_invariants` | 随机 spawn/sleep/wake/exit 序列下逐 tick 不变量：每 tick 至多一次调用、存在 READY 必有且仅有一次调用、睡眠窗口内不被调用、睡眠必按时到期、`wake` 返回值一致 |
| `long_run_and_edges` | 10 万 tick 长跑、`run(-1)`、`run(0)`、无任务、`sleep` 在任务外返回 -1、非法 tid、超长 `sleep` 不回绕 |
