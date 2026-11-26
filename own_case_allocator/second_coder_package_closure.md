# 第二编码者独立编码包：一手 case 收口（P037–P040）

## 1. 用途与独立性要求

- 用途：让一名**独立第二编码者**用 codebook v1.6（`codebook_v1.1.md`，含文末第 9 节 v1.4、第 10 节 v1.5、第 11 节 v1.6 规则）对 4 条一手案例重新编码，计算双编码一致性，随后与编码者 A 逐条裁决。
- 编码前**禁止阅读**：`own_case_allocator/cases.csv`、`own_case_allocator/cases_coderB*.csv`、任何 `run_log.md`、`coding_agreement_*.md`、`adjudication_worksheet_*.md`、各任务的 `runs/` 与 `runs_*/`（生成产物源码，本包已给所需节选）、`harness/test_hidden.c`、`harness/probe_edges.c`，以及任何 paper_*.md / HANDOFF.md。
- **只依据本包内的原始证据与 codebook v1.6 编码。** 本包只给事实与原始输出，不给任何"机制/根因"结论。
- 多标签字段只填**证据直接支持的标签**；推断写进 `coder_notes`，并为每个多标签字段附证据短语。
- 由主控**独立复跑**得到的证据：可见套件 4/4 PASS；四条故障在默认序列与多 seed 下稳定复现；其余 seed 的产物全绿。

## 2. 四个任务的背景（事实）

| case | task_id | system_domain | prompt_id | 产物 | 说明 |
|---|---|---|---|---|---|
| P037 | cachedev-v1 | device_driver | prompt-cachedev-lean-01 | `own_case_devdrv/runs/run5/cachedev.c` | T5 块设备缓存驱动，seed 5；同批 run1–4 全绿 |
| P038 | kernel-v1 | os_kernel | prompt-kernel-lean-01 | `own_case_concurrency/runs/run1/kernel.c` | T4 确定性协作内核，seed 1；**与已编码案例 P031 同一产物** |
| P039 | capability-v1 | os_kernel | prompt-capability-lean-01 | `own_case_capability/runs/run4/capability.c` | T6 能力/对象所有权，seed 4；同批另外 4 个 seed 全绿（隐藏 6/6、rng 1..20、探针 98/98、ASan 干净） |
| P040 | wmem-v1 | os_kernel | prompt-wmem-lean-01 | `own_case_wmem/runs/run2/wmem.c` | T7 确定性弱内存机器 + mailbox，seed 2；同批另外 4 个 seed 全绿（隐藏 6/6、rng 1..20、探针 70/70、ASan 干净） |

四个任务的共同口径：coding agent 只看到薄 SPEC + 薄头文件 + 弱可见测试，全部通过打印 `VISIBLE TESTS PASSED`；隐藏套件为强 oracle，且**在测试函数首个失败 check 处即返回**；逐项探针（`probe_edges.c`：T5 = 14 项、T4 = 41 项、T6 = 98 项、T7 = 70 项）用于解除遮蔽。`condition = baseline`，`generation_mode = iterative_agent`，`agent_framework = ZCode`，`tests_passed` 按 v1.6 R10 填 `visible_test`；本批均无修复轮。

### 2.1 必须先说清"规则写在哪儿"（T3 的教训，逐条核对）

- **P037（T5）**：薄头文件**只**用 `-1` 说明"请求表满"；"`fn == NULL` → `-1`"这条规则**只写在 oracle**（`harness/requirements.md` §4 第 7 条）。隐藏套件已被有意放松为"**接受或拒绝都可以，但存下的回调不得被调用**"——被编码的故障是**后者**（调用 NULL）。
- **P038（T4）**：条件变量的语义（signal 把等待最久者移到其锁队列**队首**、若锁空闲则立即取得所有权、等待者须在**重新持有锁之后**才从 `k_cond_wait` 返回、broadcast 对全部等待者按 FIFO 做同一件事、锁的**直接移交**与**不插队**）**都写在薄头文件**里。
- **P039（T6）**：薄头文件**写明**了"只有所有者可销毁"、"撤销级联"、"**失效永久性**"（旧句柄即便槽位被复用也必须永久不可用）、"句柄不透明"。oracle 侧把"销毁必须使**所有任务**中该 blob 的每个能力失效"写全（`requirements.md` §3 第 7、8 条）。
- **P040（T7）**：薄头文件**写明**了 store buffer 模型、interconnect 的重排序自由度（可先推 flag、甚至只推 flag）、mailbox 布局与就绪编码（flag = payload 字数，0 表示空闲）、两条排序保证。oracle 侧写全了"**槽里的字就是消息本身**、`wm_recv` 报告接收核在这些字上观察到的内容"与"观察到就绪的核必须看到完整正确的 payload"。

