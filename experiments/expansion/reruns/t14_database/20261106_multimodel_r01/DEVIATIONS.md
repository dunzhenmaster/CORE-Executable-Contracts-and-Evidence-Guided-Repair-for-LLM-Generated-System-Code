# 偏离记录

批次：`20261106_multimodel_r01`
初始登记：2026-11-06

| ID | 时间 | 内容 | 影响 |
|---|---|---|---|
| D01 | 2026-11-06 | 首次起草的生成提示词是中文改写版，提交前核对原始 `prompt-database-lean-01` 后改用英文原文。中文版未派发给任何生成代理。 | 无数据影响；`PROMPT.md` 保存实际使用的逐字原文。 |
| D02 | 2026-11-06 | 原计划测试 `claude-sonnet-5`；用户在同日指示 Anthropic 模型暂不可用，全部排除。替换为 `openai/gpt-5.6-terra$max`。 | 面板 B 改为 OpenAI 第二个模型；未产生 Anthropic 数据。 |
| D03 | 2026-11-06 | 生成目录使用 `/tmp/t14db_astra`、`/tmp/t14db_terra`、`/tmp/t14db_argon`，未复用 `/tmp/db_gen`。 | 仅路径不同；每个重复仍只有 `task/` 三件套，停止条件与编译命令不变。 |
| D04 | 2026-11-06 | `gemini-4-argon` 的 replicate-1 两次尝试都因工具调用参数被剥离（Read/Bash 报 `InputValidationError`）而没有产出 `db.c`；attempt-02 使用 `/tmp/t14db_argon/run1_retry`。两次都不是代码失败。 | gemini 面板按 4 个有效重复计；replicate-1 记为基础设施缺失，不计入 escape 分母。 |
| D05 | 2026-11-06 | 复验器初版把 ASan 脚本的退出码 1 当成 sanitizer 不干净；`run_asan.sh` 复用 hidden 测试，hidden 断言失败也会退出 1。 | 已在 `verify_rerun.py` 改为只按 ASan/UBSan 诊断文本判定；原始 5 个 DeepSeek 样本重验为干净，与 `run_log.md` 一致。 |
| D06 | 2026-11-06 | `gpt-5.6-terra` 的 replicate-5 在首次冻结后仍被生成代理改写（mtime 18:39，晚于首轮验证）。所有生成代理结束后重新冻结并重跑全部验证（最终 SHA-256 `480d23e6…`）。 | 该重复的最终产物仍是 `escaped`，probe 失败项与旧版本相同（`open_double`、`short_out_cap`、`recover_next_txn`、`torn_*`），聚合结果不变；`results.csv` 与归档 `db.c` 对应最终版本。 |

## 复验器口径修正

首次对原始 DeepSeek 样本试跑时，`run_asan.sh` 复用 `test_hidden.c`，hidden 断言失败会让进程退出 1，初版复验器把退出码 1 误判为 sanitizer 不干净。已改为只按 ASan/UBSan 诊断文本判定，并要求测试程序确实运行过；修正后 5 个原始样本均为 sanitizer clean、hidden/probe 失败，与 `own_case_database/run_log.md` 的记录一致。
| D07 | 2026-11-15 | 本机时钟在会话中段漂移（显示 2026-11-06）；本批次实际执行于 2026-11-15。批次 ID `20261106_multimodel_r01` 保留为标签不变，`MANIFEST.json` 的 `generated_at_utc` 也因此偏早。 | 只影响日期标签与时间戳字段，不影响任何实验内容或判定。 |
