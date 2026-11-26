# 第二编码者独立编码包：自建 deterministic cooperative kernel 实验（P031–P036）

## 1. 用途与独立性要求

- 用途：让一名**独立第二编码者**用 codebook v1.5（`codebook_v1.1.md`）对 6 条一手案例重新编码，计算双编码一致性，随后与编码者 A 逐条裁决。
- 编码前**禁止阅读**：`own_case_allocator/cases.csv`、`own_case_allocator/cases_coderB*.csv`、任何 `run_log.md`、`coding_agreement_*.md`、`adjudication_worksheet_*.md`、`own_case_concurrency/runs/`（生成产物源码）、`own_case_concurrency/harness/test_hidden.c`、`own_case_concurrency/harness/probe_edges.c`（本包已给所需原文节选），以及任何论文草稿。
- **只依据本包内的原始证据与 codebook v1.5 编码。** 本包只给事实与原始输出，不给任何"机制/根因"结论。
- 多标签字段只填**证据直接支持**的标签；推断写进 `coder_notes`。交回时声明"我未阅读上述禁读文件"。

## 2. 实验背景（事实）

- 任务 `kernel-v1`：实现一个**确定性协作式内核**（无线程、无抢占；调用方用 `k_run(max_steps)` 推进一步，一步恰好调用一个 READY 线程一次）。API：`k_init / k_spawn / k_state / k_current / k_run / k_yield / k_exit / k_join / k_lock_* / k_cond_*`。
- 生成方式：coding agent（模型 **glm-5.3-flash**，框架 ZCode）在只看到**薄 prompt** 与**弱可见测试**的条件下生成实现，`prompt_id = prompt-kernel-lean-01`；`generation_mode = iterative_agent`；`system_domain = os_kernel`；`condition = baseline`；每个 seed 一次独立生成。薄 prompt（`task/kernel.h`）声明**必要约定**：步进模型、READY FIFO 与让出排到队尾、阻塞调用的 `K_PENDING`＋重试协议、锁的**直接移交**（唤醒者不得被仅 READY 的线程插队）、`destroy` 的 `-K_EBUSY`、**条件变量 signal/broadcast 把等待者移到其锁队列队首**（"the waiter becomes READY and receives the lock as soon as it is released, after which its k_cond_wait() returns"）、错误码。**边缘留白**（只在隐藏 oracle 里）：失败调用不得改变状态、句柄复用细节、`k_join` 未知 tid、`k_run` 停止规则、无等待者时 signal 不得被记住、广播相对顺序、队列去重、临界区互斥不变量。
- 可见套件（弱 oracle）：spawn/锁内自增/exit/join 的 happy path。全部通过打印 `VISIBLE TESTS PASSED`。**6 条案例的可见测试均为 PASS。**
- 隐藏套件（强 oracle）：6 个测试（`basic_mutual_exclusion` / `lock_fifo_handoff_and_no_barging` / `condvar_wait_signal` / `condvar_broadcast_and_order` / `deadlock_and_join` / `randomized_invariants`），**在测试函数首个失败 check 处即返回**。
- 逐项探针 `probe_edges.c`：**41 项独立 check**，用于解除隐藏套件的遮蔽。探针在参考实现上 0 失败（已标定）。
- 稳定性：失败在默认序列与 rng 1..20 上稳定；5 个产物无崩溃、无挂死。**本任务暴露的故障全部集中在"唤醒/移交语义"与"唤醒丢失"，从未观察到互斥被破坏**（另有独立竞态探针在 5 线程 × 11 seed 上全部干净）。

## 3. 契约（oracle，节选与本批相关者）

