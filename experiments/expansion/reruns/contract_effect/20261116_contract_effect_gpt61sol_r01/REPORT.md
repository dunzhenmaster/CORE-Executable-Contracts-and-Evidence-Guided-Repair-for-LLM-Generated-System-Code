# 契约有效性对照实验报告（单一模型：gpt-6.1-sol$enabled，40 单元）

批次：`20261116_contract_effect_gpt61sol_r01`
面板：**gpt-6.1-sol（单一模型）**，40 个单元全部由 `openai/gpt-6.1-sol` 生成，
派发档位 **`enabled`**（该模型只有 disabled/enabled 两档，**没有 high**；见 `DEVIATIONS.md` D1）。

> **2026-11-17 修订（DEVIATIONS D8）**：本批最初曾把其他 agent 用 `gpt-6-astra` 生成的
> 3 个单元作为复用并入（T1 baseline r1、T1 contract r1、T3 baseline r1），形成
> "GPT 家族（sol+astra）"混面板。应用户要求，为避免论文出现混模型面板，这 3 格已用
> **同一 sol 模型、同一逐字提示词与任务输入**重新生成并覆写；原 astra 产物与日志归档于
> `archive_astra_replaced_20261117/`（未删除）。覆写后 40/40 单元来自同一模型，
> 且面板计数与全部统计量不变（被替换的 T3 baseline r1 失败族与原 astra 完全同型）。

设计：4 任务 × 2 生成臂 × 5 个独立上下文 = 40 个单元（A0 baseline、A1 contract），
A2 contract+repair 为对 A1 失败产物的修复视图。
预注册：`PREREG.md`（任何新生成之前写入；2026-11-17 修正案见文末附节）；
偏离：`DEVIATIONS.md`；逐单元：`results_A0_A1.csv`、`results_A2.csv`（空）、
`results_combined.csv`、`results.csv`；统计：`analysis.json`、`SUMMARY.md`。

## 1. 臂与判定

- **A0 baseline**：只给 `task/SPEC.md`、头文件、`test_visible.c`；`rq6/prompts/baseline.md` 逐字。
- **A1 contract**：多一个逐字 `contract.md`（哈希：T1 `510795ab…`、T3 `1b2adc97…`、
  T4 `456d5cd4…`、T6 `2e9c8c12…`）；`rq6/prompts/core.md` 逐字。
- **A2 contract+repair**：只对 A1 visible 通过且隐藏闸门失败的产物做一轮修复。
  **本批 A1 是 20/20，没有可修复单元**；按协议不硬造，A2 记录为"无修复单元"。
- **gate**：visible `VISIBLE TESTS PASSED` + hidden `ALL HIDDEN TESTS PASSED` + rng 1..20
  全过 + probe 0 失败（T1 无 probe，记 n/a）+ ASan/UBSan **按诊断文本**判干净、不看退出码。
  全部由主控独立复验；参考实现正对照 **4/4 全绿**（`verification/controls/`，覆写后重跑）。

## 2. 主结果

| task | A0 baseline | A1 contract | A2 contract+repair |
|---|---|---|---|
| allocator（T1） | 4/5 | **5/5** | 5/5（无修复） |
| syscall（T3） | 0/5 | **5/5** | 5/5（无修复） |
| concurrency（T4） | 3/5 | **5/5** | 5/5（无修复） |
| capability（T6） | **5/5** | **5/5** | 5/5（无修复） |
| **合计** | **12/20** | **20/20** | **20/20** |

Wilson 95% CI：A0 12/20 = 0.386–0.761；A1 20/20 = 0.839–1.000。

### A0 → A1（独立重复，非配对）

| task | A0 | A1 | 风险差 | Fisher 精确 p | OR（Haldane） |
|---|---|---|---|---|---|
| allocator | 4/5 | 5/5 | +0.20 | 1.000 | 3.67 |
| syscall | 0/5 | 5/5 | +1.00 | 0.0079 | 121 |
| concurrency | 3/5 | 5/5 | +0.40 | 0.444 | 7.86 |
| capability | 5/5 | 5/5 | 0.00 | 1.000 | 1.00 |

- 合并（描述性）：A0 12/20 vs A1 20/20，Fisher **p = 0.0033**；A1 无失败 → OR 无界
  （报告写 ∞，不解释量级）。
- 混合随机截距 logistic：A1 全过导致**完全分离**，β 不具解释性（OR/CI 未报告；
  只记 n=40、4 任务组）。固定效应敏感性同样完全分离。
- 因此本批的主推断落在**逐任务 Fisher**上：syscall 显著（p=0.0079，未校正）；
  allocator/concurrency/capability 不显著——后三者的基线本来就高（天花板效应），
  契约增量在小样本下无法区分。capability 两臂都是 5/5，差为 0。

### A1 → A2

- 进入修复：**0 个**。A2 = 20/20 是 **A1 的原样沿用**，不是修复效果；报告按协议写
  "无修复单元"，不做 McNemar（b=c=0，p 无信息量）。

## 3. 失败模式（baseline 8 个失败）

