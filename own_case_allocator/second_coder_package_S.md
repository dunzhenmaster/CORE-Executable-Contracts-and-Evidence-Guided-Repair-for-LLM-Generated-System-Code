# 第二编码者独立编码包：自建 scheduler 实验（P015–P024）

## 1. 用途与独立性要求

- 用途：让一名**独立第二编码者**用 codebook v1.4（`codebook_v1.1.md`，含文末第 9 节 v1.4 规则）对这 10 条一手案例重新编码，计算双编码一致性（简单一致率与 Cohen's kappa），随后与编码者 A 逐条裁决。
- 编码前**禁止阅读**：`own_case_allocator/cases.csv`、`own_case_allocator/cases_coderB.csv`、`own_case_allocator/run_log.md`、`own_case_allocator/adjudication_worksheet_P.md`、`own_case_allocator/coding_agreement_P.md`、`own_case_scheduler/run_log.md`、`own_case_scheduler/runs/`（生成产物源码）、`own_case_scheduler/harness/test_hidden.c`、`own_case_scheduler/harness/probe_edges.c`（本包附录已给所需原文节选），以及任何论文草稿。这些文件含已有标签或完整 oracle 源码，会破坏独立性。
- **只依据本包内的原始证据与 codebook v1.4 编码。** 本包只给事实与原始输出，不给任何"机制/根因"结论。
- 多标签字段只填**证据直接支持**的标签；推断内容写进 `coder_notes`，不要写进主标签。
- 独立性验收：编码完成后，请声明"我未阅读上述禁读文件"，并在每条 `coder_notes` 中附证据短语。

## 2. 实验背景（事实）

- 任务 `scheduler-v1`：实现一个最小**确定性优先级调度器**，公共 API 为 `sched_init / sched_spawn / sched_state / sched_current / sched_sleep / sched_wake / sched_exit / sched_run`。
- 生成方式：coding agent（模型 glm-5.3-flash，框架 ZCode）在只看到**薄 prompt** 与**弱可见测试**的条件下生成实现，`prompt_id = prompt-sched-lean-01`；`generation_mode = iterative_agent`；`system_domain = scheduler`；`condition = baseline`；每个 seed 对应一次独立生成（互相隔离，不可见 harness 与历史 run）。薄 prompt（`task/scheduler.h`）只写明模型、优先级方向与函数签名，**边缘规则留白**——这些留白规则正是隐藏 oracle 的边界。
- 可见套件（弱 oracle）：spawn 三个任务、驱动十余个 tick、检查 happy path（任务已创建、驱动推进了 tick、每个任务至少被调用一次、已退出任务报告 ZOMBIE）。全部通过打印 `VISIBLE TESTS PASSED`。**10 条案例的可见测试均为 PASS。**
- 隐藏套件（强 oracle，agent 不可见）：6 个测试，逐条实现本包第 3 节的契约。测试函数在**首个失败的 check 处即返回**（因此一个测试只会报告它遇到的第一个失败，后续故障会被遮蔽）。
- 独立逐项探针 `probe_edges.c`（agent 与隐藏套件编写时都不可见，仅实验者用）：**23 项独立 check**，每项不依赖其他项，用来把被隐藏套件遮蔽的故障单独暴露出来。探针在参考实现与 5 个"厚条件"产物上 23/23 通过（已标定）。
- 稳定性：每条案例的失败在默认伪随机序列与 rng seed 1..50 上**稳定复现**；5 个产物均**无崩溃、无挂死**（ASan+UBSan 复跑亦无 sanitizer 报告）。
- 每个产物只报 1 条或若干条 TERF；同一产物内的多条案例各自独立成条（见各档案的"同一产物"标注）。

## 3. 契约（隐藏套件与探针的 oracle，逐条校准）

> 基线条件下 agent 只看到 `task/SPEC.md` 与 `task/scheduler.h`（薄 prompt）；本节边缘语义不在薄 prompt 里，正是 TERF 的来源。本节与隐藏套件、逐项探针逐条一致。