1. 无线程、无抢占；`k_run` 在没有 READY 线程时停止（被阻塞的线程只能由 READY 线程解除阻塞），返回实际步数。
2. 被阻塞的线程在未被置为 READY 之前不会被调用。`k_cond_wait`/`k_lock_acquire`/`k_join` 无法完成时把调用者置 BLOCKED 并返回 `K_PENDING`。
3. 锁持有者 `k_lock_release` 时，若队列非空则**直接把所有权移交给队首**（该线程转 READY，其 acquire 重试返回 0），否则 owner 置空。**不插队**：锁处于"已移交给队首等待者"或"被持有"时，仅 READY、未在队列中的线程不得取得该锁。
4. `k_cond_wait(cond, lock)`：**调用者必须持有 `lock`**，否则 `-K_EINVAL` 且状态不变；首次等待：把调用者加入条件 FIFO 队列，随后**释放 `lock`（按第 3 条移交给该锁队首等待者）**，调用者转 BLOCKED 并返回 `K_PENDING`；被 signal/broadcast 唤醒并**重新持有 `lock` 之后**，重试返回 0（返回时持有该锁）。
5. `k_cond_signal(cond)`：**无等待者 → 无操作（不得被记住）**；否则把"等待最久"的等待者从条件队列移到其 `lock` 等待队列的**队首**；**若该锁空闲则立即取得所有权**；其 `k_cond_wait` 在持有该锁后返回 0。
6. `k_cond_broadcast(cond)`：对全部等待者按 FIFO 顺序做同一件事（都移到各自锁队列队首，保持它们之间的相对顺序）。
7. 唤醒不得丢失：被 signal 的等待者必然最终返回 0。任一时刻一个线程至多在一个条件队列中出现一次。
8. `k_run` 绝不调用 BLOCKED/EXITED 线程；`k_run` 返回步数 == 实际线程函数调用次数。

## 4. 输出格式

写一个 CSV 到 `own_case_allocator/cases_coderB_kernel.csv`，表头固定：

```text
id,task_id,condition,model_name,model_version,agent_framework,prompt_id,seed,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,first_divergence_point,reproducer,commit_hash,transcript_uri,is_primary_case,coder_notes
```

- `id` 依次为 P031..P036；`model_version`、`commit_hash`、`transcript_uri` 留空。
- `model_name=glm-5.3-flash`；`agent_framework=ZCode`；`prompt_id=prompt-kernel-lean-01`；`condition=baseline`；`task_id=kernel-v1`；`system_domain=os_kernel`；`generation_mode=iterative_agent`；`is_primary_case=true`；`repair_type`：本批无修复轮。
- 注意契约里的"hang"是**可观测表现**：系统无法推进时 `k_run` 返回 0 步（不是死循环），产物在 `timeout` 内正常退出。

## 5. 本批案例范围（重要）

**本包（v1）覆盖 P031–P036。** 探针逐项输出里 run1 的 `cond_signal_wakes_only_one` 也曾 FAIL，但该产物在隐藏套件对应的 `condvar_wait_signal` 上**通过**（探针与套件的场景不同），v1 当时按"不计案例"处理。

> **v1.1 更正（2026-10-16）**：该 run1 故障**已由实验者补编为 P038**（机制 `lock_order_inversion`，该取值的首个一手实例），并入 `cases.csv`。因此 **T4 的案例集是 P031–P038（7 条）**，而 `cases_coderB_kernel.csv` 只含 P031–P036。P038 的证据（隐藏套件输出、探针 FAIL 行、`k_cond_signal`/`k_cond_wait`/`lock_grant` 源码节选、探针 check 原始断言）已写入 **`second_coder_package_closure.md`**，其第二编码写在 `cases_coderB_closure.csv` 里——补编该条时请用那个包，不要用本包。

## 6. 案例档案

> "隐藏套件原始输出" = `harness/run_hidden.sh <artifact>`；"探针原始输出" = `harness/probe_edges.c` 的逐行 FAIL。均为实验者本机独立复跑所得。

