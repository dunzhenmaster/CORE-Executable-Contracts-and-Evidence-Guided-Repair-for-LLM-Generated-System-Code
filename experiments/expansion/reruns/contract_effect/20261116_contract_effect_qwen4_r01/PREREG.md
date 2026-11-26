# 预注册：契约有效性实验（Qwen4-Max）

登记时间：2026-11-16（**任何生成/修复之前**）
批次 ID：`20261116_contract_effect_qwen4_r01`
批次目录：`experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/`
控制器：本会话（Qoder Desktop，远端 workspace `39149f0b-5b24-4823-8707-1592537f64c8`）。
控制器不编写/修改任何被测实现；只派发、冻结、跑闸门、分析。

## 1. 模型与配置

| 项 | 值 |
|---|---|
| 模型 ID | `Qwen4-Max`（app modelKey `qmodel_latest`，模型目录 displayName） |
| 推理档 | `high`（目录 defaultEffort=high；会话 runtime-config `reasoningEffort=null` → 采用默认档；逐单元 runtime-config 落盘为证） |
| 派发模式 | 模式 A 等价：agentic-session（builtin `create_chat_session`，每单元一个全新会话/上下文，有文件与命令工具） |
| 任务 | T1 allocator、T3 syscall、T4 concurrency、T6 capability |
| 臂 | `baseline`（A0）、`contract`（A1）、`contract+repair`（A2，仅对 A1 闸门失败产物，单轮） |
| A3 | 不跑（可选臂，用户未要求） |
| 每格重复 | 5 个独立上下文（`replicate-01..05`，**不是随机种子**） |
| 生成单元 | 4 任务 × 5 重复 × 2 臂 = **40** |
| WORKERS | 3（并发会话数；协议建议 2–3） |
| 隔离档位 | **弱**（仅提示词约束；会话以 root 跑在同一主机，可读全盘；事后做泄漏抽查，见 §6） |
| Anthropic | 不测；T5/T9b/T14 不跑 |

**单模型复现：本批只有 Qwen4-Max，不能外推到模型家族。**

### 1.1 模型身份证明（预检烟测，2026-11-16）

- 显式 `model=qmodel_latest` 传给 `create_chat_session` 被 host 拒绝
  （`CHAT_SESSION_MODEL_SELECTION_REJECTED: unsupported`，与 mm 批次 D2 相同）。
- 改为**会话模型继承**：不传 model，会话继承本控制器会话的保存模型。
- 烟测会话 `aa989cf0-2381-5eb2-afb3-239387ccba1b`：prompt 要求 "reply with the token OK"，
  返回 `OK`（子会话拒绝自报模型名，不采信自述）。
- **host 侧证据**：本地会话转录
  `~/.qoder-cn/projects/-root-vibe-coding--os---------------/<sessionId>.jsonl`
  的 `runtime-config` 记录：控制器会话与烟测会话均为 `"model":"qmodel_latest"`。
  `qmodel_latest` 在 `chat.sessions/getModels` 目录中唯一对应 displayName `Qwen4-Max`。
- 逐单元执行时：每个单元会话创建后读取其 `runtime-config` 行，确认 `model=qmodel_latest`，
  原文存入该单元 `dispatch.json` 与 `logs/model_identity/`。**任何单元解析出的模型不是
  `qmodel_latest` → 停止批次**（硬约束 2）。

## 2. 任务、契约与输入哈希（生成前冻结）

契约**逐字复制**到契约臂单元目录的 `contract.md`，不改写。
每单元只复制三件：`SPEC.md`、头文件、`test_visible.c`
（`own_case_allocator/task/` 里的 `allocator.c`、`test_visible.exe` 等一律排除）。

