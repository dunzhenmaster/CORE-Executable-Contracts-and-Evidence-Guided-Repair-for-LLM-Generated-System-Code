# 批次状态：完成

批次：`20261115_contract_effect_glm53flash_r01`
模型：`new-provider-2/glm-5.3-flash$max`（单模型；与 doubao/kimi 共用火山引擎 plan，生成期有
`rate_limited` 退避与一次宿主中断，均已用同一 run 恢复）
设计：T1/T3/T4/T6 × {baseline, contract} × 5 独立上下文 = 40 生成单元；A2 只修 A1 隐藏闸门失败。

## 最终结果

| task | A0 baseline | A1 contract | A2 contract+repair |
|---|---|---|---|
| allocator | 0/5 | 3/5 | 5/5 |
| syscall | 0/5 | 5/5 | 5/5 |
| concurrency | 0/5 | 4/5 | 4/5 |
| capability | 3/5 | 5/5 | 5/5 |
| **合计** | **3/20** | **17/20** | **19/20** |

- A0 vs A1：合并 Fisher p=1.94e-5，OR=32.1；混合随机截距 logistic OR=216.7
  （95% CI 3.80–12349；4 任务组，区间极宽）。分任务 Fisher：syscall 0.0079、
  concurrency 0.0476、allocator 0.167、capability 0.444。
- A1 vs A2：3 个进入修复，2 个 root_cause_fix（allocator r4/r5），concurrency r3
  no_fix（probe 与 broadcast/order 已修好，`randomized_invariants` 仍失败）；
  McNemar b=2 c=0，p=0.5。
- 契约臂残余失败均落在已写明条款：allocator 规则 2–4/8；concurrency §5.3/§6.10/§6.11/§6.12。
  未观察到“契约没写但隐藏套件要求”的失败（仅 3 个残余，属有界观察）。

## 产物

- `PREREG.md`、`MANIFEST.json`、`DEVIATIONS.md`、`REPORT.md`、`SUMMARY.md`、`analysis.json`
- `results.csv`（60 行 = 20 A0 + 20 A1 + 20 A2 视图）、`results_A0_A1.csv`、`results_A2.csv`、
  `results_combined.csv`
- `units/new-provider-2--glm-5.3-flash--max/...`（冻结产物 + report.json）
- `verification/...`（visible/hidden/seed/probe/asan 的 stdout/stderr/exit）
- `repair/...`（3 个修复工作区 + EVIDENCE.md）

## 审计

- 输入/契约/提示词/harness 哈希无漂移（与 MANIFEST 一致）。
- 40 个 A0/A1 冻结产物的 SHA-256 与 `results.csv` 一致。
- `units/` 与 `repair/` 下无 hidden/probe 源码；hidden 只在主控侧运行。
- 未修改 `own_case_*`、既有 `experiments/expansion/` 结果、论文或项目记忆。
