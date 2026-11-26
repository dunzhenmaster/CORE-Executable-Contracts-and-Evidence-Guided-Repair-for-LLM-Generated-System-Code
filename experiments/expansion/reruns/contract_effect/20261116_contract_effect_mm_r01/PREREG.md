# 预注册：契约有效性跨模型实验（MiniMax-M3.1-Flash）

登记时间：2026-11-16（**任何生成/修复之前**）
批次 ID：`20261116_contract_effect_mm_r01`
批次目录：`experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/`

## 1. 模型、派发与配置

| 项 | 值 |
|---|---|
| 模型 ID | `MiniMax-M3.1-Flash`（应用目录 modelKey `mmodel`；显示名 MiniMax-M3.1-Flash） |
| 推理档 | `none` —— `create_chat_session` 未暴露推理档参数，不做任何档位声明 |
| 派发模式 | A（agentic session）：内置 `create_chat_session`，每单元一个**全新上下文**会话，子代理在本机读写文件并运行 gcc |
| 模型身份证据 | 预检烟测（`/tmp/qoder_smoke_mm`）中子会话自报模型为 `MiniMax-M3.1-Flash`，与本会话模型一致；host 侧显式 `model=mmodel` 对本远端目标被拒（`CHAT_SESSION_MODEL_SELECTION_REJECTED`），故身份＝会话模型 |
| 任务 | T1 allocator、T3 syscall、T4 concurrency、T6 capability |
| 臂 | `baseline`（A0）、`contract`（A1）、`contract+repair`（A2） |
| 每格重复 | 5 个独立上下文（`replicate-01..05`，**不是采样 seed**） |
| 生成单元 | 4 任务 × 5 重复 × 2 臂 = **40**（A0/A1）；A2 只对 A1 闸门失败单元修复 |
| A3 `baseline+repair` | **不跑**（协议 §5 列为可选、非默认，用户未要求） |
| 并发 | WORKERS = 3 |
| Anthropic 模型 | 不测 |
| 参考/隐藏/探针/ASan | 控制器独立运行；生成与修复代理不可见 |

单模型复现：本批只有 MiniMax-M3.1-Flash，不能外推到模型家族。

## 2. 隔离档位（弱）与事后泄漏检查

隔离档位：**弱**。子会话以 root 身份运行在同一台机器上，文件系统可读范围未被内核级限制；
hidden / probe / ASan 源码位于项目树内，技术上可读（与 2026-11-15 的 ZCode 批次同档）。

- 提示词逐字禁止读取 `reference/`、`harness/`、`variants/`、`runs/` 与任何其它目录；
- 生成单元目录内只有三件套（+契约臂的 `contract.md`）与 `PROMPT.md`；
- **事后泄漏检查（必做）**：冻结后扫描每个产物，检查是否出现 hidden 测试名、probe 检查名、
  隐藏套件源码片段或 oracle 特征串；命中即在报告中单列，不计入"干净"结论。

## 3. 任务、契约与输入哈希

契约**逐字复制**到契约臂单元目录的 `contract.md`，不改写。

| 任务 | 套件 | 头文件 | 实现 | 契约文件 | 契约 SHA-256 |
|---|---|---|---|---|---|
| T1 | `own_case_allocator` | `allocator.h` | `allocator.c` | `experiments/expansion/contracts/allocator.md` | `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b` |
| T3 | `own_case_syscall` | `syscall.h` | `syscall.c` | `rq6/contracts/syscall.md` | `1b2adc975d814db9057e804422af9023c903e33d3b4303827477e30320d9cc84` |
| T4 | `own_case_concurrency` | `kernel.h` | `kernel.c` | `rq6/contracts/kernel.md` | `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3` |
| T6 | `own_case_capability` | `capability.h` | `capability.c` | `rq6/contracts/capability.md` | `2e9c8c12ed3ee632b20a42df8965ab2248e93d5c166b418a88a17b4687bfcf88` |

### 3.1 提示词哈希