| 任务 | 套件 | 头文件 | 实现 | 契约文件 | 契约 SHA-256 |
|---|---|---|---|---|---|
| T1 | `own_case_allocator` | `allocator.h` | `allocator.c` | `experiments/expansion/contracts/allocator.md` | `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b` |
| T3 | `own_case_syscall` | `syscall.h` | `syscall.c` | `rq6/contracts/syscall.md` | `1b2adc975d814db9057e804422af9023c903e33d3b4303827477e30320d9cc84` |
| T4 | `own_case_concurrency` | `kernel.h` | `kernel.c` | `rq6/contracts/kernel.md` | `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3` |
| T6 | `own_case_capability` | `capability.h` | `capability.c` | `rq6/contracts/capability.md` | `2e9c8c12ed3ee632b20a42df8965ab2248e93d5c166b418a88a17b4687bfcf88` |

### 2.1 提示词哈希（逐字使用，只替换 {DIR}/{HDR}/{IMPL}）

| 提示词 | 文件 | SHA-256 |
|---|---|---|
| A0 baseline | `rq6/prompts/baseline.md` | `084c6b17b5a1c291ad2e4a73567e4c9b78ded11520a0442270cbc31a7c96fb19` |
| A1 contract | `rq6/prompts/core.md` | `4e521d28ea4cef171b1e3788f0ed231a1ad102e2e89271995e2877490ff5dfc4` |
| A2 repair | `rq6/prompts/repair.md` | `2f9fe12ff893a633477f6d5a8a0e97d0998b1bedceb8148dfbaf09c9ae95c778` |

### 2.2 任务输入哈希

| 任务 | SPEC.md | 头文件 | test_visible.c |
|---|---|---|---|
| T1 | `ee48cc9b7808cde952afe6dcc186bebf5d6a09ac6216de03ff8c964386e1ef88` | `576070c30b04c25335e353d3214a0a9cf7ab52fa960eea46879019bf4ae92e6f` | `c16864629756bd61dc3bdffa62ff1ddf8919ecf86ab57f2b835372463e4d3813` |
| T3 | `a0a58c76e0298b7257c3549f863902d76b7f369c6cf9bdad2316d3e4b810b1d1` | `5937f8c3b649a344751157f0dfefe7df1c7b445678c70540afd2b50bbdc67446` | `c6b96f6980e8acf67849531c378ad52b24b6e0aff24c2864c5972fe39f4e568c` |
| T4 | `6628951d921e306112853a0478debc58dd7aee4d6686541ed8726f891e194a52` | `77af72ea7d6dc137f5fa106b8e96cbf36977c5de30d462251a1b0af0fc0785e2` | `9f622c6d669fd40c7c572f0c5faa523ea013eece6cd40516c01896fcc717bdd8` |
| T6 | `f2808ee3efbbbafde125720838d78a6504385d2f1d58ebd73f82f88af5ff19d9` | `9280c467bbf0c8d64bc7f54c9624dbd216d6c52f901b8ef1426756762a8e5923` | `715c9aceca941f89e0d6ea62a858f9ebd442ea2d37940b3186f1476e84f1a5b8` |

### 2.3 harness 哈希（控制器专用，被测模型不可见）

| 任务 | test_hidden.c | probe_edges.c |
|---|---|---|
| T1 | `6d3786c5e989cbe49846510f231c430049cb41e76850f6257e46b0f7299ec56e` | 无（n/a） |
| T3 | `05a3567c009f3ccad718845ea24326a7f31648920450e8a7dce53fdc4efca989` | `7cf0296efd73b36647a0f9e1f115b0f8cd86bf6e5d1fc90eb09b7c7ae9b54ea9` |
| T4 | `bbe4aa79f1e073835789be8cb9f9b36c56b0998d0927d649309680bfd1f51e81` | `d722532e1c7c5134d240e34115ec792673ead1300cacd3571e0dd0f7bd56fac2` |
| T6 | `b4c06449f073479fae2c83f19ed227edfc580c24a3c74a3a9aa7266a3e5faef9` | `d9dd8a6b9e26b8cc35fe062f02a45ce8300b821fe6514cdf0690fcdfa3d6fdcd` |

完整 harness 目录哈希见 MANIFEST.json `harness_sha256`。

