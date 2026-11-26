# 预注册：P0-1 跨模型复现（gpt-6.1-sol 修复同一批 32 个基线失败产物）

批次 ID：`20261117_p01_gpt61sol_r01`
登记时间：2026-11-17（任何修复派发之前）
位置：`experiments/expansion/reruns/p0/20261117_p01_gpt61sol_r01/`
控制器：本会话。控制器不编写/修改任何被测实现；只冻结输入、派发、跑闸门、分析。

## 问题

原 P0-1（`20261115_p01`，DeepSeek-Flash 修复）证明：同一批 32 个 baseline 失败产物，
修复时给契约（rc）比不给（r0）显著更好（10/32 vs 25/32，b=15 c=0，精确 McNemar
p≈6.1e-5），但修复模型只有一个。同日另有 Qwen4-Max 复现批
（`20261117_p01_qwen4_r01`，弱隔离、会话派发）。本批把**修复模型换成
`openai/gpt-6.1-sol$enabled`**，其余条件逐字不变，检验"契约的价值在修复阶段"
是否在第三个、且由强隔离 workflow 子代理执行的模型上成立。

**单模型复现：本批只有 gpt-6.1-sol 一个修复模型，不能外推到 GPT 家族。**

## 1. 修复模型与配置

| 项 | 值 |
|---|---|
| 模型 ID | `openai/gpt-6.1-sol`（ListModels 核实，2026-11-17） |
| 可用推理档 | `disabled` / `enabled`（**无 high/max**），默认 `enabled` |
| 派发档 | `enabled`（唯一非禁用档；与 2026-11-16 契约效应面板同一档，见该批 D1） |
| 派发机制 | `CreateWorkflow` 的 `subagent_model=openai/gpt-6.1-sol$enabled`；每单元一个全新上下文 actor |
| max_concurrency | 3（火山/OpenAI 通道实测并发上限约 2，超出自动排队，不影响协议） |
| 隔离档位 | **强**：每 actor 只允许读工作目录内文件，提示词逐字含禁读/禁网条款；hidden/probe/ASan 只在主控侧 |
| 轮数 | 单轮，不给 hidden 反馈（与原批一致） |

## 2. 队列（不重新生成，逐字复用原批冻结产物）

32 个产物与原批 `20261115_p01/units.tsv` 完全一致（SHA-256 逐一校验，见 MANIFEST）：

| 生成模型 | 任务 | 重复 | 数量 |
|---|---|---|---|
| v4-pro | syscall | 1–5 | 5 |
| v4-pro | capability | 1–3 | 3 |
| v4-pro | allocator | 1–5 | 5 |
| v4-pro | concurrency | 1–5 | 5 |
| flash | allocator | 1–5 | 5 |
| flash | syscall | 1–5 | 5 |
| flash | concurrency | 1,3,4,5 | 4 |

冻结源：`20261115_p01/verification/<unit>/baseline/<impl>`。本批复制到
`verification/<unit>/baseline/` 并逐哈希核对；原批基线闸门日志逐字复制供判定解析。

## 3. 两臂与输入（与原批逐字一致）

- **r0（repair-only，无契约）**：允许读 `{IMPL}`、`{HDR}`、`test_visible.c`、`EVIDENCE.md`。
- **rc（repair+contract）**：额外允许读 `contract.md`（逐字复制既有已验证契约）。
- **起始实现一律取自冻结 baseline（units.tsv 哈希）**。这是针对 qwen4 批 D4
  搭建错误（误用原工作区里 DeepSeek 修复后产物当起始文件）的显式防护：setup 脚本
  对 64 个工作区逐一断言起始 impl 哈希 == 冻结哈希。
- `task/`（SPEC.md、头文件、test_visible.c）从套件复制并与原批工作区逐文件哈希核对；
  `EVIDENCE.md` 从原批逐字复制、两臂逐字相同、不含契约条款与 harness 源码
  （setup 断言无 `test_hidden`/`probe_edges`/`#include`/`contract` 字样）。
