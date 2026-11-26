# 偏离记录（Kimi 契约效应批次）

| 时间 | 单元/范围 | 偏离 | 处理 |
|---|---|---|---|
| 2026-11-15 17:14 | 全批 | 请求 `max_concurrency: 3`，运行时报告本机上限为 2，实际并发 2 | 2 在协议允许的 2–3 范围内，不视为偏离；记录实际并发 |
| 2026-11-15 17:14 | 全批 | 模型解析为 `new-provider-2/kimi-k2.8-preview$enabled` | 与配置一致；`ListModels` 已确认 |
| 2026-11-15 18:22 | A0/A1（40 单元） | 生成 40/40 产物落盘，40/40 自报 visible；主控复验全部 visible PASS，无 missing | 正常完成 |
| 2026-11-15 18:30–21:36 | A2 修复（10 单元） | Kimi provider 持续 `rate_limited`；运行时自动把并发降到 1、指数退避重试。窗口内大部分时间只有 6/10 settled；T4 run4、run5 随后 settled（run5 的修复文件在 19:08 前后写出，run4 在 21:36 完成）；T6 run1/run2 仍未完成 | 未取消、未换模型；继续用同一修复 workflow 重试 |
| 2026-11-15 21:37 | 修复 workflow | 会话进程退出导致 workflow 被标记 `interrupted`（不是模型错误）；当时 8/10 settled（T4 run1/3/4/5 已完成），T6 run1/run2 未完成 | 额度恢复后用 `ResumeWorkflowRun` 原样恢复（同一 run ID、同一脚本、同一模型）；重放已完成的 8 个，重跑 T6 run1/run2 |
| 2026-11-15 21:44–21:51 | A2 修复（10 单元） | 恢复后 T6 run1/run2 完成；10/10 全部 settled。独立复验：8 个修复后全闸门 PASS，2 个 no_fix（T4 run1、run4，join 语义） | 正常完成；A2 不再有 missing，报告与 `results.csv` 已更新 |
| 2026-11-15 21:45–21:51 | T4 run4、T6 run1/run2 | T4 run4 已 settled 且仍失败；T6 run1/2 在恢复后通过 | 全部独立冻结并复验（hidden + seed 1..20 + probe + ASan） |

## 过程说明

- 限流期间运行时自动把并发降到 1，并对 `rate_limited` / `timeout` 做指数退避；这属于基础设施层面的重试，不是模型能力失败。
- 会话退出导致的 `interrupted` 用 `ResumeWorkflowRun` 继续：已完成步骤从 journal 重放，未完成步骤（T6 run1/run2）重新派发；脚本与 `subagent_model` 均未改变。
- 恢复后没有新的 missing；2 个 no_fix（T4 run1、run4）是真实的修复失败，已计入 A2 成功率的分母（8/10）。