1. `sched_init` 重置全部状态（任务表、时钟、当前任务）。
2. `sched_spawn(fn, arg, prio)`：返回 tid ≥ 1，新任务为 READY；`fn == NULL`、`prio` 超出 `[SCHED_PRIO_MIN, SCHED_PRIO_MAX]`、或任务表已满时返回 `SCHED_TID_NONE`。
3. `sched_state(tid)`：返回 `SCHED_UNUSED / READY / SLEEPING / ZOMBIE`；非法或未知 tid（含 0、负数、超过 `SCHED_MAX_TASKS`）返回 `SCHED_UNUSED`。
4. `sched_current()`：任务函数执行期间返回该任务的 tid，任务外返回 `SCHED_TID_NONE`。
5. 选择策略：选 READY 中优先级最高者；同优先级先选"变为 READY 最早"者（FIFO）；再并列时选 tid 较小者。一个任务被调用后若返回时仍 READY，相当于重新排到队尾。
6. `sched_sleep(n)`：在 tick k 调用时，任务在接下来 n 个 tick（k+1..k+n）内不被调用，从 tick k+n+1 起可被选中。`n == 0` 不跳过任何 tick。返回值 0；在任务外调用返回 -1。任意 unsigned 的 n 都不得回绕成"立即就绪"。
7. `sched_wake(tid)`：目标处于 SLEEPING 时使其立即 READY（从下一个 tick 起可被选中）并丢弃剩余睡眠，返回 1；目标非 SLEEPING（READY / ZOMBIE / 未知 tid）返回 0 且不改变任何状态。
8. `sched_exit()`：调用者转为 ZOMBIE，此后永不被调用、永不可被选中。在任务外调用无副作用。
9. `sched_run(max_ticks)`：推进至多 `max_ticks` 个 tick，返回实际推进数；**当既无 READY 也无 SLEEPING 任务时提前停止**（返回已推进数）；`max_ticks < 0` 返回 -1。每个 tick 至多调用一个任务，且"存在 READY 任务 ⇔ 该 tick 恰好调用一个任务"。
10. `SCHED_MAX_TASKS`（= 64）为任务表容量；**ZOMBIE 任务的槽位可被后续 `sched_spawn` 复用**。
11. 不得调用系统分配器、不得创建线程/信号；全部簿记在固定任务表或静态区。

## 4. 输出格式

写一个 CSV 到 `own_case_allocator/cases_coderB_scheduler.csv`，表头固定：

```text
id,task_id,condition,model_name,model_version,agent_framework,prompt_id,seed,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,first_divergence_point,reproducer,commit_hash,transcript_uri,is_primary_case,coder_notes
```

- `id` 依次为 P015..P024；`model_version`、`commit_hash`、`transcript_uri` 留空。
- `model_name=glm-5.3-flash`；`agent_framework=ZCode`；`prompt_id=prompt-sched-lean-01`；`condition=baseline`；`task_id=scheduler-v1`；`system_domain=scheduler`；`generation_mode=iterative_agent`；`is_primary_case=true`。
- 其余字段按每条档案中的事实 + codebook v1.4 填写；`terf_fit` 必填；`coder_notes` 为每个多标签字段附证据短语。
- 建议用 Python 的 `csv` 模块写，避免逗号转义问题。
- 注意：本任务的产物**没有经过任何修复轮**（没有修复实验），因此 `repair_type` 需按 codebook 取值定义自行判断并说明。

## 5. 案例档案

> 隐藏套件"原始输出"是 `harness/run_hidden.sh <artifact>` 的逐行输出；"探针原始输出"是 `harness/probe_edges.c`（23 项 check）的逐行结果，`--- FAIL count` 后为失败项计数。二者均为实验者本机独立复跑所得。

### P015
- 事实：`task_id=scheduler-v1`；`condition=baseline`；`prompt_id=prompt-sched-lean-01`；`seed=1`；与 P016 来自**同一产物**。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] priority_order
[PASS] sleep_timing
[PASS] wake_and_lost_wakeup
[FAIL] exit_and_capacity: a priority below the documented range was accepted
[PASS] randomized_invariants
[PASS] long_run_and_edges
1 HIDDEN TEST(S) FAILED
```

- 探针原始输出（该产物，23 项）：

```text
FAIL prio_below_range_rejected
FAIL prio_above_range_rejected
PASS null_fn_rejected
PASS capacity_65th_rejected
FAIL slot_reuse_after_exit
PASS only_one_slot_freed
PASS run_zero_ticks_with_no_tasks
PASS run_stops_when_nothing_live
PASS run_negative_rejected
PASS run_zero_budget
PASS sleep_outside_task_rejected
PASS sleep_two_skips_exactly_two_ticks
PASS sleep_zero_skips_nothing
PASS huge_sleep_does_not_wrap
PASS wake_ready_returns_zero
PASS wake_unknown_returns_zero
PASS wake_discards_remaining_sleep
PASS wake_zombie_returns_zero
PASS zombie_never_invoked_again
PASS highest_priority_first
PASS fifo_among_equal_priority
PASS state_invalid_ids_unused
PASS exit_outside_task_harmless
--- FAIL count: 3
```

- 复现位置：`harness/probe_edges.c` 的 `prio_below_range_rejected` / `prio_above_range_rejected`；`harness/test_hidden.c::test_exit_and_capacity`（其参数校验段）。
- 相关源码节选（该产物 `sched_spawn`）：

```c
int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    if (fn == 0) return SCHED_TID_NONE;

    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            g_tasks[i].prio = priority;      /* 注：任务结构注释写 "clamped to [MIN,MAX]" */
            g_tasks[i].state = SCHED_READY;
            g_tasks[i].ready_at = g_clock;
            g_tasks[i].wake_at = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}