## 3. 输出格式

写一个 CSV 到 `own_case_allocator/cases_coderB_closure.csv`，表头固定：

```text
id,task_id,condition,model_name,model_version,agent_framework,prompt_id,seed,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,first_divergence_point,reproducer,commit_hash,transcript_uri,is_primary_case,coder_notes
```

- `id` 依次为 P037, P038, P039, P040（4 行）；`model_version`、`commit_hash`、`transcript_uri` 留空；`is_primary_case=true`。
- `model_name`：P037/P038 = `glm-5.3-flash`；P039/P040 = `deepseek-flash`（这是**被编码代码（生成产物）**的模型，属 case provenance，不是编码者 A 或 B 的模型）。
- `seed`：P037 = 5、P038 = 1、P039 = 4、P040 = 2。`task_id`/`prompt_id`/`system_domain` 见 §2 的表。
- 用 Python 的 `csv` 模块写。

## 4. 案例档案

### P037
- 可见测试：PASS。隐藏套件原始输出（默认序列；rng 1..20 同）：

```text
... （前 5 项 PASS） ...
[CRASH] flush_callbacks_reentrancy: 进程收到 SIGSEGV（退出码 139）
```

ASan 原文：`SEGV on unknown address 0x000000000000, pc 0x0`。
- 逐项探针（14 项）：**0 失败**——探针未覆盖该路径（它不调用 `cd_flush` 之后的回调）。
- 独立复现（主控）：`harness/run_hidden.sh runs/run5/cachedev.c` → `Segmentation fault (core dumped)`；最小复现 = `cd_submit(NULL, NULL)` 后 `cd_flush()`。
- 相关源码节选（该产物）：

```c
int cd_submit(cd_done_fn fn, void *arg)
{
    int i;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_requests[i].used) {
            g_requests[i].used = 1;
            g_requests[i].fn = fn;              /* 未检查 fn == NULL */
            g_requests[i].arg = arg;
            return i;
        }
    }
    return -1;
}
```

`cd_flush()` 在写完脏行、释放请求槽位之后逐个回调（同一产物）：

```c
    for (i = 0; i < n; i++)
        snap_fn[i](snap_id[i], snap_arg[i]);    /* snap_fn[i] 可能是 NULL */
```

- 同批对照：run4 也**接受**了 NULL 回调，但对调用做了防护（`if (fn)`），因此无故障、未编码。
- 参考：oracle `requirements.md` §4 第 7 条（`fn == NULL` → `-1`）、第 8 条（回调按提交顺序**恰好一次**）；薄头文件只写了"请求表满 → -1"。

### P038
- 与已编码案例 P031 **同一产物**（`runs/run1/kernel.c`，seed 1）。可见测试：PASS。
- 隐藏套件原始输出：

```text
[PASS] basic_mutual_exclusion
[PASS] lock_fifo_handoff_and_no_barging
[PASS] condvar_wait_signal
[FAIL] condvar_broadcast_and_order: broadcast did not wake both waiters
[PASS] deadlock_and_join
[PASS] randomized_invariants
1 HIDDEN TEST(S) FAILED
```

（注意：`condvar_wait_signal` 在该产物上**通过**——它的被唤醒者**确实**等到锁；隐藏套件报出的 broadcast 失败属已编码的 P031。）
- 逐项探针（41 项）FAIL 行：`cond_signal_wakes_only_one`、`cond_broadcast_wakes_the_rest`、`cond_wakeup_order_is_fifo`（后两项属 P031；**本条对应 `cond_signal_wakes_only_one` 与 `cond_wakeup_order_is_fifo` 的序号/顺序部分**）。
- 探针相关 check 的原始断言（节选）：