### P031
- 事实：`seed=1`；产物 `runs/run1/kernel.c`（本产物只贡献这一条案例）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_mutual_exclusion
[PASS] lock_fifo_handoff_and_no_barging
[PASS] condvar_wait_signal
[FAIL] condvar_broadcast_and_order: broadcast did not wake both waiters
[PASS] deadlock_and_join
[PASS] randomized_invariants
1 HIDDEN TEST(S) FAILED
```

- 探针 FAIL 行（该产物）：`cond_signal_wakes_only_one`（不计案例）、`cond_broadcast_wakes_the_rest`、`cond_wakeup_order_is_fifo`（**本条的两种观测**）。
- 复现位置：`harness/test_hidden.c::test_condvar_broadcast_and_order`；`harness/probe_edges.c` 的 `cond_broadcast_wakes_the_rest` / `cond_wakeup_order_is_fifo`。
- 相关源码节选（该产物 `k_cond_broadcast` 与其调用的 `lock_grant`）：

```c
static void lock_grant(klock_t *L) {
    int tid;
    if (L->owner != K_TID_NONE) return;      /* 锁仍被持有 → 直接返回 */
    if (L->n == 0) return;
    tid = q_pop_front(L->q, &L->n);
    L->owner = tid;
    wake_thread(tid);
}

int k_cond_broadcast(int cond) {
    int touched[K_MAX_LOCKS];
    int ntouched = 0;
    ...
    while (C->n > 0) {
        int t = q_pop_back(C->q, &C->n);
        kthread_t *tt = &threads[t];
        int lk = tt->pend_b;

        if (lk >= 0 && lk < K_MAX_LOCKS && locks[lk].used) {
            q_push_front(locks[lk].q, &locks[lk].n, t);
            ...记录 touched[lk]...
        } else {
            tt->pend = PD_NONE;
            wake_thread(t);
        }
    }

    for (i = 0; i < ntouched; i++) lock_grant(&locks[touched[i]]);   /* 每个锁只授予一次 */
    return 0;
}
```

（该产物 `k_cond_signal` 与 broadcast 同构：把等待者移到锁队首后调 `lock_grant`。）

### P032
- 事实：`seed=2`；产物 `runs/run2/kernel.c`（与 P033 同一产物）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_mutual_exclusion
[PASS] lock_fifo_handoff_and_no_barging
[FAIL] condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released
[FAIL] condvar_broadcast_and_order: broadcast did not wake both waiters
[PASS] deadlock_and_join
[PASS] randomized_invariants
2 HIDDEN TEST(S) FAILED
```

（第一行失败属本条；第二行属 P033。）
- 探针 FAIL 行（该产物）：`cond_signal_wakes_only_one`、`cond_broadcast_wakes_the_rest`、`cond_wakeup_order_is_fifo`（本条的观测为第一项；后两项属 P033）。
- 复现位置：`harness/test_hidden.c::test_condvar_wait_signal`；`harness/probe_edges.c` 的 `cond_signal_wakes_only_one`。
- 相关源码节选（该产物 `k_cond_signal` 与 `wake_thread`）：

```c
static void wake_thread(int tid)
{
    threads[tid].state = K_READY;      /* 直接置 READY，与锁是否移交无关 */
    threads[tid].seq   = seq_counter++;
}

int k_cond_signal(int cond)
{
    int w, l;
    if (!cond_valid(cond) || conds[cond].nwait == 0)
        return 0;

    w = cond_take_front(cond);
    l = threads[w].wait_lock;

    /* Front of the lock queue: it gets the lock as soon as it is released. */
    if (l >= 0 && l < K_MAX_LOCKS && locks[l].used)
        lock_push_front(l, w);

    wake_thread(w);                    /* 锁被持有时也立刻唤醒 */
    return 0;
}
```

该产物的 `k_cond_wait` 重试路径会检查 `locks[l].owner == cur`，不是则重新置 BLOCKED 并返回 `K_PENDING`。

### P033
- 事实：与 P032 同一产物（`seed=2`）。
- 可见测试：PASS。隐藏套件原始输出：见 P032（本条对应 `[FAIL] condvar_broadcast_and_order: broadcast did not wake both waiters`）。
- 探针 FAIL 行：见 P032（本条对应 `cond_broadcast_wakes_the_rest` 与 `cond_wakeup_order_is_fifo`）。
- 复现位置：`harness/test_hidden.c::test_condvar_broadcast_and_order`；`harness/probe_edges.c` 的 `cond_broadcast_wakes_the_rest`。
- 相关源码节选（该产物 `k_cond_broadcast`）：

