# 预注册：P0-1 跨模型复现（Qwen4-Max 修复同一批 32 个基线失败产物）

批次 ID：`20261117_p01_qwen4_r01`
登记时间：2026-11-17（任何修复派发之前）
位置：`experiments/expansion/reruns/p0/20261117_p01_qwen4_r01/`
控制器：本会话（Qoder Desktop，会话 `bed48c07-b46d-48c7-807f-44895224bc81`，
远端 workspace `39149f0b-5b24-4823-8707-1592537f64c8`）。
控制器不编写/修改任何被测实现；只冻结输入、派发、跑闸门、分析。

## 问题

原 P0-1（`20261115_p01`）证明：同一批 32 个 baseline 失败产物，修复时给契约（rc）
比不给（r0）显著更好（10/32 vs 25/32，b=15 c=0，精确 McNemar p≈6.1e-5），
但修复模型只有 DeepSeek-Flash 一个。本批把**修复模型换成 Qwen4-Max**，
其余条件逐字不变，检验"契约的价值在修复阶段"是否跨模型成立。

**单模型复现：本批只有 Qwen4-Max，不能外推到模型家族。**

## 1. 修复模型与配置

| 项 | 值 |
|---|---|
| 模型 ID | `Qwen4-Max`（app modelKey `qmodel_latest`，模型目录 displayName） |
| 推理档 | `high`（目录 defaultEffort=high；会话 runtime-config `reasoningEffort=null` → 采用默认档） |
| 派发模式 | agentic-session（builtin `create_chat_session`，每单元一个全新会话/上下文，有文件与命令工具） |
| 模型选择 | 会话模型继承（不传 model；原 qwen4 批次已证实显式 `model=qmodel_latest` 被 host 拒绝：`CHAT_SESSION_MODEL_SELECTION_REJECTED`） |
| WORKERS | 3（并发会话数） |
| 隔离档位 | **弱**（仅提示词约束；会话以 root 跑在同一主机，可读全盘；事后做泄漏抽查，见 §6） |
| 轮数 | 单轮，不给 hidden 反馈（与原批一致） |

### 1.1 模型身份证明

- 控制器会话 runtime-config（host 侧转录
  `~/.qoder-cn/projects/-root-vibe-coding--os---------------/bed48c07-b46d-48c7-807f-44895224bc81.jsonl`）：
  `"model":"qmodel_latest","reasoningEffort":null`。
- `chat.sessions/getModels` 目录（2026-11-17 读取）：`qmodel_latest` 唯一对应
  displayName `Qwen4-Max`，defaultEffort=high。
- 烟测会话（派发前）：prompt 要求 "reply with the token OK"；其 runtime-config
  必须为 `model=qmodel_latest`，原文存 `logs/model_identity/`。
- 逐单元：会话创建后读取其 runtime-config 行，确认 `model=qmodel_latest`，
  原文存 `logs/model_identity/<unit>--<arm>.json` 并记入 `dispatch_log.jsonl`。
  **任何单元解析出的模型不是 `qmodel_latest` → 停止批次。**

## 2. 队列（不重新生成，逐字复用原批冻结产物）

32 个产物与原批 `20261115_p01/units.tsv` 完全一致（SHA-256 逐一校验）：

| 生成模型 | 任务 | 重复 | 数量 |
|---|---|---|---|
| v4-pro | syscall | 1–5 | 5 |
| v4-pro | capability | 1–3 | 3 |
| v4-pro | allocator | 1–5 | 5 |
| v4-pro | concurrency | 1–5 | 5 |
| flash | allocator | 1–5 | 5 |
| flash | syscall | 1–5 | 5 |
| flash | concurrency | 1,3,4,5 | 4 |

冻结源：`20261115_p01/verification/<unit>/baseline/<impl>`（本批再复制一份到
`verification/<unit>/baseline/` 并复跑基线闸门存档，判定以原批基线 FAIL 队列为准）。

## 3. 两臂与输入（与原批逐字一致）

- **r0（repair-only，无契约）**：允许读 `{IMPL}`、`{HDR}`、`test_visible.c`、`EVIDENCE.md`。
- **rc（repair+contract）**：额外允许读 `contract.md`（逐字复制既有已验证契约）。
- 每单元工作区从原批 `workspaces/<unit>/<arm>/` **逐字节复制**：
  实现文件、`task/`（SPEC.md、头文件、test_visible.c）、`EVIDENCE.md`（两臂逐字相同、
  不含契约条款）、rc 的 `contract.md`。复制后逐文件 SHA-256 与原批比对。