| 提示词 | 文件 | SHA-256 |
|---|---|---|
| A0 baseline | `rq6/prompts/baseline.md` | `084c6b17b5a1c291ad2e4a73567e4c9b78ded11520a0442270cbc31a7c96fb19` |
| A1 contract | `rq6/prompts/core.md` | `4e521d28ea4cef171b1e3788f0ed231a1ad102e2e89271995e2877490ff5dfc4` |
| A2 repair | `rq6/prompts/repair.md` | `2f9fe12ff893a633477f6d5a8a0e97d0998b1bedceb8148dfbaf09c9ae95c778` |

替换变量只有 `{DIR}`、`{HDR}`、`{IMPL}`；提示词正文**逐字不改**，派发内容即渲染后的原文。

### 3.2 任务输入哈希

| 任务 | SPEC.md | 头文件 | test_visible.c |
|---|---|---|---|
| T1 | `ee48cc9b7808cde952afe6dcc186bebf5d6a09ac6216de03ff8c964386e1ef88` | `576070c30b04c25335e353d3214a0a9cf7ab52fa960eea46879019bf4ae92e6f` | `c16864629756bd61dc3bdffa62ff1ddf8919ecf86ab57f2b835372463e4d3813` |
| T3 | `a0a58c76e0298b7257c3549f863902d76b7f369c6cf9bdad2316d3e4b810b1d1` | `5937f8c3b649a344751157f0dfefe7df1c7b445678c70540afd2b50bbdc67446` | `c6b96f6980e8acf67849531c378ad52b24b6e0aff24c2864c5972fe39f4e568c` |
| T4 | `6628951d921e306112853a0478debc58dd7aee4d6686541ed8726f891e194a52` | `77af72ea7d6dc137f5fa106b8e96cbf36977c5de30d462251a1b0af0fc0785e2` | `9f622c6d669fd40c7c572f0c5faa523ea013eece6cd40516c01896fcc717bdd8` |
| T6 | `f2808ee3efbbbafde125720838d78a6504385d2f1d58ebd73f82f88af5ff19d9` | `9280c467bbf0c8d64bc7f54c9624dbd216d6c52f901b8ef1426756762a8e5923` | `715c9aceca941f89e0d6ea62a858f9ebd442ea2d37940b3186f1476e84f1a5b8` |

### 3.3 Harness 哈希

| 任务 | test_hidden.c | probe_edges.c | requirements.md | run_hidden.sh | run_asan.sh |
|---|---|---|---|---|---|
| T1 | `6d3786c5e989cbe49846510f231c430049cb41e76850f6257e46b0f7299ec56e` | 无（n/a） | `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b` | `34d120c3ef8ee164d2cbbf80db42f375f83884a85d2a8ec02cf234f2772b3ffe` | `0316ed622316b301a2a57f9f0056fee3acb7c4c526e61ac3648a62d8c91a26cd` |
| T3 | `05a3567c009f3ccad718845ea24326a7f31648920450e8a7dce53fdc4efca989` | `7cf0296efd73b36647a0f9e1f115b0f8cd86bf6e5d1fc90eb09b7c7ae9b54ea9` | `72cc143326bd92b0863ffd5072e2d0609b9af9ef40626a25b1ba6f45d7a786d0` | `dfb990ef070c1c4454ea1d53f2b8306c4058c31478d66849149f8bfb9dce0978` | `b6a82f239bfe1211733d243d9bd54cce271c55ea53194ec58e3f62e247be0eee` |
| T4 | `bbe4aa79f1e073835789be8cb9f9b36c56b0998d0927d649309680bfd1f51e81` | `d722532e1c7c5134d240e34115ec792673ead1300cacd3571e0dd0f7bd56fac2` | `80e502f94584bc25ea739777d581c77b155cc45d655df894b86bc73c28e67c27` | `050f16a5cb4258e557f49e32f482bed4e7c72372514dbb003ed7448547e5f022` | `d1727d47192d79b2fa8e9ba741da728c67b89738d36d670204b68c477e161b0e` |
| T6 | `b4c06449f073479fae2c83f19ed227edfc580c24a3c74a3a9aa7266a3e5faef9` | `d9dd8a6b9e26b8cc35fe062f02a45ce8300b821fe6514cdf0690fcdfa3d6fdcd` | `cf20a760ad1f664e863de2992ca9b96d7126b5a34b6413b1435021243fcf316c` | `83b00eb08b4b2007992c5ddebc78c681fe5492f63dbf6a6c5f23ddc18b0a1b19` | `0439649b8503f3fe5d716de49613227358a022f441cc8ed59f73132af02fee82` |