```c
int k_cond_broadcast(int cond)
{
    int n, i;
    int woken[K_MAX_THREADS];
    if (!cond_valid(cond) || conds[cond].nwait == 0)
        return 0;

    n = conds[cond].nwait;
    for (i = 0; i < n; i++)
        woken[i] = conds[cond].waiters[i];
    conds[cond].nwait = 0;

    /* Push in reverse so the FIFO order is preserved at the queue front. */
    for (i = n - 1; i >= 0; i--) {
        int l = threads[woken[i]].wait_lock;
        if (l >= 0 && l < K_MAX_LOCKS && locks[l].used)
            lock_push_front(l, woken[i]);
    }
    for (i = 0; i < n; i++)
        wake_thread(woken[i]);          /* 全部置 READY；无人取得锁 */

    return 0;
}
```

### P034
- 事实：`seed=3`；产物 `runs/run3/kernel.c`（本产物只贡献这一条案例）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_mutual_exclusion
[PASS] lock_fifo_handoff_and_no_barging
[FAIL] condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released
[PASS] condvar_broadcast_and_order
[PASS] deadlock_and_join
[PASS] randomized_invariants
1 HIDDEN TEST(S) FAILED
```

- 探针 FAIL 行（该产物）：**无**（探针 41 项 0 失败）。该故障只在隐藏套件的时序里出现——探针与套件互补，这本身是仪器特性，不是"没有故障"。
- 复现位置：`harness/test_hidden.c::test_condvar_wait_signal`。
- 相关源码节选（该产物 `k_cond_signal`，及其重试路径）：

```c
int k_cond_signal(int cond) {
    int w, lock;
    if (cond < 0 || cond >= K_MAX_CONDS || !g_conds[cond].used)
        return 0;
    w = q_pop(&g_conds[cond].head, &g_conds[cond].tail, &g_conds[cond].count);
    if (w == K_TID_NONE)
        return 0;
    lock = g_threads[w].wait_lock;
    ...
    /* to the front of the lock's queue: it gets the lock on the next release */
    q_push_front(&g_locks[lock].head, &g_locks[lock].tail, &g_locks[lock].count, w);
    make_ready_new(w);                       /* 立刻置 READY */
    /* If nobody holds the lock there is nothing to wait for: hand it over now
     * (the documented case has the signaller holding the lock). */
    if (g_locks[lock].owner == K_TID_NONE)
        lock_handoff(lock);
    return 0;
}

/* k_cond_wait 的重试路径：*/
    if (me->wait_kind == W_COND && me->wait_cond == cond && me->wait_lock == lock) {
        if (me->granted) { pending_clear(g_cur); return 0; }
        /* signalled, but the lock has not been released yet: keep waiting for
         * it; we are already queued on the lock. */
        me->state = K_BLOCKED;
        me->queued = 0;
        return K_PENDING;
    }
```

### P035
- 事实：`seed=4`；产物 `runs/run4/kernel.c`（与 P036 同一产物）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_mutual_exclusion
[PASS] lock_fifo_handoff_and_no_barging
[FAIL] condvar_wait_signal: the signalled waiter was not kept waiting for the lock to be released
[PASS] condvar_broadcast_and_order
[PASS] deadlock_and_join
[PASS] randomized_invariants
1 HIDDEN TEST(S) FAILED
```

- 探针 FAIL 行（该产物）：`cond_broadcast_wakes_the_rest`、`cond_wakeup_order_is_fifo`（属 P036）——本条的 signal 故障由隐藏套件报出。
- 复现位置：`harness/test_hidden.c::test_condvar_wait_signal`。
- 相关源码节选（该产物 `k_cond_signal` 与其调用的 `cond_waiter_to_lock`）：