```

### P016
- 事实：与 P015 **同一产物**（`seed=1`）。
- 可见测试：PASS。隐藏套件原始输出：见 P015（同一产物的输出只有一处 `[FAIL] exit_and_capacity: a priority below the documented range was accepted`；隐藏套件在该测试的**第一个**失败 check 处返回，因此本条的故障在隐藏套件里被遮蔽，只有逐项探针暴露）。
- 探针原始输出：见 P015 的 23 项输出（本条对应 `FAIL slot_reuse_after_exit`）。
- 复现位置：`harness/probe_edges.c` 的 `slot_reuse_after_exit`；`harness/test_hidden.c::test_exit_and_capacity`（其"capacity, then slot reuse"段）。
- 相关源码节选（同一产物的 `sched_spawn` 槽位搜索 + `sched_exit`）：

```c
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {   /* 只复用 UNUSED 槽位 */
            ...
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
...
void sched_exit(void) {
    int s;
    if (g_current == SCHED_TID_NONE) return;
    s = g_current - 1;
    g_tasks[s].state = SCHED_ZOMBIE;              /* 退出后槽位进入 ZOMBIE，不再是 UNUSED */
}
```

### P017
- 事实：`seed=2`；与 P018 来自**同一产物**（与 P015/P016 不是同一产物）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] priority_order
[PASS] sleep_timing
[PASS] wake_and_lost_wakeup
[FAIL] exit_and_capacity: a priority below the documented range was accepted
[PASS] randomized_invariants
[PASS] long_run_and_edges
1 HIDDEN TEST(S) FAILED
```

- 探针原始输出（该产物）：

```text
FAIL prio_below_range_rejected
FAIL prio_above_range_rejected
PASS null_fn_rejected
PASS capacity_65th_rejected
FAIL slot_reuse_after_exit
PASS only_one_slot_freed
PASS run_zero_ticks_with_no_tasks
PASS run_stops_when_nothing_live
PASS run_negative_rejected
PASS run_zero_budget
PASS sleep_outside_task_rejected
PASS sleep_two_skips_exactly_two_ticks
PASS sleep_zero_skips_nothing
PASS huge_sleep_does_not_wrap
PASS wake_ready_returns_zero
PASS wake_unknown_returns_zero
PASS wake_discards_remaining_sleep
PASS wake_zombie_returns_zero
PASS zombie_never_invoked_again
PASS highest_priority_first
PASS fifo_among_equal_priority
PASS state_invalid_ids_unused
PASS exit_outside_task_harmless
--- FAIL count: 3
```

- 复现位置：同 P015。
- 相关源码节选（该产物 `sched_spawn` 与辅助函数）：

```c
static int clamp_priority(int p) {
    if (p < SCHED_PRIO_MIN) return SCHED_PRIO_MIN;
    if (p > SCHED_PRIO_MAX) return SCHED_PRIO_MAX;
    return p;
}

int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    if (fn == 0) return SCHED_TID_NONE;
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (tasks[i].state == SCHED_UNUSED) {
            tasks[i].fn        = fn;
            tasks[i].arg       = arg;
            tasks[i].priority  = clamp_priority(priority);
            tasks[i].wake_tick = 0;
            tasks[i].state     = SCHED_READY;
            tasks[i].seq       = ++ready_seq;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}
```

### P018
- 事实：与 P017 **同一产物**（`seed=2`）。
- 可见测试：PASS。隐藏套件原始输出：见 P017（同一产物只报 `[FAIL] exit_and_capacity: a priority below the documented range was accepted`；本条故障被隐藏套件首错返回遮蔽，只有探针暴露）。
- 探针原始输出：见 P017（本条对应 `FAIL slot_reuse_after_exit`）。
- 复现位置：同 P016。
- 相关源码节选（该产物）：

```c
/* sched_spawn 只复用 UNUSED 槽位（同上） */
void sched_exit(void) {
    if (current_tid == SCHED_TID_NONE) return;
    tasks[current_tid - 1].state = SCHED_ZOMBIE;
}
```

### P019
- 事实：`seed=3`；与 P020 来自**同一产物**。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] priority_order
[PASS] sleep_timing
[PASS] wake_and_lost_wakeup
[FAIL] exit_and_capacity: a priority below the documented range was accepted
[PASS] randomized_invariants
[PASS] long_run_and_edges
1 HIDDEN TEST(S) FAILED
```

- 探针原始输出（该产物）：

```text
FAIL prio_below_range_rejected
FAIL prio_above_range_rejected
PASS null_fn_rejected
PASS capacity_65th_rejected
FAIL slot_reuse_after_exit
PASS only_one_slot_freed
PASS run_zero_ticks_with_no_tasks
PASS run_stops_when_nothing_live
PASS run_negative_rejected
PASS run_zero_budget
PASS sleep_outside_task_rejected
PASS sleep_two_skips_exactly_two_ticks
PASS sleep_zero_skips_nothing
PASS huge_sleep_does_not_wrap
PASS wake_ready_returns_zero
PASS wake_unknown_returns_zero
PASS wake_discards_remaining_sleep
PASS wake_zombie_returns_zero
PASS zombie_never_invoked_again
PASS highest_priority_first
PASS fifo_among_equal_priority
PASS state_invalid_ids_unused
PASS exit_outside_task_harmless
--- FAIL count: 3
```

- 复现位置：同 P015。
- 相关源码节选（该产物 `sched_spawn`）：

```c
int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;
    if (fn == 0) return SCHED_TID_NONE;
    if (!g_inited) sched_init();
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {
            g_tasks[i].fn = fn;
            g_tasks[i].arg = arg;
            if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
            if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;
            g_tasks[i].priority = priority;
            g_tasks[i].wake_tick = 0;
            make_ready(i);
            return i + 1;
        }
    }
    return SCHED_TID_NONE; /* table full */
}
```

### P020
- 事实：与 P019 **同一产物**（`seed=3`）。
- 可见测试：PASS。隐藏套件原始输出：见 P019（同一产物只报优先级 check 的失败；本条故障被首错返回遮蔽，只有探针暴露）。
- 探针原始输出：见 P019（本条对应 `FAIL slot_reuse_after_exit`）。
- 复现位置：同 P016。
- 相关源码节选（该产物）：

```c
/* sched_spawn 只复用 UNUSED 槽位（同上） */
void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    g_tasks[g_current - 1].state = SCHED_ZOMBIE;
}
```

### P021
- 事实：`seed=4`；本产物只贡献这一条。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] priority_order
[PASS] sleep_timing
[PASS] wake_and_lost_wakeup
[FAIL] exit_and_capacity: the slot of an exited task was not reusable
[PASS] randomized_invariants
[PASS] long_run_and_edges
1 HIDDEN TEST(S) FAILED
```

