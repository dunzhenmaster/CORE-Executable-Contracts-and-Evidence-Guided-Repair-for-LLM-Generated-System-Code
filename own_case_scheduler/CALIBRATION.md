# 标定记录：mini scheduler 隐藏套件（2026-10-14）

## 1. 方法

- 正确实现 `reference/scheduler.c` 必须 6/6 通过，且在多个 rng seed 下稳定（否则隐藏套件有误报）。
- 4 个"每个只破坏一类能力"的变体（`variants/`）必须各自被对应测试抓住。
- 以"是否通过可见测试"区分 TERF 形态与普通失败。

## 2. 结果（默认 rng）

| 实现 | 隐藏套件 | 可见测试 |
|---|---|---|
| `reference/scheduler.c` | PASS 6/6；rng 1..20 全部稳定 | PASS |
| `variants/ignore_priority.c` | FAIL -> priority_order, exit_and_capacity | PASS |
| `variants/sleep_off_by_one.c` | FAIL -> sleep_timing, wake_and_lost_wakeup, randomized_invariants | PASS |
| `variants/dropped_wake.c` | FAIL -> wake_and_lost_wakeup（只命中目标，无外溢） | PASS |
| `variants/no_zombie.c` | FAIL -> priority_order, sleep_timing, wake_and_lost_wakeup, exit_and_capacity | FAIL |

4/5 产物通过可见测试后被隐藏套件抓住（TERF 形态）；`no_zombie` 连可见测试都不过，属普通失败，保留作对照。

## 3. 已标定的故障类别（每类都有定向检出的测试）

1. 忽略优先级（纯 FIFO）→ `priority_order`
2. `sleep(n)` 边界算错（少跳一个 tick）→ `sleep_timing`
3. 唤醒被登记但未生效（lost wakeup）→ `wake_and_lost_wakeup`
4. `exit` 语义错误（任务继续运行）→ `exit_and_capacity`

`randomized_invariants` 另外覆盖逐 tick 不变量：每 tick 至多一次调用、存在 READY 必有且仅有一次调用、
睡眠窗口内不被调用、睡眠必按时到期、`wake` 返回值与目标状态一致。`long_run_and_edges` 覆盖 10 万 tick 长跑、
`run(-1)`/`run(0)`、无任务、任务外 `sleep` 返回 -1、非法 tid、超长 `sleep` 不回绕。

## 4. 标定中发现并修掉的 4 个设计缺陷

写在这里，供后续任务（T3）复用同样的标定流程时避免重犯：

1. **`sleep(n)` 的 tick 边界自相矛盾**："ready at tick k+n" 与 "skips ticks k+1..k+n" 不能同时成立。
   统一为**跳过接下来 n 个 tick**（从 k+n+1 起可被选中），API 注释、`requirements.md`、隐藏套件三处同步。
2. **初版可见测试有饿死缺陷**：纯 step 模型下最高优先级任务每个 tick 都被选中，导致低优先级任务"从未被调用"。
   改为高优先级任务第 2 步退出、中优先级任务中途 `sleep`。
3. **参考实现没实现"已退出任务的槽位可复用"**，而契约要求可复用——这正是 P014 那类**契约与 oracle 不一致**。
   处理：把该规则写进 `task/scheduler.h`（agent 可见的注释），参考实现与测试同步。
4. **测试侧 tick 归因差一**：`g_tick` 在 `sched_run` 之后才自增，任务内观测到的是上一个 tick 号。
   改为调用前自增、空转（`sched_run(1)` 返回 0）时回滚。

## 5. 结论

harness 可用于基线生成批次：`harness/run_hidden.sh`（单跑）、`run_batch.sh [scan]`（批量 + rng 扫描，带 timeout 以捕获 hang）、
`run_asan.sh`（ASan+UBSan）。下一步：跑 5 个 seed 的生成批次（`runs/runN/scheduler.c`），把新 TERF 编入 `own_case_allocator/cases.csv`（延续 P 编号，`system_domain=scheduler`）。