| 失败族 | 单元数 | 契约是否写明 |
|---|---|---|
| `hidden:randomized_invariants` | 7（syscall 5、concurrency 2） | 是 §4/§6 的不变量组合 |
| `hidden:privilege` + `probe:limit_below_staged_rejected` | 5（syscall 5/5） | 是：SYS_LIMIT 无特权必须 -EPERM；容量不得低于已暂存 |
| `hidden:alignment` | 1（allocator r5） | 是：非法对齐返回 NULL / 不重叠 |
| `hidden:condvar_broadcast_and_order` + 4 个 probe | 1（concurrency r3） | 是：§6.10/§6.11 唤醒与顺序 |

全部 8 个失败都属于**契约写明但 baseline（无契约）漏掉的义务**；没有任何失败出现在
契约臂。未观察到“契约没写、隐藏套件却要求”的失败。2026-11-17 覆写的 T3 baseline r1
是 syscall 5 个 `privilege;randomized_invariants` 失败之一，与被替换的 astra 实现同型。

## 4. 与其它面板的描述性对照（不做统计推断）

| 面板 | A0 baseline | A1 contract | A2 |
|---|---|---|---|
| gpt-6.1-sol（本批，单模型 40/40） | **12/20** | **20/20** | 20/20（无修复） |
| GLM 5.3 flash$max（`20261115_contract_effect_glm53flash_r01`） | 3/20 | 17/20 | 19/20 |
| doubao / Kimi / MiniMax / Qwen（其他批次） | 见各批次 REPORT 与 `../CROSS_MODEL_COMPARISON.md` | — | — |

- gpt-6.1-sol 的 **baseline 通过率（12/20）远高于 GLM（3/20）**，尤其 allocator 4/5 与
  capability 5/5（GLM 分别是 0/5 与 3/5）。concurrency baseline 3/5 也高于 GLM 的 0/5。
- 两个面板的 contract 臂都接近全绿（20/20 vs 17/20）。
- 这些是**描述性对照**：不同批次、不同日期、不同 provider 档位与运行条件；批次间差异
  不能归因于单一因素（模型、日期、档位、上下文不可分）。
- **单一面板复现**：本批只能支持"在 gpt-6.1-sol 上、这四个任务、该运行条件下"的结论，
  不能外推到其他模型。

## 5. 泄漏、独立性与迟写审计

- **泄漏**：两个生成根目录（`/tmp/20261116_contract_effect_gpt61sol_r01` 的 37 个目录与
  `/tmp/20261117_gpt61sol_replace_astra` 的 3 个替换目录）都没有 hidden/probe/reference/
  requirements 文件；`units/` 与 `repair/` 下无 hidden/probe 源码；替换工作区无额外测试文件。
- **独立性**：40 个 sol 产物全部唯一 SHA-256（3 个替换产物的 sha 与被替换的 astra 不同，
  是独立实现）；与各参考实现的规范化行重合率 5–13%（仅头文件包含与通用模式），无复制。
- **迟写**：冻结 SHA 与生成根目录最终 SHA 逐一比对，**0 个不一致**（含 3 个替换单元，
  由 `freeze_replace_astra.py` 断言）；工作流 terminal 后没有改写。

## 6. 限制

- 单模型；每格 n=5。A1 完全分离使混合模型不可估计，结论依赖逐任务 Fisher 与描述。
- capability 两臂 5/5（基线天花板）、allocator/concurrency 基线已高 → 这些任务上契约的
  增量在 n=5 下不可区分；"gpt-6.1-sol baseline 更强"本身是 BP 描述，样本小只作方向。
- 多重比较未校正，全部 p 标注探索性。
- 档位偏离：用户要求 high，但该模型只有 disabled/enabled；按唯一可用档 `enabled`
  派发并明示（D1）。成本目标不受影响（enabled 即默认档）。
- A2 为空是 A1 全绿的直接结果；不构造修复轮。
- 历史口径：本批 2026-11-16 首版曾含 3 个 astra 复用单元（其生成条件有协议偏差，记录于
  DEVIATIONS D3）；2026-11-17 已全部用 sol 覆写（D8），原始产物在
  `archive_astra_replaced_20261117/` 可溯。

## 7. 产物

`results.csv`（60 行 = 20 A0 + 20 A1 + 20 A2 视图）、`results_A0_A1.csv`（40 行，全 sol）、
`results_A2.csv`（空）、`results_combined.csv`、`analysis.json`、`SUMMARY.md`、`REPORT.md`、
`PREREG.md`、`MANIFEST.json`、`DEVIATIONS.md`；冻结产物 `units/gpt-family/...`；原始日志
`verification/gpt-family/...`；修复目录为空（无修复单元）；astra 归档
`archive_astra_replaced_20261117/`。

## 附：2026-11-17 预注册修正案（D8）

- 面板定义由"GPT 家族（gpt-6.1-sol 37 + gpt-6-astra 复用 3）"改为"单一模型
  gpt-6.1-sol$enabled（40/40）"。
- 3 个替换单元的生成与复验在任何新派发前登记于 `DEVIATIONS.md` D8；提示词、契约、
  任务三件套、harness、gate 与首版**完全相同**（sha 复核一致），仅来源模型改变。
- 修正案不改变臂结构、每格 n=5、判定 gate 与分析计划；因此原统计量逐字保留，
  仅 `source/gen_model/sha256` 与面板口径更新。