## 3. 闸门（控制器独立跑，不采信被测模型自述）

四项全过才 PASS（与 verify_v4pro_a/b、mm 批次一致）：

1. visible：`gcc -std=c11 -O1 -g -I task task/test_visible.c <IMPL>` 后运行，退出 0 且含 `VISIBLE TESTS PASSED`；
2. hidden 默认：同 flags 编 `harness/test_hidden.c`，退出 0 且含 `ALL HIDDEN TESTS PASSED`；
3. seeds 1..20：同一 hidden 二进制逐个 seed 运行，20/20 干净（124=hang，139/负数=crash）；
4. probe：`probe_edges.c` 逐项探针，FAIL/SKIP 行为 0（T1 无 probe，记 n/a）；
5. ASan/UBSan：`-fsanitize=address,undefined -fno-sanitize-recover=all` 编 hidden，
   **只看诊断文本**（AddressSanitizer / runtime error: / UndefinedBehaviorSanitizer）；
   hidden 断言失败导致的非零退出不算 sanitizer 失败。

超时：visible 120s、hidden 120s、每 seed 60s、probe 120s、ASan 120s。原始 stdout/stderr/退出码全部落盘。
次级判定（单列，不并入 PASS）：T1 封存 18 项审计、T4 200 场景、T6 盲测 16 项——本批按既有
mm 批次口径不跑次级审计（闸门与 mm/kimi 批次完全一致，保证跨批可比）；如后续补跑记 DEVIATIONS。

## 4. 结局与分析计划

- **主要结局**：每单元闸门 PASS/FAIL（二值）。报告粒度 = 模型 × 任务 × 臂通过数。
- **次要结局**：失败检查名族（hidden/probe/seed/ASan）、可见测试迭代情况、会话轮数与耗时、token（若可得）。
- A0 vs A1：独立生成，**不配对**；按任务 Fisher 精确检验 + Wilson 95% CI；不跨任务硬合并。
- A1 vs A2：同一产物前后，精确 McNemar（b=A2 过/A1 不过，c=反向）。
- 失败族频次按任务列表，标注"契约写明但模型仍漏" vs "契约未覆盖"。
- p 值均为探索性，不做多重校正后的强结论；措辞用"支持/估计/关联"。
- scipy 1.8.0 可用；否则用协议 §9 的纯 Python 公式。
- 效应量参照：DeepSeek v4-pro baseline 10/35 → CORE r0 31/35 → final 35/35；
  flash 15/35 → 27/35 → 35/35；P0-1 修复配对 r0 10/32 vs rc 25/32（b=15 c=0 p=6.1e-5）。

## 5. 停止规则

- 任一单元会话解析模型 ≠ `qmodel_latest` → 停止。
- 契约与 hidden 语义冲突（同一产物无法同时满足）→ 停止并报告契约缺陷。
- 连续 5 个单元同一 provider 基础设施错误 → 停止。
- 单元无产出/工具报错 → 记 missing，attempt-02 重试一次；不算模型能力失败。
- 不因个别单元失败停批；全部 40 单元跑完（除非用户叫停）。
- 不改契约、可见测试、闸门、判定；不改既有结果/runs/cases.csv/论文。

## 6. 隔离与泄漏抽查（弱档必做）

- 生成目录只含 task/ 三件（+契约臂 contract.md）；提示词逐字含隔离条款。
- 生成/修复期控制器不向被测会话提供 hidden/probe/ASan 源码或输出。
- 事后抽查：扫描全部会话转录与产物，检查是否引用 hidden 检查名源码片段、
  harness/probe 路径、`test_hidden`/`probe_edges` 文件名等泄漏痕迹；结果写 REPORT 限制章节。
- EVIDENCE.md 只含行为层信息（失败检查名、观测 vs 期望、最小复现），不贴 hidden/probe 源码；
  hidden 首错即返的任务用逐项 probe 结果补全。

## 7. 工具链

gcc (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0；Python 3.10.12；scipy 1.8.0。