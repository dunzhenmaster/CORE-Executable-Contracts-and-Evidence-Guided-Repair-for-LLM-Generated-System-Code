# 偏离记录

批次：`20261116_contract_effect_gpt61sol_r01`（2026-11-16）

## D1. 用户要求 high 档，但 gpt-6.1-sol 没有 high 档（运行前已知）

- 用户要求“思考深度开到 high”。`ListModels` 显示 `openai/gpt-6.1-sol` 只有
  `disabled/enabled` 两档（默认 `enabled`），**不存在 `high`**。
- 协议要求不能填不存在的档位、不能静默替换；本批按唯一可用档 **`enabled`** 派发，
  并在此明示。成本控制目标（相对 max 档）因此按模型事实自动成立。

## D2. GPT 家族面板口径（用户 2026-11-16 指示）

- 用户指示“只要是 GPT 家族都视为 GPT 模型，别管 astra 还是 sol”。
  本批把其他 agent 的 3 个 `gpt-6-astra` 产物并入同一 GPT 面板，不重新生成；
  逐单元 `source` 字段记录真实来源模型，分层描述两个子来源，不做模型间统计推断。

## D3. 复用单元的协议偏差（其他 agent 的批次，运行前发现）

- T1 baseline replicate-01 工作区**没有 SPEC.md**（只有 allocator.h、test_visible.c、
  build_visible.cmd），且 agent 自行创建了 `extra_test.c`、`visible_check`、`visible_san`
  等额外文件——违反“只读三件、不要创建额外测试文件”的协议。
- T1 contract replicate-01 的契约文件名为 `allocator.md`（内容 sha 与
  `experiments/expansion/contracts/allocator.md` **逐字节一致**）；工作区有 `selftest.c`。
- 影响：这些偏差属于**其他 agent 的流程偏差**，不改变“薄提示词 + 契约”的杠杆变量
  （T1 baseline 仍只看到头文件与可见测试；契约内容正确）。本批复用时**重新按本批次
  四道 gate 独立复验**，不采信其自述或旧结果；这些单元在结果表中标 `source=gpt-6-astra-reused`
  并附此偏离编号。

## D4. 其他 GPT 批次的工作区未发现 hidden/参考泄漏

- 对三个复用工作区做审计：未发现 `hidden`/`probe`/`reference`/`variants`/`requirements.md`
  等泄漏文件。T3 baseline 工作区含 `task/visible_test` 二进制（agent 自己编译的可见测试），
  不是隐藏闸门。

## D5. T3 契约存在重复的 18a 行（既有文本）

- `rq6/contracts/syscall.md` 的 18a 出现两次；按“逐字复制”要求原样保留。

## D6. A1 全绿 → 无 A2 修复单元（2026-11-16）

- 复验后 A1 contract 臂在全部 4 任务 × 5 单元上 20/20 通过隐藏闸门。
- 按协议"A1 全过则 A2 为空；报告写无修复单元，不硬造"，本批不发明修复轮：
  `repair_units.json = []`，`results_A2.csv` 为空表（表头保留），`repair/` 目录为空。
- `results.csv` 的 A2 视图（20 行）直接用 A1 结果镜像，`repaired=false`、
  `repair_status=no_repair_needed`；`results_combined.csv` 同样处理。

## D7. 完全分离的统计处理（2026-11-16）

- A1 20/20 全过使混合随机截距 logistic 与任务固定效应 logistic 都完全分离；
  OR/CI 不具解释性，分析脚本已改报"完全分离，不具解释性"，主推断落在逐任务 Fisher
  exact 上。合并 Fisher p=0.0033 为合并描述统计。

## D8. 3 个 astra 复用单元由 gpt-6.1-sol 重新生成并覆写（2026-11-17，取代 D2 的混面板口径）

- 用户决定：论文不再使用"GPT 家族（sol+astra）"混面板表述，把 D2/D3 涉及的 3 个
  `gpt-6-astra` 复用单元（T1 baseline r1、T1 contract r1、T3 baseline r1）用本批主模型
  **`openai/gpt-6.1-sol$enabled`** 重新生成并覆写，使 40 个单元全部来自同一模型。
- 协议一致性：新工作区在独立根目录 `/tmp/20261117_gpt61sol_replace_astra/` 预建，
  只放 task 三件套（contract 臂加 `contract.md`）；提示词与原批**逐字相同**
  （baseline.md `084c6b17…`、core.md `4e521d28…`），三件套与契约 sha256 与 MANIFEST
  全部复核一致；无 hidden/probe/reference 泄漏文件；无额外测试文件。
- 派发：CreateWorkflow `dwfrun-3b62c46b-b91e-45c6-8514-9ded1534a416`，
  `subagent_model=openai/gpt-6.1-sol$enabled`，3 个全新独立 actor，max_concurrency=3。
- 主控独立复验（与原批同一 `verify_gpt_contract.py` 四道 gate；正对照 4/4 全绿）：
  - T1 baseline r1：PASS（visible/hidden/20 seed/ASan；T1 无 probe）；
  - T1 contract r1：PASS；
  - T3 baseline r1：FAIL，**失败族与原 astra 单元完全同型**
    （hidden `privilege;randomized_invariants`、probe `limit_below_staged_rejected`、
    0/20 seed、ASan clean），即逃逸结论不变、但产物是不同的独立实现（sha 不同）。
- 覆写后逐单元 `source=gpt-6.1-sol-generated`、`gen_model=openai/gpt-6.1-sol$enabled`；
  面板计数与全部统计量不变（A0 12/20、A1/A2 20/20，合并 Fisher p=0.003276，
  逐任务 p：allocator 1.0、syscall 0.007937、concurrency 0.4444、capability 1.0）。
- 原 astra 产物与验证日志**未删除**，归档于
  `archive_astra_replaced_20261117/`（含独立批次 `contract_effect_gpt_r01` 的副本与 README）。
- D2 的"GPT 家族混面板"口径与 D3 的复用协议偏差**自此被本偏离取代**；D1/D4–D7 仍有效。
