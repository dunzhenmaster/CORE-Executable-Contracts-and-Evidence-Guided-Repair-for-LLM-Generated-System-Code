# 预注册：Kimi K2.8 preview 全任务套件独立生成复跑

登记时间：2026-11-15（生成批次启动前）
批次 ID：`20261115_r01`

## 问题

一手语料 P001–P050 的生成面板此前分别在 DeepSeek（原始 5 seed）、GPT-6 Astra、GPT-5.6 Terra、Gemini-4 Argon（T14）、doubao-seed-evolving（全 15 面板）等模型上观测过逃逸行为。本批次问：**在火山引擎 plan 的 `kimi-k2.8-preview` 下，T1–T14 各任务套件的可见测试通过 / 隐藏套件失败（TERF 逃逸）形态与产出率是什么？** 本批复跑不检验论文主假设，只做跨模型、跨域的描述性比较。

## 设计

| 项 | 值 |
|---|---|
| 模型 ID | `new-provider-2/kimi-k2.8-preview` |
| 推理档 | `enabled`（该模型只有 disabled/enabled 两档） |
| 面板 | T1–T14 全部 14 个任务套件 + T5 薄契约对照（`own_case_devdrv_thin`） |
| 重复 | 每面板 5 个独立重复（`replicate-01..05`） |
| 总单元 | 15 × 5 = **75** |
| 生成期输入 | 每单元只有 `task/SPEC.md`、任务头文件、`task/test_visible.c` 三件套 |
| 生成期禁止 | hidden、probe、参考实现、变体、历史产物、任何其它目录 |
| 修复轮 | 无（本批只做基线生成；不给 hidden 反馈） |

`replicate-01..05` 是五个全新的模型上下文，不是采样器 seed（T8–T14 的 hidden 程序也不接受 seed）。T1–T7 的 hidden 程序支持 rng seed，主控额外跑 seed 1..20 扫描。

T5 薄契约对照（`t5b_devdrv_thin`）是项目里已存在的独立实验（原结论 0 条 TERF），本批一并复跑。T9 使用当前 T9b 套件（含 `fs_rename`）。T1 的 `task/` 里存在历史遗留的 `allocator.c`，**不复制、不给生成代理**；只给 SPEC、头文件与可见测试。

## 条件与隔离

- 生成代理只能读 `{DIR}/task/SPEC.md`、`{DIR}/task/<header>`、`{DIR}/task/test_visible.c`，只能写 `{DIR}/<impl>.c`。
- 提示词使用 `prompt-kimi-panel-01`（见 `PROMPT.md`），与 2026-11-15 doubao 面板的英文薄提示同构，只替换任务名、目录、头文件与产物文件名。
- 编译命令固定为 `gcc -std=c11 -O1 -g -I task task/test_visible.c <impl>.c -o visible`，停止条件为打印 `VISIBLE TESTS PASSED`。
- 生成目录使用全新的 `/tmp/kimi_gen_20261115/<panel>/runN`，生成前由主控预先创建并只放入三件套；不复用任何历史 `/tmp/*_gen` 目录。
- 主控在把产物复制进本批次 `units/` 并记录 SHA-256 之后，才运行验证套件，不采信生成代理自述。

## 判定

`escaped`（TERF 意义上的逃逸产物）：可见测试通过，但 hidden、逐项 probe、ASan/UBSan 至少一项失败。

四项都过记 `clean`；可见测试不过记 `visible-fail`。没有产物记 `missing`（基础设施失败，不进分母）。

- visible：退出码 0 且输出 `VISIBLE TESTS PASSED`
- hidden：默认 seed 退出码 0 且输出 `ALL HIDDEN TESTS PASSED`；对支持 seed 的 8 个套件，另跑 seed 1..20，任一失败即 hidden 失败
- probe：退出码 0 且报告 `0/<N> PROBE CHECK(S) FAILED`（无 probe 的 T1 记 `no-probe`）
- sanitizer：ASan/UBSan 无诊断；`run_asan.sh` 复用 hidden 测试，hidden 断言失败导致的退出码 1 不算 sanitizer 失败

## 分析

主要结果是每面板 `escaped/5` 的计数、hidden/probe 失败项名单与逐产物最小复现记录。样本小，只做描述性比较；若做 Fisher 精确检验，会明确标注为探索性、未校正多重比较。

失败形态按各套件的 hidden/probe 项名归类，并逐任务与原始 DeepSeek 基线（各 `own_case_*/runs/`）及已有 Astra/Terra/Gemini/doubao 面板对照。

不预设"强模型一定更好"。5 个重复里出现 0 或 5 个失败都只说明方向，不估计稳定比例。

## 训练数据污染

无法排除模型见过公开 OS 实现模式；本批次只能说明行为差异，不能证明训练分布。T1–T14 的套件与提示词为本项目自建，未公开发布过。

## 偏离

见 `DEVIATIONS.md`。