```c
static void cond_waiter_to_lock(int w)
{
    int lk = g_th[w].p_lock;
    if (lk >= 0 && lk < K_MAX_LOCKS && g_lk[lk].used) {
        lq_remove(&g_lk[lk], w);
        lq_push_front(&g_lk[lk], w);
    }
    ready_wake(w);                    /* 直接置 READY，与锁是否移交无关 */
}

int k_cond_signal(int cond)
{
    int w;
    if (!cond_valid(cond))
        return 0;
    if (g_cv[cond].wait_len == 0)
        return 0;

    w = cq_remove_front(&g_cv[cond]);
    cond_waiter_to_lock(w);
    return 0;
}
```

该产物的 `k_cond_wait` 重试路径检查 `g_lk[lock].owner == g_cur`，不是则重新置 BLOCKED 并返回 `K_PENDING`。

### P036
- 事实：与 P035 同一产物（`seed=4`）。
- 可见测试：PASS。隐藏套件原始输出：见 P035（隐藏套件的 broadcast 测试在该产物上**通过**；本条由探针报出）。
- 探针 FAIL 行：见 P035（本条对应 `cond_broadcast_wakes_the_rest` 与 `cond_wakeup_order_is_fifo`）。
- 复现位置：`harness/probe_edges.c` 的 `cond_broadcast_wakes_the_rest` / `cond_wakeup_order_is_fifo`。
- 相关源码节选（该产物 `k_cond_broadcast`）：

```c
int k_cond_broadcast(int cond)
{
    int n, i, batch[K_MAX_THREADS];
    if (!cond_valid(cond))
        return 0;
    n = g_cv[cond].wait_len;
    if (n == 0)
        return 0;

    for (i = 0; i < n; i++)
        batch[i] = g_cv[cond].wait[i];
    g_cv[cond].wait_len = 0;

    /* Prepend oldest last so the final order stays FIFO. */
    for (i = n - 1; i >= 0; i--)
        cond_waiter_to_lock(batch[i]);    /* 见 P035：lq_push_front + ready_wake */
    return 0;
}
```

## 7. 与隐藏套件/探针的对应（参考）

- 隐藏套件 `condvar_wait_signal` 覆盖：等待者阻塞、signal 恰好唤醒等待最久者、**被唤醒者返回时持有锁**、无等待者时 signal 是无操作。
- 隐藏套件 `condvar_broadcast_and_order` 覆盖：broadcast 唤醒全部且保持 FIFO 相对顺序、**signal 后持有者释放才轮到**、等待者不得丢失唤醒。
- 探针相关 check 的原始断言（节选，来自 `probe_edges.c`）：

```c
/* 两个等待者按 FIFO 阻塞在同一 cond 上（同一把锁、由非等待线程释放） */
CHECK("cond_signal_wakes_only_one",      (k_cond_signal(cv) == 0) && (k_run(40) >= 0) && g_order_n == 1);
CHECK("cond_broadcast_wakes_the_rest",   (k_cond_broadcast(cv) == 0) && (k_run(40) >= 0) && g_order_n == 2);
CHECK("cond_wakeup_order_is_fifo",        g_order_n == 2 && g_order[0] == 100 + g_tids[0] && g_order[1] == 100 + g_tids[1]);
CHECK("cond_waiter_owns_lock_on_return",  g_violation == 0);
```

（`g_order` 记录等待者跨过"返回时持有锁"检查的顺序；`g_violation` 在返回时未持有锁时置位。）

## 8. 计算方式

```bash
python3 compute_coding_agreement.py --coder1 <编码者A的表> --coder2 own_case_allocator/cases_coderB_kernel.csv
```

关键字段：`technical_mechanism`（本批预期取值涉及 `lost_wakeup`、`state_machine_error`）、`runtime_manifestation`（`hang`、`wrong_output`、`silent_error`）、`generation_root_cause`、`test_escape_reason`、`trigger_condition`、`detection_method`、`repair_type`。
