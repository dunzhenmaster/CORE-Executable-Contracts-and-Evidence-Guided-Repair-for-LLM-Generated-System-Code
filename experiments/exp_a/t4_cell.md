# A 的缺失格子：完整契约 + 普通判定器（T4）

日期：2026-10-29。目的：把 RQ6 的 2×2 补全。缺的是“完整契约 + 普通（非 CORE）判定器”这一格；
T3 在 CORE 下 5/5（任何判定器都过），T6 的普通判定器已在实验 B 做过案例，T4 是唯一在 round 0
有失败的 task（0/5），所以在这一格上做配对测量。

## 1. 设计

- 重新生成 5 个 T4 完整契约产物（`rq6/prompts/core.md`，只给 `contract.md` + `task/` 三件套，
  不给隐藏套件），每个产物只迭代到可见测试通过；**round 0 冻结、不修复**。
  源码在 `t4_round0/run1..5/kernel.c`，hash 见 `t4_cell.csv`。
- CORE 判定器：隐藏 6 条 + seed 1..20 + 41 项探针 + ASan/UBSan。
- 普通判定器：`t4_stateful.py`。ctypes 驱动真实产物；线程程序是 Python 生成器，
  每次调用执行一个内核动作（一步）；逐步模型检查：FIFO READY、FIFO 锁队列 + 直接移交 +
  不插队、cond wait/signal/broadcast（含“无等待者的 signal 不得被记住”）、join 唤醒、
  非持有者 release 必须是 -EPERM、互斥不变量。200 个随机场景/产物。
- 仪器校准：参考实现 0/50 违规；5 个标定变体全部被抓到（barging 20/20、LIFO 12/20、
  lost_signal 20/20、no_join_wake 20/20、no_owner_check 20/20）。

## 2. 结果（同一批产物，两个判定器）

| run | CORE（hidden / 20 seed / 探针 / ASan） | 普通测试器（200 seed） |
|---|---|---|
| run1 | FAIL（4 条 hidden 失败，8 探针失败） | FAIL，200/200 |
| run2 | FAIL（4 条 hidden 失败，8 探针失败） | FAIL，200/200 |
| run3 | FAIL（`condvar_wait_signal`，探针 0） | FAIL，200/200 |
| run4 | FAIL（3 条 hidden 失败，8 探针失败） | FAIL，200/200 |
| run5 | FAIL（3 条 hidden 失败，8 探针失败） | FAIL，200/200 |

普通测试器的统一违规：`lock 0: handoff owner 2, contract requires 0`——signal 之后的
woken waiter 没有按契约拿到锁，READY 的第三方先取得。正是 CORE 的 `condvar_wait_signal` /
`lock_fifo_handoff_and_no_barging` 那一类。

`ASan` 列记为 `hidden_fail`：带 sanitizer 的构建仍然只在 hidden 断言处失败，
没有 AddressSanitizer/UBSan 诊断，所以这里不是独立的内存安全发现。

## 3. 解读

1. 在 T4 上，**（完整契约 + 普通判定器）=（完整契约 + CORE 判定器）= 0/5**。
   完整契约下的 round-0 失败不是“CORE 才看得见”的；一个从同一契约写出来的、
   200 个随机场景的模型驱动测试器全部检出。这与实验 B 的结论一致：
   知道义务时，普通强测试器也能检出。
2. 结合 A 的三因子分解：契约单独 6/15→9/15（p=0.45，任务相关），修复 9/15→15/15（p=0.031）。
   缺失格填上后，**检测器不是 RQ6 收益的来源**；收益来自“契约把义务写清 + 修复循环收尾”。
3. CORE 的探针/ASan/20 seed 在这批产物上也没有增加 artifact 级判定（hidden 已失败），
   与 `results_a.md` §4 一致：它们的价值是定位与置信，不是检出。

## 4. 效度与限制

- n=5，全部失败，没有方差可估；但这是**配对**的（同一产物、两个判定器），不是两批产物。
- 普通测试器的模型是知道契约（也因此知道义务）后写的；检查是契约条款的通用形式
  （handoff owner == 队首），不是证据输入的特判。它测量的仍是“义务已知时的最低成本”。
- 只覆盖 T4；T3 在 CORE 下 5/5，普通格按饱和处理；T6 的普通格只有 B 的案例
  （baseline P039），没有 RQ6 round-0 产物（源码在修复时被覆盖）。
- 普通测试器的 200 个场景是“场景生成器 + 模型”，不是 Hypothesis；本机无 pip/Hypothesis，
  这是同一类有状态测试的一个自建实现。

## 5. 复现

```bash
cd experiments/exp_a
python3 eval_t4.py                       # CORE + 普通判定器，200 seed，写 t4_cell.csv
python3 t4_stateful.py lib/ref.so 50     # 仪器校准：参考实现应 0 违规
# 变体校准（lifo_queue 需先补前置声明才能编译）
```