- 修复提示词：原批 `gen_workflow.py` 的 `repairPrompt` 模板**逐字**渲染，
  只替换工作目录路径（`{DIR}`）与文件名；system prompt 逐字同原批。
  渲染结果存每单元 `PROMPT.md`，哈希入 MANIFEST。
- 契约哈希（与原批/跨模型批次一致）：
  T1 `510795ab…`、T3 `1b2adc97…`、T4 `456d5cd4…`、T6 `2e9c8c12…`（完整值见 MANIFEST）。

## 4. 闸门（控制器独立跑，不采信修复会话自述）

与 `20261115_p01/p01_verify.py` **完全同一逻辑**（脚本逐行复用，只改路径）：

1. visible：`gcc -std=c11 -O1 -g -I task task/test_visible.c <IMPL>`，退出 0 且含 `VISIBLE TESTS PASSED`；
2. hidden 默认：同 flags 编 `harness/test_hidden.c`，退出 0；
3. seeds 1..20：同一 hidden 二进制逐 seed，20/20 干净（124=hang，139/负数=crash）；
4. probe（syscall/concurrency/capability）：`FAIL` 项为 0；
5. ASan/UBSan：`-fsanitize=address,undefined -fno-sanitize-recover=all` 编 hidden，
   只看诊断文本；hidden 断言失败导致的非零退出不算 sanitizer 失败；
6. allocator 额外：封存 18 项审计（`experiments/exp_c/audit/audit.c`）18/18，hang 记 FAIL。

任一失败 = 该修复单元 FAIL。超时：默认 180s、每 seed 60s（同原批）。
原始 stdout/stderr/退出码全部落盘 `verification/<unit>/<arm>/gate/`。

## 5. 结局与分析计划

- **主要结局**：每单元闸门 PASS/FAIL；每产物两臂配对，精确 McNemar
  （b=rc 过/r0 不过，c=反向）。
- 分任务、分生成模型（v4pro/flash）表格；r0、rc 修复成功率。
- 与原批（DeepSeek-Flash 修复：r0 10/32、rc 25/32、b=15 c=0）做**描述性对比**；
  跨修复模型的差异不做显著性检验声明（批次日期、provider、隔离层级不同）。
- 次要：changed（实现是否被改动）、失败检查名族前后变化、no_fix 计数。
- p 值探索性，不做多重校正后的强结论；措辞用"支持/估计/关联"。
- scipy 可用则用 `binomtest`（同原批），否则纯 Python 精确二项。

## 6. 隔离与泄漏抽查（弱档必做）

- 工作区只含任务三件套 + 实现 + EVIDENCE.md（rc 另有 contract.md）；
  提示词逐字含隔离条款（禁读其它目录/套件、禁上网）。
- 修复期控制器不向修复会话提供 hidden/probe/ASan 源码或输出。
- 事后抽查：扫描全部修复会话转录与产物，检查 hidden 检查名源码片段、
  harness/probe 路径、`test_hidden`/`probe_edges` 文件名等泄漏痕迹；结果写 REPORT 限制章节。

## 7. 停止规则与偏差

- 任一单元会话解析模型 ≠ `qmodel_latest` → 停止。
- 连续 5 个单元同一 provider 基础设施错误 → 停止。
- 单元无产出/工具报错 → 记 missing，attempt-02 重试一次；不算模型能力失败。
- 不因个别单元失败停批；全部 64 单元跑完（除非用户叫停）。
- 不改契约、可见测试、闸门、判定；不修改原批与任何既有结果/runs/论文。
- 已知偏差（相对原批）：
  - D1：修复模型 DeepSeek-Flash → Qwen4-Max（本批的实验变量）。
  - D2：派发机制 CreateWorkflow 子代理 → `create_chat_session` 独立会话
    （host 现不支持显式选模型；继承 + runtime-config 逐单元取证）。
  - D3：隔离档位由 workflow 隔离目录变为弱隔离（同机 root，仅提示词约束），
    与 mm/qwen4 生成批次同档；事后泄漏抽查。
- 全部偏差记录在 `DEVIATIONS.md`。

## 8. 工具链

gcc (Ubuntu 11.4.0) 11.4.0；Python 3.10.12；scipy（若可用）。