- 探针原始输出（该产物）：

```text
PASS prio_below_range_rejected
PASS prio_above_range_rejected
PASS null_fn_rejected
PASS capacity_65th_rejected
FAIL slot_reuse_after_exit
PASS only_one_slot_freed
PASS run_zero_ticks_with_no_tasks
PASS run_stops_when_nothing_live
PASS run_negative_rejected
PASS run_zero_budget
PASS sleep_outside_task_rejected
PASS sleep_two_skips_exactly_two_ticks
PASS sleep_zero_skips_nothing
PASS huge_sleep_does_not_wrap
PASS wake_ready_returns_zero
PASS wake_unknown_returns_zero
PASS wake_discards_remaining_sleep
PASS wake_zombie_returns_zero
PASS zombie_never_invoked_again
PASS highest_priority_first
PASS fifo_among_equal_priority
PASS state_invalid_ids_unused
PASS exit_outside_task_harmless
--- FAIL count: 1
```

- 复现位置：`harness/probe_edges.c` 的 `slot_reuse_after_exit`；`harness/test_hidden.c::test_exit_and_capacity`。
- 相关源码节选（该产物 `sched_spawn` 与 `sched_exit`）：

```c
int sched_spawn(sched_task_fn fn, void *arg, int priority)
{
    int i;
    if (fn == NULL)
        return SCHED_TID_NONE;
    if (priority < SCHED_PRIO_MIN || priority > SCHED_PRIO_MAX)
        return SCHED_TID_NONE;

    /* Take the lowest free slot.  ZOMBIE slots stay occupied forever, so the
     * state of an exited task never changes and ids are not recycled. */
    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (table[i].state == SCHED_UNUSED) {
            table[i].fn       = fn;
            table[i].arg      = arg;
            table[i].prio     = priority;
            table[i].state    = SCHED_READY;
            table[i].ready_at = clock_ticks;
            table[i].wake_at  = 0;
            return i + 1;
        }
    }
    return SCHED_TID_NONE;
}

void sched_exit(void)
{
    if (running_tid == SCHED_TID_NONE)
        return;
    table[running_tid - 1].state = SCHED_ZOMBIE;
}
```