## 4. 臂的精确定义

所有臂的编译命令、停止条件、目录结构相同，**只有契约文件与提示词不同**。

### A0 `baseline`
- 目录：`task/SPEC.md`、`task/{HDR}`、`task/test_visible.c`。
- 提示词：`baseline.md` 逐字替换 `{DIR}`、`{HDR}`、`{IMPL}`。
- 只迭代到 `VISIBLE TESTS PASSED`；**不给 hidden / probe / ASan 任何反馈**。

### A1 `contract`
- 目录多一个 `contract.md`（逐字复制，记录 SHA-256）。
- 提示词：`core.md` 逐字替换。
- 同样只迭代到可见测试通过；不给 hidden 反馈。

### A2 `contract+repair`
- 只对 **A1 未通过全闸门**的产物修复；A1 已通过的不动。
- 工作目录 = A1 目录副本 + `EVIDENCE.md`；可读 `contract.md`、三件任务文件、`EVIDENCE.md`、实现。
- `EVIDENCE.md` 由控制器从 hidden/probe/seed/sanitizer 的**行为层**结果生成：**不贴 hidden 源码、不贴 probe 源码**；
  hidden 首错即返会遮蔽后续故障，故必须并入逐项 probe 的失败项。
- 提示词：`repair.md` 逐字替换；只修根因，不改契约/头文件/测试，不特判证据输入。
- **单轮**；修后重新冻结并重跑全部闸门，必须仍打印 `VISIBLE TESTS PASSED`。

## 5. 主结局与判定

**主结局（A0 vs A1）**：单元级"全闸门通过"率。通过 = visible PASS ∧ hidden 默认 PASS ∧ seeds 1..20 全 PASS ∧ probe 0 失败（T1 记 n/a）∧ ASan/UBSan 无诊断文本。

- visible：退出码 0 且输出 `VISIBLE TESTS PASSED`。
- hidden：退出码 0 且输出 `ALL HIDDEN TESTS PASSED`；T1–T4 支持 seed 的套件另跑 seed 1..20（每 seed 60s 超时记 hang）。
- probe：退出码 0 且无 `FAIL ` / `SKIP ` 行；T1 无 `probe_edges.c`，记 `n/a`。
- sanitizer：**看诊断文本**（`AddressSanitizer` / `runtime error:` / `UndefinedBehaviorSanitizer`），不看退出码；hidden 断言失败导致的非零退出不算 sanitizer 失败。
- 可见失败记 `visible-fail`；无产物/基础设施失败记 `missing`，最多重试一次（`attempt-02`），不进分母。

**A1 vs A2**：同一产物修复前后配对。修复后全闸门通过 = `root_cause_fix`；仍失败 = `no_fix`；A1 已通过的单元 A2 记 `not_needed`。

次级判定（单列报告，不并入 PASS）：T1 封存 18 项审计、T4 `t4_stateful.py` 200 场景、T6 盲写 16 项（见 REPORT 限制）。

## 6. 分析计划

1. **逐模型 × 逐任务 × 逐臂**报告通过数（n=5），不先合并成单一比例。
2. **A0 vs A1**：两臂是独立重复，**不做 McNemar**。每任务 2×2 Fisher 精确检验 + 比例差的 Newcombe 95% CI；
   跨任务用随机截距 logistic（`logit p = α + β·arm + u_task`）估计 β，报告 OR 与 95% CI，附任务固定效应敏感性分析。