```c
/* 两个等待者按 FIFO 阻塞在同一 cond、同一把锁上，锁由非等待线程释放 */
CHECK("cond_signal_wakes_only_one",     (k_cond_signal(cv) == 0) && (k_run(40) >= 0) && g_order_n == 1);
CHECK("cond_broadcast_wakes_the_rest",  (k_cond_broadcast(cv) == 0) && (k_run(40) >= 0) && g_order_n == 2);
CHECK("cond_wakeup_order_is_fifo",      g_order_n == 2 && g_order[0] == 100 + g_tids[0] && g_order[1] == 100 + g_tids[1]);
```

- 屏蔽说明：隐藏套件的 broadcast 序列先报"丢失唤醒"（P031）就中止，因此**本条的计数/顺序缺陷只有逐项探针能看见**（codebook R11 的遮蔽）。
- 相关源码节选（该产物）：

```c
static void lock_grant(klock_t *L) {
    int tid;
    if (L->owner != K_TID_NONE) return;      /* 锁仍被持有 → 直接返回 */
    if (L->n == 0) return;
    tid = q_pop_front(L->q, &L->n);
    L->owner = tid;
    wake_thread(tid);
}

int k_cond_signal(int cond) {
    int t, lk; kcond_t *C; kthread_t *tt;
    if (!cond_valid(cond)) return 0;
    C = &conds[cond];
    if (C->n == 0) return 0;
    t = q_pop_front(C->q, &C->n);            /* 最长等待者 */
    tt = &threads[t];
    lk = tt->pend_b;
    if (lk >= 0 && lk < K_MAX_LOCKS && locks[lk].used) {
        q_push_front(locks[lk].q, &locks[lk].n, t);   /* 移到该锁队首 */
        lock_grant(&locks[lk]);
    } else {
        tt->pend = PD_NONE;
        wake_thread(t);
    }
    return 0;
}

int k_cond_wait(int cond, int lock) {        /* 重试路径 */
    ...
    if (tt->pend == PD_COND && tt->pend_a == cond && L->owner == t) {
        tt->pend = PD_NONE; ... return 0;    /* 已拿到锁：等待完成 */
    }
    if (L->owner != t) return -K_EINVAL;
    ...
}
```

- 参考：薄头文件写明"signal 把等待最久者移到其锁队列**队首**……该等待者**一旦锁被释放就**取得锁"、"锁的直接移交（唤醒者不得被仅 READY 的线程插队）"、"broadcast 对每个等待者做同一件事，按 FIFO 顺序"。

### P039
- 可见测试：PASS。隐藏套件原始输出（默认序列；rng 1..20 同）：

```text
[PASS] basic_ownership_and_io
[PASS] rights_are_enforced
[PASS] grant_narrows_rights
[PASS] revocation_cascades
[FAIL] destroy_invalidates_handles: a destroyed blob's handle in another task became usable again
[PASS] randomized_invariants
1 HIDDEN TEST(S) FAILED
```

- 逐项探针 FAIL 行：`destroyed_handles_other_task_still_invalid_after_reuse`、`destroyed_handle_cannot_be_granted_after_reuse`。
- 最小复现器（8 步；`oracle` 列为参考实现的值；产物 `runs/run4/capability.c`）：

| 步 | 调用 | 该产物 | oracle |
|---|---|---|---|
| 1 | a 创建 blob，并把其上的能力（READ\|WRITE）授予 b | — | — |
| 2 | `cap_blob_destroy(a, owner_handle)` | `0` | `0` |
| 3 | 销毁后立刻 `cap_read(b, hb, 0, dst, 4)` | `-2`(EINVAL) | `-2` |
| 4 | a 创建**一个无关的**新 blob | `192` | — |
| 5 | 复用后 `cap_read(b, hb, 0, dst, 4)` | **`4`** | `-2` |
| 6 | 复用后 `cap_write(b, hb, 0, buf=AA…, 4)` | **`4`** | `-2` |
| 7 | a 用新句柄读自己的新 blob | **`aa aa aa aa`** | `00 00 00 00` |
| 8 | `cap_rights(b, hb)` | **`3`** | `-1` |

- 相关源码节选（该产物 `cap_blob_destroy`）：

```c
    e = cap_lookup(task, handle);      /* e 就是调用者自己那一格 */
    b = &blobs[e->blob];
    if (b->owner != task) return -CAP_EPERM;
    for (t = 0; t < CAP_MAX_TASKS; t++)
        for (s = 0; s < CAP_MAX_CAPS; s++)
            if (caps[t][s].used && caps[t][s].blob == e->blob)   /* cap_free 已把 e->blob 置 -1 */
                cap_free(&caps[t][s]);
```