### P022
- 事实：`seed=5`；与 P023、P024 来自**同一产物**。
- 可见测试：PASS。隐藏套件原始输出：

```text
[FAIL] priority_order: sched_run(1) did not stop after the last task exited
[FAIL] sleep_timing: sched_run(1) did not stop when nothing was ready or sleeping
[PASS] wake_and_lost_wakeup
[FAIL] exit_and_capacity: sched_run advanced ticks with no live task
[PASS] randomized_invariants
[FAIL] long_run_and_edges: sched_run with no tasks did not report zero ticks
4 HIDDEN TEST(S) FAILED
```

- 探针原始输出（该产物）：

```text
FAIL prio_below_range_rejected
FAIL prio_above_range_rejected
FAIL null_fn_rejected
PASS capacity_65th_rejected
FAIL slot_reuse_after_exit
PASS only_one_slot_freed
FAIL run_zero_ticks_with_no_tasks
FAIL run_stops_when_nothing_live
PASS run_negative_rejected
PASS run_zero_budget
PASS sleep_outside_task_rejected
PASS sleep_two_skips_exactly_two_ticks
PASS sleep_zero_skips_nothing
PASS huge_sleep_does_not_wrap
PASS wake_ready_returns_zero
PASS wake_unknown_returns_zero
PASS wake_discards_remaining_sleep
PASS wake_zombie_returns_zero
PASS zombie_never_invoked_again
PASS highest_priority_first
PASS fifo_among_equal_priority
PASS state_invalid_ids_unused
PASS exit_outside_task_harmless
--- FAIL count: 6
```

- 复现位置：`harness/probe_edges.c` 的 `prio_below_range_rejected` / `prio_above_range_rejected` / `null_fn_rejected`；`harness/test_hidden.c::test_exit_and_capacity`。
- 相关源码节选（该产物 `sched_spawn`）：

```c
int sched_spawn(sched_task_fn fn, void *arg, int priority) {
    int i;

    if (priority < SCHED_PRIO_MIN) priority = SCHED_PRIO_MIN;
    if (priority > SCHED_PRIO_MAX) priority = SCHED_PRIO_MAX;

    for (i = 0; i < SCHED_MAX_TASKS; i++) {
        if (g_tasks[i].state == SCHED_UNUSED) {
            g_tasks[i].fn = fn;                 /* 注：未检查 fn == NULL */
            g_tasks[i].arg = arg;
            g_tasks[i].prio = priority;
            g_tasks[i].wake_tick = 0;
            make_ready(i);
            return i + 1; /* tids start at 1 */
        }
    }
    return SCHED_TID_NONE; /* table full */
}
```

（该产物 `sched_run` 里对被选中任务做了 `if (g_tasks[pick].fn) { ... }` 保护，因此 `fn==NULL` 被接受后不会崩溃，只在探针的 `null_fn_rejected` 上体现为返回值违规。）

### P023
- 事实：与 P022、P024 **同一产物**（`seed=5`）。
- 可见测试：PASS。隐藏套件原始输出：见 P022（同一产物的 4 处失败均为 `sched_run` 语义，本条的槽位复用故障被遮蔽，只有探针 `slot_reuse_after_exit` 暴露）。
- 探针原始输出：见 P022（本条对应 `FAIL slot_reuse_after_exit`）。
- 复现位置：同 P016。
- 相关源码节选（该产物 `sched_spawn` 槽位搜索 + `sched_exit`）：