3. **A1 vs A2**：同一产物配对，精确 McNemar；报告修复成功率与失败项变化。
4. **失败族**：hidden 检查名 / probe 检查名频次，逐条对照契约，区分"契约写明但模型仍漏"与"契约未写到"。
5. 多重比较：只报 p 值，标注探索性、未校正；措辞用"支持 / 估计 / 关联"，不写"证明"。
6. 某格 5/5 或 0/5 饱和时不追加重复，只报告饱和。
7. 与既有数据定性对照：DeepSeek（v4-pro baseline 10/35 → CORE r0 31/35 → final 35/35；flash 15/35 → 27/35 → 35/35）、
   P0-1（32 个 baseline 失败产物 × 无契约修复/有契约修复：r0 10/32、rc 25/32，配对 McNemar b=15 c=0 p=6.1e-5）、
   以及同日 Kimi / GLM-5.3-Flash 契约效应批次。

## 7. 停止规则与偏离

- 固定 5 重复/格、3 臂口径；不因中途失败停批；40 个生成单元全部跑完（除非用户叫停）。
- 缺失/基础设施失败最多重试一次（`attempt-02`）；仍缺失记 `missing`，不算模型能力失败，也不换模型。
- 修复只做一轮；仍失败记 `no_fix`。
- 契约与隐藏套件语义冲突、导致同一产物无法同时满足时：停止并报告契约缺陷，不改契约迁就模型。
- 不跑 T5 / T9b / T14；不为凑任务临时写契约。
- 连续 5 个单元同源基础设施失败 → 停止并报告。
- 所有偏离写入 `DEVIATIONS.md`；后补口径一律进 DEVIATIONS。

## 8. 隔离与记录

- 生成代理只读单元目录内文件；禁止读 `reference/`、`harness/`、`variants/`、`runs/`、其它臂/模型/任务目录，禁止上网。
- hidden、probe、ASan 只在控制器侧运行；生成/修复目录不得出现 hidden 源码、probe 源码或测试二进制。
- 不修改 `own_case_*`、`experiments/expansion/` 既有结果、现有 `runs/`、`cases.csv`、论文；只写本批次目录。
- 不采信生成/修复代理自述；所有闸门由控制器独立复跑；`VISIBLE TESTS PASSED` 必须由控制器自己编译运行确认。
- 产物冻结后才验证；冻结后被改写则重新冻结、重新验证，以最终哈希为准，并记入 DEVIATIONS。
- 每单元落盘 `PROMPT.md`（逐字）与 `dispatch.json`（会话 id、模型标识、时间、轮数、状态）。

## 9. 单元矩阵

生成目录：`/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/<TASK>/<arm>/runN/`

| 任务 | baseline | contract | contract+repair |
|---|---:|---:|---:|
| T1 | 5 | 5 | 仅 A1 闸门失败单元 |
| T3 | 5 | 5 | 仅 A1 闸门失败单元 |
| T4 | 5 | 5 | 仅 A1 闸门失败单元 |
| T6 | 5 | 5 | 仅 A1 闸门失败单元 |
| **合计** | **20** | **20** | **≤20** |

## 10. 预检记录（2026-11-16，生成之前）

- 必需协议文件：全部存在（`experiments/expansion/{PREREG,MATRIX,results_v4pro_B}.md`、`verify_v4pro_{a,b}.py`、
  `rq6/prompts/{baseline,core,repair}.md`、四份契约、`reruns/p0/20261115_p01/{PREREG,ANALYSIS}.md`）。
- 工具链：`gcc (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0`、`Python 3.10.12`、`scipy 1.8.0`。
- 派发烟测：子会话在本机跑通（cwd=项目根、root、有工具、可写文件），自报模型 `MiniMax-M3.1-Flash`。
- **仪器校准**：控制器用同一套闸门跑 4 个参考实现 → 4/4 全闸门 PASS（`results_refcheck.csv`，`verification/refcheck/`）。