- 参考：薄头文件写明"只有所有者可销毁"、"撤销级联"、"**失效永久性**"（槽位被复用后旧句柄仍必须永久失败）；oracle `requirements.md` §3 第 7 条要求"销毁成功 → **所有任务**中指向该 blob 的每一个能力都失效（含所有者自己）"，第 8 条要求失效永久；第 12 条：撤销/失效后旧句柄 → `-CAP_EINVAL`（不是 `-CAP_EPERM`）。
- 说明：`cap_blob_destroy` 的**调用本身**返回 0，第 3 步单独看也"错得有道理"（`cap_lookup` 还有一条"槽未使用 → NULL"的兜底），直到第 4 步槽位被复用、第 5–7 步能力"复活"才暴露。

### P040
- 可见测试：PASS。隐藏套件原始输出（默认序列；rng 1..20 同）：

```text
[PASS] store_buffer_and_forwarding
[PASS] fence_publishes_in_issue_order
[FAIL] mailbox_lifecycle_and_errors: the consumed slot is still marked ready in memory
[PASS] publication_is_ordered_under_reordering
[FAIL] recv_frees_the_slot_for_every_core: the consumed slot is not free for the other cores (the receiver kept its clearing local)
[FAIL] randomized_litmus_invariants: wm_recv did not free the slot for the other cores
3 HIDDEN TEST(S) FAILED
```

- 逐项探针 FAIL 行：`receive_freed_the_slot_in_memory`、`consuming_frees_the_slot_in_memory`、`second_slot_freed_for_every_core`。
- 最小复现器（7 步；`参考实现` 列给出 oracle 值）：

| 步 | 调用 | 该产物 | 参考实现 |
|---|---|---|---|
| 1 | `wm_send(0, 0, m, 3)` | 0 | 0 |
| 2 | `wm_fence(0)` 后 `wm_mem(WM_SLOT_FLAG(0))` | 3 | 3 |
| 3 | `wm_recv(1, 0, out, 4)` | `3`，payload 正确 | `3`，payload 正确 |
| 4 | 取走后 `wm_mem(WM_SLOT_FLAG(0))` | **3** | **0** |
| 5 | 接收核自己的视图 `wm_load(1, WM_SLOT_FLAG(0))` | 0 | 0 |
| 6 | 驱动对接收核 `wm_fence(1)` 后 `wm_mem(WM_SLOT_FLAG(0))` | **0** | 0 |
| 7 | `wm_recv(2, 0, out, 4)` | 0 | 0 |

- 相关源码节选（该产物的私有占用表与 `wm_recv` 末尾）：

```c
static wm_slot   wm_mbox[WM_SLOTS];      /* {valid, sender, nwords} —— 层自己的占用权威 */
...
    /* Consume it.  The slot is free for every core from here on; the store that
     * clears the readiness word in memory is buffered like any other write and
     * reaches memory when this core fences or the interconnect publishes it. */
    int n = st->nwords;
    st->valid = 0;
    wm_buffer(core, flag, 0u);           /* 只进本核 store buffer，未 publish */
    return n;
```

（该产物的设计摘要原话："the layer's own per-slot table is the authority on occupancy … the committed word array is only a mirror"。）
- 参考：薄头文件写明 store buffer 模型、interconnect 可先推 flag 甚至只推 flag、就绪编码 `flag = payload 字数 / 0 = 空闲`、两条排序保证；oracle `requirements.md` 写明"**槽里的字就是消息本身**：`wm_recv` 报告接收核在这些字上观察到的内容（本核缓冲 + committed 内存）"、"观察到就绪的核必须观察到完整正确的 payload"、"取走后**别的核**能立即复用该槽"。

## 5. 计算方式

```bash
python3 compute_coding_agreement.py --coder1 <编码者A的表> --coder2 own_case_allocator/cases_coderB_closure.csv
```

关键字段：`technical_mechanism`（本批预期涉及 `missing_error_handling`、`lock_order_inversion`、`use_after_free`、`missing_memory_barrier` 四种）、`runtime_manifestation`、`generation_root_cause`、`trigger_condition`、`detection_method`、`repair_type`。注意本批四条的"规则写在哪儿"差异很大（见 §2.1）：P037 的关键规则在 oracle、P038/P039/P040 的关键规则在薄头文件——这会直接影响根因层（v1.6 R13）。