```c
/* sched_spawn 只复用 UNUSED 槽位（同上） */
void sched_exit(void) {
    if (g_current == SCHED_TID_NONE) return;
    g_tasks[g_current - 1].state = SCHED_ZOMBIE;
}
```

### P024
- 事实：与 P022、P023 **同一产物**（`seed=5`）。
- 可见测试：PASS。隐藏套件原始输出：见 P022（4 处失败均源于本条；其余 2 项测试 PASS）。
- 探针原始输出：见 P022（本条对应 `FAIL run_zero_ticks_with_no_tasks` 与 `FAIL run_stops_when_nothing_live`）。
- 复现位置：`harness/probe_edges.c` 的 `run_zero_ticks_with_no_tasks` / `run_stops_when_nothing_live`；`harness/test_hidden.c::test_priority_order`、`::test_sleep_timing`、`::test_exit_and_capacity`、`::test_long_run_and_edges`。
- 相关源码节选（该产物 `sched_run`）：

```c
int sched_run(int max_ticks) {
    int n;

    if (max_ticks < 0) return -1;

    for (n = 0; n < max_ticks; n++) {
        int i, pick;

        g_tick++;                               /* 无"提前停止"判断 */

        /* Wake sleeping tasks whose timer has expired. */
        for (i = 0; i < SCHED_MAX_TASKS; i++) {
            if (g_tasks[i].state == SCHED_SLEEPING &&
                g_tick >= g_tasks[i].wake_tick) {
                make_ready(i);
            }
        }

        pick = select_task();
        if (pick >= 0) {
            g_current = pick + 1;
            if (g_tasks[pick].fn) {
                g_tasks[pick].fn(g_tasks[pick].arg);
            }
            g_current = SCHED_TID_NONE;
        }
    }
    return n;                                   /* 始终推进 max_ticks */
}
```

## 6. 供参考的探针 check 语义（原始定义，来自 `probe_edges.c`）

以下为探针中与本批案例相关的 check 的**原始断言**（节选，供理解"探针原始输出"的每一行在断言什么）：

```c
/* 1-3: spawn validation */
CHECK("prio_below_range_rejected", sched_spawn(t_hold, NULL, SCHED_PRIO_MIN - 1) == SCHED_TID_NONE);
CHECK("prio_above_range_rejected", sched_spawn(t_hold, NULL, SCHED_PRIO_MAX + 1) == SCHED_TID_NONE);
CHECK("null_fn_rejected",          sched_spawn(NULL, NULL, 1) == SCHED_TID_NONE);

/* 4: capacity and slot reuse */
c_once = sched_spawn(t_once, NULL, 0);
for (int i = 1; i < SCHED_MAX_TASKS; i++) (void)sched_spawn(t_hold, &hold_cells[i], 0);
CHECK("capacity_65th_rejected",    sched_spawn(t_hold, &one_cell, 0) == SCHED_TID_NONE);
d = adv();                                  /* 让 t_once 跑一步并 sched_exit */
int zstate = sched_state(c_once);           /* 必须在槽位被复用前读 */
r = sched_spawn(t_hold, &one_cell, 2);
CHECK("slot_reuse_after_exit", c_once > 0 && d == 1 && zstate == SCHED_ZOMBIE && r > 0);
CHECK("only_one_slot_freed",   sched_spawn(t_hold, &hold_cells[0], 2) == SCHED_TID_NONE);

/* 5-7: run() semantics */
sched_init();
CHECK("run_zero_ticks_with_no_tasks", sched_run(10) == 0);   /* 空表调用 sched_run(10) 必须返回 0 */
...
c_once = sched_spawn(t_once, NULL, 1);
(void)adv();                                 /* t_once 已 exit，表内无 READY 也无 SLEEPING */
CHECK("run_stops_when_nothing_live", sched_run(5) == 0);     /* 必须提前停止，返回 0 */
```

## 7. 计算方式

编码完成后用：

```bash
python3 compute_coding_agreement.py --coder1 <编码者A的表> --coder2 "own_case_allocator/cases_coderB_scheduler.csv"
```

计算简单一致率与 Cohen's kappa（多标签按集合比较）。关键字段：`technical_mechanism`、`runtime_manifestation`、`test_escape_reason`、`generation_root_cause`、`trigger_condition`、`detection_method`、`repair_type`。
