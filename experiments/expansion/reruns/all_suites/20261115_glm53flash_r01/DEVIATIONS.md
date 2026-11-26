# 偏离记录

批次：`20261115_glm53flash_r01`（2026-11-15）

## D1. 并发上限与首次 run 被替换

- 首次 `CreateWorkflow`（`dwfrun-f339934b`）以本机默认并发派发 75 个生成代理；
  17 分钟内 64 个请求同时排队，只有 2 个单元落盘，`spent_tokens=0`。
- 主机对 `new-provider-2` 的实际并发上限为 **2 个 subagent**（修订时运行器明示
  "At most 2 subagents run at once (this machine's maximum)"）。首次 run 的 64 路并发
  在共享 provider 配额下形成饥饿。
- 处理：`AmendWorkflow` 以同一脚本、`max_concurrency=8` 重建 run
  （`dwfrun-40afbb7d`），运行器将实际上限压到 2。首次 run 停止时没有任何生成步骤
  settled（2 个半成品文件未计入），因此无缓存导入、无数据丢失。
- 影响：75 个单元按 2 并发串行推进，预计数小时；不影响每个单元的独立上下文与
  薄 prompt 条件。

## D2. 同机并行批次争用同一 provider 配额

- 本机同时有 doubao、kimi、gpt-6-astra 等"全实验"批次在跑，它们与 GLM 同属
  `new-provider-2`（火山引擎 plan）配额。生成速率受其它批次影响，属于基础设施
  争用，不改变本批次判定口径。
- 其他批次的产物不在本批次目录、不计入本批次分母。

## D3. T1 的 `build_visible.cmd` 未提供

- T1 原 `task/` 有 `build_visible.cmd`（Windows 批处理）。生成单元只复制
  `SPEC.md`、`allocator.h`、`test_visible.c` 三件套，提示词给出显式 gcc 命令，
  与原 T14 复跑口径一致；不影响可见测试语义。

## D4. 模型身份

- 派发模型为 `new-provider-2/glm-5.3-flash$max`。它与 2026-10-11/13 历史批次使用的
  会话模型 `glm-5.3-flash` 不能证明是同一服务端权重；历史对比只作方向性参照。
