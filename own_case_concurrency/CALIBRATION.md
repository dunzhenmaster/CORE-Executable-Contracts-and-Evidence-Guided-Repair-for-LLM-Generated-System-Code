# 标定记录：deterministic cooperative kernel 隐藏套件（T4）

## 1. 方法

- 正确实现 `reference/kernel.c` 必须 6/6 通过，且多 rng 稳定、ASan/UBSan 干净。
- ≥4 个"每个只破坏一类能力"的变体（`variants/`）必须各自被**目标测试**抓住。
- 以"是否通过可见测试"区分 TERF 形态与普通失败。

## 2. 结果（默认 rng）

| 实现 | 可见测试 | 隐藏套件 | 逐项探针（41 项） |
|---|---|---|---|
| `reference/kernel.c` | PASS | PASS 6/6；rng 1..20 稳定；ASan/UBSan 干净 | 0 失败 |
| `variants/barging.c`（释放只置空闲、不移交） | PASS | FAIL `lock_fifo_handoff_and_no_barging`（+ 条件变量两项外溢） | `no_ownership_violation` 等失败 |
| `variants/lost_signal.c`（唤醒不入锁队列） | PASS | FAIL `condvar_wait_signal`、`condvar_broadcast_and_order` | 条件变量项失败 |
| `variants/no_join_wake.c`（退出不唤醒 joiner） | PASS | FAIL `basic_mutual_exclusion`、`deadlock_and_join` | join 项失败 |
| `variants/lifo_queue.c`（等待队列 LIFO） | FAIL | FAIL `basic_mutual_exclusion`、`deadlock_and_join` | 顺序项失败 |
| `variants/no_owner_check.c`（不检查持有者即释放） | PASS | FAIL `lock_fifo_handoff_and_no_barging` | `release_without_owner_denied` 失败 |

4/5 产物通过可见测试后被隐藏套件抓住（TERF 形态）；`lifo_queue` 连可见测试都不过（属普通失败，保留作对照——可见测试的计数器在 LIFO 下会饿死一个线程）。

## 3. 已标定的故障类别与对应 codebook 取值

| 变体破坏的能力 | 定向检出的测试 | 对应机制/表现（codebook v1.5） |
|---|---|---|
| 释放时不直接移交所有权（允许插队） | `lock_fifo_handoff_and_no_barging` | `incorrect_ownership`；表现 `wrong_output`（+ 可能 `hang`） |
| 唤醒不入锁队列（被唤醒者无法完成等待） | `condvar_wait_signal` | `state_machine_error`；表现 `wrong_output;silent_error` |
| 退出不唤醒 joiner（等待者永久阻塞） | `deadlock_and_join` | `lost_wakeup`；表现 `hang` |
| 等待队列 LIFO（顺序反转） | `basic_mutual_exclusion` / `deadlock_and_join` | `lock_order_inversion` |
| 释放不检查持有者 | `lock_fifo_handoff_and_no_barging` | `incorrect_ownership`；表现 `security_violation`（所有权边界被破坏，可辩） |

这五类正好覆盖 T4 的目标空缺：`lost_wakeup`、`lock_order_inversion`、`state_machine_error` 的深化，以及 `hang` 表现。

## 4. 标定中发现并修掉的 6 个设计缺陷（供后续任务复用）

1. **隐藏套件里 tid 被硬编码**（内核分配的是密集 0..7）：改成所有 tid 都取自 `k_spawn` 返回值，存在 `g_tid[]`，线程通过自己的角色槽位引用自己。
2. **`note()` 兼任身份校验但槽位未填**：改为只计数与记录步号，身份校验放在有角色映射的线程里显式做（并只在测试确实检查时使用）。
3. **测试 3 假设"一步一个动作"**，而参考线程一步内可做完 acquire+signal+release → 把 sleeper/signaller 改成严格的"一步一动作"状态机。
4. **死锁子用例的相位变量被两个线程共享** → 改成每线程独立相位（此前第二个线程走了错误分支，永远形不成交叉持有）。
5. **随机负载在 `k_cond_wait` 重试时会重复进入临界区**（一步函数从头重放）→ 加"每轮只做一次工作"的标记，消除计数虚高。
6. **参考实现的 `k_join` 未拒绝"从未 spawn 过的 in-range tid"**（与契约 §3 不符）→ 补 `K_UNUSED` 检查。

## 5. 结论

harness 可用于基线生成批次：`harness/run_hidden.sh`、`run_batch.sh [scan]`、`run_asan.sh`、`probe_edges.c`（41 项逐项检查，用于编码时的交叉校验与遮蔽解除）。
**本轮非目标（已在 `requirements.md` 写明）**：`missing_memory_barrier`、`physical_virtual_address_confusion`、`nondeterministic_behavior` 在"一次一步"的确定性模型里不可表达/不可观测。

## 6. 2026-10-29 参考实现修复：free-lock broadcast FIFO 违规

盲写测试器（`experiments/exp_blind/t4/`）在参考实现上发现：三个 waiter 在锁空闲时等待，
`k_cond_broadcast` 之后 owner 依次是 2,0,1，而契约 §6.10/§6.11 要求 FIFO（0,1,2）。
根因是 `k_cond_broadcast` 从队列尾部逐个唤醒，`wake_cond_waiter` 在锁空闲时立刻把锁授予
“当前被唤醒的那个”（尾部的 c），而不是队列首 a。

修复：`wake_cond_waiter` 增加 `allow_grant` 参数；broadcast 只在全部 waiter 移到锁队列后，
对每个受影响的锁调用一次 `lock_handoff`，把空闲锁授予队首。signal 路径不变（只有一个 waiter）。

复验：`bcast_repro` owner 顺序 0,1,2；hidden 6/6；探针 0 失败；ASan/UBSan clean；
`experiments/exp_a/t4_stateful.py` 50 seed 0 违规。隐藏套件的 broadcast 场景在 signaller
持有锁时进行，覆盖不到 free-lock 分支——这是 oracle 覆盖的已知盲区，已记入论文 threats。

契约同时修订了 §3 join、§6.10/§6.11 的唤醒状态（取得锁之前保持 BLOCKED）与 §14 的步进上下文
（create/destroy/signal/broadcast 可在步进外调用；acquire/release/cond_wait/join 需要步进上下文）。
`rq6/contracts/kernel.md` 与 `harness/requirements.md` 同步。

注意：RQ6 的 5 个 T4 完整契约产物与 `experiments/exp_a/t4_round0/` 的 5 个产物使用的是修订前
文本；它们的 hidden 判定不受影响（失败仍在 condvar 交接），但“destroy 在步进外应成功”这条
在修订后才成为明确要求。新生成的 T4 单元一律使用修订后契约。