- 修复提示词：原批 `gen_workflow.py` 的 `repairPrompt()` 模板**逐字**渲染，
  只替换工作目录路径与文件名；system prompt 逐字同原批。渲染结果存每单元
  `prompts/<unit>--<arm>.md`，哈希入 MANIFEST。
- 契约哈希（与原批/qwen4 批/契约效应面板一致）：
  T1 `510795ab…`、T3 `1b2adc97…`、T4 `456d5cd4…`、T6 `2e9c8c12…`（完整值见 MANIFEST）。

## 4. 闸门（主控独立跑，不采信修复 actor 自述）

与 `20261115_p01/p01_verify.py` **完全同一逻辑**（本批 verify 脚本逐行复用，
只改批次路径与临时二进制名）：

1. visible：`gcc -std=c11 -O1 -g -I task task/test_visible.c <IMPL>`，退出 0 且含 `VISIBLE TESTS PASSED`；
2. hidden 默认：同 flags 编 `harness/test_hidden.c`，退出 0 且 `ALL ... PASSED`；
3. seeds 1..20：同一 hidden 二进制逐 seed，20/20 干净（124=hang，139/负数=crash）；
4. probe（syscall/concurrency/capability）：`FAIL` 项为 0；
5. ASan/UBSan：`-fsanitize=address,undefined -fno-sanitize-recover=all` 编 hidden，
   只看诊断文本；hidden 断言失败导致的非零退出不算 sanitizer 失败；
6. allocator 额外：封存 18 项审计（`experiments/exp_c/audit/audit.c`，sha256
   `fd53ae5a…`）18/18，hang（124）记 FAIL。

任一失败 = 该修复单元 FAIL。超时：默认 180s、每 seed 60s（同原批）。
原始 stdout/stderr/退出码全部落盘 `verification/<unit>/<arm>/gate/`。

## 5. 结局与分析计划

- **主要结局**：每单元闸门 PASS/FAIL；每产物两臂配对，精确 McNemar
  （b=rc 过/r0 不过，c=反向），scipy `binomtest`（本机 scipy 1.8.0 可用）。
- 分任务、分生成模型（v4pro/flash）表格；r0、rc 修复成功率。
- 与原批（DeepSeek-Flash：r0 10/32、rc 25/32、b=15 c=0）及 qwen4 批做**描述性对比**；
  跨修复模型差异不做显著性检验声明（provider、日期、隔离档位不同）。
- 次要：changed（impl 是否被改动）、失败检查名族前后变化、no_fix/回归计数。
- p 值探索性，不做多重校正后的强结论；措辞用"支持/估计/关联"。

## 6. 隔离与泄漏控制

- 工作区只含任务三件套 + 冻结起始 impl + EVIDENCE.md（rc 另有 contract.md）；
  setup 断言每个工作区顶层文件集合恰好等于允许集，无 harness/reference/variants。
- 修复期主控不向 actor 提供 hidden/probe/ASan 源码或输出；workflow 内不跑任何闸门。
- 工作流完成后做工作区洁净度抽查（无残留 scratch/二进制/额外测试文件），结果写 REPORT。

## 7. 停止规则与偏差

- 连续 5 个单元同一 provider 基础设施错误 → 停止并记录。
- 单元无产出/工具报错 → 记 missing，重试一次（attempt-02）；不算模型能力失败。
- 不因个别单元失败停批；全部 64 单元跑完（除非用户叫停）。
- 不改契约、可见测试、闸门、判定；不修改原批、qwen4 批与任何既有结果/runs/论文。
- 已知偏差（相对原批）：
  - D1：修复模型 DeepSeek-Flash → gpt-6.1-sol$enabled（本批的实验变量）。
  - D2：gpt-6.1-sol 无 high/max 档，按唯一非禁用档 enabled 派发（同契约效应面板 D1 处理）。
  - 与 qwen4 批不同：本批用 CreateWorkflow 强隔离子代理（原批同机制），不是弱隔离会话。
- 全部偏差记录在 `DEVIATIONS.md`。

## 8. 工具链

gcc (Ubuntu 11.4.0) 11.4.0；Python 3.10.12；scipy 1.8.0。
