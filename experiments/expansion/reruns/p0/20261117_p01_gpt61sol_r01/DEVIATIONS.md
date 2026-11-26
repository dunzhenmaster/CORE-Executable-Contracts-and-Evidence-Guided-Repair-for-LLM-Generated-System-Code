# DEVIATIONS — 20261117_p01_gpt61sol_r01

## D1（设计变量）修复模型 DeepSeek-Flash → openai/gpt-6.1-sol$enabled

本批的实验变量，见 PREREG §1。队列（32 个冻结 baseline 失败产物）、两臂定义、
EVIDENCE.md、契约、提示词、闸门、判定逻辑与 `20261115_p01` 逐字一致。

## D2 推理档：模型只有 disabled/enabled，无 high/max

ListModels（2026-11-17 核实）显示 `openai/gpt-6.1-sol` 仅 `disabled/enabled` 两档，
默认 `enabled`。协议禁止填写不存在的档位或静默替换，故按唯一非禁用档 **enabled**
派发。与 2026-11-16 契约效应面板（同模型同档）的处理一致，该批 D1 已记录同一事实。

## 与 qwen4 批（20261117_p01_qwen4_r01）的机制差异（非偏差，登记备查）

- 派发：本批用 CreateWorkflow 强隔离子代理（与原 DeepSeek 批同机制），qwen4 批因
  host 不支持显式选模型而用弱隔离独立会话。本批 actor 的隔离强度与原批对齐。
- D4 防护：qwen4 批曾发生"起始文件误用原批修复后产物"的搭建错误（其 DEVIATIONS D4）。
  本批 setup_sol.py 从设计上杜绝：64 个工作区的起始 impl 全部从
  `verification/<unit>/baseline/` 冻结副本复制，并逐一断言哈希 == units.tsv 冻结值，
  断言失败即中止搭建；原批 `workspaces/` 仅作为 EVIDENCE/task 输入的逐字比对基准，
  绝不作为 impl 来源。

## D3 工作流升级问答通道（原批没有的交互面；未改变两臂信息条件）

强隔离 dynamic-workflow 子代理可经 `ResolveWorkflowQuestion` 向主控阻塞提问，
这是 20261115_p01 原批 DeepSeek 子代理不具备的通道。运行期共 3 次升级（E1–E3），
**全部来自 r0 无契约臂**，问题均属契约/隐藏验证器语义（SYS_LIMIT 错误码×2、
隐藏探针断言×1）。主控统一拒绝提供工作目录之外的信息，只重述其已读文件中的
可见事实并要求自行判断，从机制上保证没有任何契约信息经该通道流入 r0；rc 臂零提问。
处置全文见 `PROTOCOL_LOG.md`，REPORT 失败机制分析给出了该留白与闸门结果的
确定性对应关系。判定：不构成处理变量污染，但作为交互面差异在方法学注释中披露。
