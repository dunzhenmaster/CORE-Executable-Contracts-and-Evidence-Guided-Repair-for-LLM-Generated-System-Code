# 预注册：P0-1 契约在修复阶段的效应（同一基线失败 × 给/不给契约）

批次 ID：`20261115_p01`
登记时间：2026-11-15（生成与修复启动前）
位置：`experiments/expansion/reruns/p0/20261115_p01/`

## 问题

140 单元矩阵证明 CORE（契约+修复流水线）比 baseline 强，但“契约在**修复阶段**”
的边际贡献从未被分离：stage4 的 24 次修复两臂（S1/S2）都允许读 `contract.md`，
差异只在证书。若论文主张“契约→修复”的链条，需要这一格：**同一批 baseline 失败，
修复时给或不给契约，其余条件相同**。

## 队列

32 个已冻结的 baseline（薄 prompt）失败产物（隐藏闸门 FAIL），全部在既有批次中
生成过，本轮**不重新生成**：

| 模型 | 任务 | 重复 | 数量 |
|---|---|---|---|
| v4-pro | syscall | 1–5 | 5 |
| v4-pro | capability | 1–3 | 3 |
| v4-pro | allocator | 1–5 | 5 |
| v4-pro | concurrency | 1–5 | 5 |
| flash | allocator | 1–5 | 5 |
| flash | syscall | 1–5 | 5 |
| flash | concurrency | 1,3,4,5 | 4 |

flash 的 syscall/concurrency 来自 RQ6 批次（`rq6/runs/baseline/`），其余来自
v4-pro 批次 A/B 与 flash 阶段 3；源路径与 SHA-256 在 `units.tsv` 冻结。

## 两臂（按产物配对，每产物两臂各修一次）

- **r0（repair-only，无契约）**：允许读 `{IMPL}`、`{HDR}`、`test_visible.c`、`EVIDENCE.md`。
- **rc（repair+contract）**：额外允许读 `contract.md`（逐字复制既有已验证契约）。

两臂的 `EVIDENCE.md` **逐字相同**，且不含任何契约条款——只写失败检查名、观测行为
与 crash/hang seed，来源是主控对基线产物独立复跑 hidden/probe/ASan 的原始输出。
修复模型：`deepseek/deepseek-flash$max`（stage4 修复用会话模型 deepseek-flash，
本轮会话模型已变，故用可固定的同族模型并记录为偏差 D-P01-1）。
每单元一个全新上下文的修复代理，单轮，不给 hidden 反馈。

## 闸门（主控独立复跑，不采信代理自述）

- visible：编译 `-std=c11 -O1 -g` 后打印 `VISIBLE TESTS PASSED`
- hidden 默认：`ALL ... PASSED` 输出且退出 0
- rng seeds 1..20：全部干净
- probe（syscall/concurrency/capability）：`FAIL` 项为 0
- ASan/UBSan：无 sanitizer 诊断（hidden 断言失败导致的非零退出不算 sanitizer 失败）
- allocator 额外：封存 18 项审计（`exp_c/audit/audit.c`，sha256 fd53ae5a…）18/18

任一失败 = 该修复单元 FAIL。

## 分析

- 每产物两臂配对：精确 McNemar（b=rc 过/r0 不过，c=反过来）。
- 分任务、分模型表格；修复成功率（r0、rc、各任务）。
- 主问题：rc 是否高于 r0；次要：失败项在修复前后的变化、新增回归计数。
- 探索性 Fisher/分层 MH 按任务合并；n 小，只做描述性 + 精确检验。

## 排除与偏差

- T1 的 32 个 baseline 产物之外不修任何东西；不修改任何既有结果文件与 `runs/`。
- 全部记录在 `DEVIATIONS.md`。
