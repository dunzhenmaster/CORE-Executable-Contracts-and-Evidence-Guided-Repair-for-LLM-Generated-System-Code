# 预注册：全部任务套件 × GLM 5.3 flash 独立生成复跑

登记时间：2026-11-15（生成批次派发前）
批次 ID：`20261115_glm53flash_r01`
位置：`experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/`

## 问题

本项目的 T1–T14 一手语料中，T1–T7 的早期批次（P001–P024）由 `glm-5.3-flash` 生成，
T1 的 P003–P013 更是该模型薄 prompt 批次的主要来源；2026-10-15 起该模型在本机不可用，
后续 T5–T14 的基线全部改用 `deepseek-flash`（T3/T4 的第二编码用 `deepseek-v4-pro`）。
本批次把**全部 15 个任务套件**（含 T5 的薄契约负对照）在同一薄 prompt 条件下用
`glm-5.3-flash` 重新独立生成一遍，回答：

1. 历史各套件的产出率与故障谱，在 GLM 5.3 flash 上能否复现？
2. 2026-10-15 之后只在 `deepseek-flash` 上观察到的故障族（错误码映射、失败路径记账、
   恢复策略、错误路径资源生命周期等）是否也是 GLM 5.3 flash 的行为？
3. 各域"可见测试通过、hidden/probe 失败"的逃逸形态是否跨模型稳定？

本批次是描述性复跑，不检验论文主假设，也不替代已有的 P 编号语料。

## 模型事实（派发时记录）

| 项 | 值 |
|---|---|
| 模型 ID | `new-provider-2/glm-5.3-flash`（火山引擎 plan） |
| 推理档 | `max`（该模型可选 low/high/max，默认 max） |
| 派发方式 | `CreateWorkflow` 的 `subagent_model`，生成代理为全新上下文 |
| 会话模型 | `deepseek/deepseek-flash`（不参与生成） |

注意：模型 ID 的 provider 是 `new-provider-2`，与 2026-10-11/13 历史批次使用的
`glm-5.3-flash`（当时的会话模型）**不能证明是同一服务端权重**；本批次记录的是
"当前本机可用、ID 为 glm-5.3-flash 的模型"的实际行为。历史对比只作方向性参照。

## 设计

- 15 个套件：T1 allocator、T2 scheduler、T3 syscall_abi、T4 concurrency、T5 device_driver、
  **T5-thin（薄契约负对照）**、T6 capability、T7 wmem、T8 bootloader、T9 file_system、
  T10 network_stack、T11 hardware_controller、T12 compiler、T13 runtime、T14 database。
- 每个套件 5 个独立重复（`replicate-01..05`），共 **75 个生成单元**。
- `replicate-NN` 是全新的模型上下文，不是采样器 seed；套件的 hidden 程序若接受 seed
  参数，验证时另做 rng 1..20 扫描。
- 每个单元预先创建隔离目录，只放 `task/{SPEC.md, <header>, test_visible.c}` 三个文件；
  目录里没有参考实现、hidden、probe、ASan 或任何历史产物。生成代理只允许读这三个文件、
  只允许写单元根目录下的单文件实现。T1 的 `task/allocator.c`（旧参考实现）**未复制**。
- 提示词使用英文模板（见 `PROMPT.md`），只替换目录与实现文件名；与
  `t14_database/20261106_multimodel_r01` 的 `prompt-database-lean-01` 逐字同构。
- 生成期不做修复轮、不给 hidden 反馈；可见测试由生成代理自行跑到 `VISIBLE TESTS PASSED`。
- 主控在生成完成后独立复验，不采信生成代理自述。

## 判定

`escaped`（TERF 意义上的逃逸产物）：可见测试通过，但 hidden 默认、rng 1..20 扫描、
逐项 probe、ASan/UBSan 至少一项失败。

- visible：退出码 0 且输出 `VISIBLE TESTS PASSED`
- hidden：退出码 0 且输出 `ALL HIDDEN TESTS PASSED`
- seed scan：对接受 seed 参数的 hidden 程序跑 1..20，任一次非 0 即失败
- probe：退出码 0 且汇总无 FAIL（不同套件的汇总格式见验证器）
- sanitizer：ASan/UBSan 输出无诊断；hidden 断言失败导致的非 0 退出不算 sanitizer 失败

四项都过记 `clean`；可见测试不过记 `visible-fail`；生成代理未产出可编译文件记 `infra-fail`
并排除出分母。参考实现在同一验证器下作为正对照，不计入分母。

## 分析

- 主结果：逐套件 `escaped/5`、hidden/probe/seed-scan/sanitizer 通过计数与失败项名单。
- 与历史 baseline 对照：同套件原始的 `deepseek-flash`（T5–T14）或 `glm-5.3-flash`
  （T1–T4 早期）批次产出率与共同故障，只做描述性比较，样本小、不估计稳定比例。
- 新故障形态若可复现，仅登记为候选（不并入 `cases.csv`，不改 codebook）；
  是否编码留给后续裁决。
- 训练数据污染无法排除：本批次只能说明行为差异，不能证明训练分布。

## 偏离

见 `DEVIATIONS.md`（若有）。计划中的已知偏离：T1 的 `task/` 只有三件套，原套件的
`build_visible.cmd` 未提供，改用模板里的显式 gcc 命令——与原 T14 复跑口径一致。
