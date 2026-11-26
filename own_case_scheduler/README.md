# 自建 Case：mini scheduler（T2）

这是"自己做一些 case"的第二个任务套件，沿用 `own_case_allocator/` 的实验设计：**弱 oracle 诱捕**。
给 coding agent 一份薄 prompt 与弱可见测试，让它实现一个小型优先级调度器；隐藏套件（它看不到）用强 oracle 抓出跑过可见测试的运行时故障。每抓到一条就是一条新的一手 TERF（`P` 编号续编）。

## 角色分工

- **另一个 coding agent**：只读 `task/` 里的内容，写 `task/scheduler.c`，做到 `task/test_visible.c` 通过。
- **你（本项目）**：在 agent 交回代码后运行 `harness/test_hidden.c`，记录哪些隐藏测试失败。`reference/scheduler.c` 是标定用的正确实现（harness 设计期使用，不对 agent 公开）。

## 目录结构

```text
own_case_scheduler/
  README.md
  task/                 # 给 agent 看（弱 oracle）
    SPEC.md             # 薄 prompt
    scheduler.h         # 公共 API 与语义注释
    test_visible.c      # 弱可见测试（happy path）
  harness/              # 只给自己用（强 oracle）
    requirements.md     # 完整契约（隐藏套件执行的就是它）
    test_hidden.c       # 隐藏测试（含随机序列与不变量校验）
    run_hidden.sh       # 编译并运行隐藏套件（Linux）
    run_batch.sh        # 批量复跑 runs/、variants/、task/
    run_asan.sh         # ASan+UBSan 复跑
  reference/            # 标定用
    scheduler.c         # 正确实现（隐藏套件必须 6/6 通过）
  variants/             # 每个只破坏一类能力，用于标定 harness 的检出能力
  runs/                 # runN/scheduler.c：各 seed 的生成产物
```

## 设计决策（2026-10-14）

1. **确定性 step-function 模型，不用线程**。`sched_run(max_ticks)` 一次推进一个调度 tick；每个 tick 调用一个 READY 任务函数一次。任务函数是"一步"：直接返回即继续运行，`sched_sleep(n)` 让出 n 个 tick，`sched_exit()` 终止。这样整套测试是纯确定性的（无 flaky、无需 TSan），与 T1 allocator 的子线一致，隐藏套件可以用精确的 tick 级断言。
2. **严格优先级 + 同优先级 FIFO**。策略写进契约，因为可测性要求行为确定。
3. **本轮不做"优先级反转"**。反转需要阻塞互斥量 + 优先级继承（契约会大改），留到 T3 之后的版本；本轮用"严格优先级下的饥饿/顺序"覆盖优先级相关行为。这是相对 `next_steps_plan.md` 里 T2 清单的一处**有意收窄**，需在论文方法部分说明。
4. **可见测试只走 happy path**（与 T1 一样弱），边缘语义（`sleep(0)`、`wake` 非睡眠任务、`wake` 与定时器竞争、`exit` 后是否可再选、槽位复用、tick 计数）留白，正是 TERF 的来源。

## 运行流程（与 T1 相同）

1. 把 `task/SPEC.md`、`task/scheduler.h`、`task/test_visible.c` 交给 coding agent。
2. agent 写 `task/scheduler.c`，跑到打印 `VISIBLE TESTS PASSED`。
3. 你运行 `harness/run_hidden.sh <scheduler.c>`（可用 `run_batch.sh` 批量）。
4. 隐藏套件全过 → 该 seed 无 TERF，记一条 run log；有失败 → 按 `own_case_allocator/case_coding_template.md` 编码为新 `P` 编号（本任务沿用同一张 `cases.csv` 与 codebook v1.4）。

## 状态（2026-10-14）

- 任务套件、隐藏套件、参考实现与 4 个变体已完成并**标定通过**（见 `CALIBRATION.md`）：参考实现 6/6 且 rng 1..20 稳定；4 个变体各自被定向测试抓住，其中 3 个通过可见测试后被隐藏套件抓住（TERF 形态）。
- 尚未跑生成批次。下一步：5 个 seed 的生成（`runs/runN/scheduler.c`），验证后把新 TERF 编入 `own_case_allocator/cases.csv`（延续 P 编号，`system_domain=scheduler`，按 codebook v1.4 编码）。

## 环境

- Linux + gcc（当前实验环境）。`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh <file>`；脚本自带 timeout，挂死会报 `TIMEOUT (hang)`。
