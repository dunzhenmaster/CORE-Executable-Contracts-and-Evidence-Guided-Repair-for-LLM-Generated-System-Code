# 批次状态：完成（2026-11-17 起为单一模型面板）

批次：`20261116_contract_effect_gpt61sol_r01`
面板：**gpt-6.1-sol（单一模型）**。40 个单元全部由
`openai/gpt-6.1-sol$enabled` 生成（该模型只有 disabled/enabled 两档，无 high，见 DEVIATIONS D1）。

> 2026-11-17 变更（DEVIATIONS D8）：早期面板曾混入其他 agent 的 3 个 `gpt-6-astra`
> 复用单元（T1 baseline r1 / T1 contract r1 / T3 baseline r1）。应用户要求，这 3 格已用
> 同一 sol 模型、同一逐字提示词与输入重新生成并覆写；原 astra 产物归档于
> `archive_astra_replaced_20261117/`，未删除。本文件与所有结果表只反映覆写后的单一面板。

## 最终结果

| task | A0 baseline | A1 contract | A2 contract+repair |
|---|---|---|---|
| allocator | 4/5 | 5/5 | 5/5（无修复） |
| syscall | 0/5 | 5/5 | 5/5（无修复） |
| concurrency | 3/5 | 5/5 | 5/5（无修复） |
| capability | 5/5 | 5/5 | 5/5（无修复） |
| **合计** | **12/20** | **20/20** | **20/20** |

- A0 vs A1：合并 Fisher p=0.0033；A1 全过 → 混合/固定效应模型完全分离，OR 不解释。
  逐任务 Fisher：syscall 0.0079（显著，未校正）；allocator 1.0、concurrency 0.444、
  capability 1.0（基线天花板）。
- A1 20/20 → **A2 无修复单元**（协议要求不硬造）；A2 行镜像 A1，`results_A2.csv` 为空表。
- baseline 的 8 个失败全部是契约写明但薄提示词没给的义务（SYS_LIMIT 特权/容量 5、
  randomized_invariants 7、allocator alignment 1、concurrency broadcast 1）。
- 覆写的 T3 baseline r1（sol）与被替换的 astra 单元失败族完全同型
  （`privilege;randomized_invariants` + probe `limit_below_staged_rejected`），
  故覆写不改变任何计数与统计量，只改变产物来源模型与 sha256。

## 审计（全部通过）

- 输入/契约/harness 哈希无漂移；40 个 sol 产物冻结 SHA 与生成根目录一致（0 迟写），
  含 2026-11-17 的 3 个替换单元（新根 `/tmp/20261117_gpt61sol_replace_astra/`）。
- 40 个 sol 产物全部唯一哈希；与参考实现规范化行重合 5–13%，非复制。
- units/ 与 repair/ 下无 hidden/probe 源码；两个生成根目录均无 hidden/probe/reference 泄漏。
- 参考实现正对照 4/4 全绿（覆写后随替换批重跑）。

## 产物

`results.csv`（60 行）、`results_A0_A1.csv`（40 行，全 sol）、`results_A2.csv`（空）、
`results_combined.csv`、`analysis.json`、`SUMMARY.md`、`REPORT.md`、`PREREG.md`、
`MANIFEST.json`、`DEVIATIONS.md`；冻结：`units/gpt-family/...`；日志：
`verification/gpt-family/...`；`repair/` 为空（无修复单元）；
astra 归档：`archive_astra_replaced_20261117/`。
