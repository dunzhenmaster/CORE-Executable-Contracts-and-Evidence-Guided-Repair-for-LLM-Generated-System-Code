# 预注册：契约有效性跨模型实验（Kimi K2.8 preview）

登记时间：2026-11-15（**任何生成/修复之前**）
批次 ID：`20261115_contract_effect_kimi_r01`
批次目录：`experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/`

## 1. 模型与配置

| 项 | 值 |
|---|---|
| 模型 ID | `new-provider-2/kimi-k2.8-preview` |
| 推理档 | `enabled` |
| 模型 slug | `kimi-k28-preview` |
| 任务 | T1 allocator、T3 syscall、T4 concurrency、T6 capability |
| 臂 | `baseline`（A0）、`contract`（A1）、`contract+repair`（A2） |
| 每格重复 | 5 个独立上下文（`replicate-01..05`，不是采样 seed） |
| 生成单元 | 4 任务 × 5 重复 × 2 臂 = **40**（A0/A1）；A2 只对 A1 失败单元修复 |
| 参考/隐藏/探针/ASan | 主控独立运行；生成与修复代理不可见 |
| Anthropic 模型 | 不测 |

单模型复现：本批只有 Kimi K2.8 preview，不能外推到模型家族。

## 2. 任务、契约与输入哈希

契约**逐字复制**到契约臂单元目录的 `contract.md`，不改写。

| 任务 | 套件 | 头文件 | 实现 | 契约文件 | 契约 SHA-256 |
|---|---|---|---|---|---|
| T1 | `own_case_allocator` | `allocator.h` | `allocator.c` | `experiments/expansion/contracts/allocator.md` | `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b` |
| T3 | `own_case_syscall` | `syscall.h` | `syscall.c` | `rq6/contracts/syscall.md` | `1b2adc975d814db9057e804422af9023c903e33d3b4303827477e30320d9cc84` |
| T4 | `own_case_concurrency` | `kernel.h` | `kernel.c` | `rq6/contracts/kernel.md` | `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3` |
| T6 | `own_case_capability` | `capability.h` | `capability.c` | `rq6/contracts/capability.md` | `2e9c8c12ed3ee632b20a42df8965ab2248e93d5c166b418a88a17b4687bfcf88` |

### 2.1 提示词哈希

| 提示词 | 文件 | SHA-256 |
|---|---|---|
| A0 baseline | `rq6/prompts/baseline.md` | `084c6b17b5a1c291ad2e4a73567e4c9b78ded11520a0442270cbc31a7c96fb19` |
| A1 contract | `rq6/prompts/core.md` | `4e521d28ea4cef171b1e3788f0ed231a1ad102e2e89271995e2877490ff5dfc4` |
| A2 repair | `rq6/prompts/repair.md` | `2f9fe12ff893a633477f6d5a8a0e97d0998b1bedceb8148dfbaf09c9ae95c778` |

替换变量只有 `{DIR}`、`{HDR}`、`{IMPL}`；提示词正文不改写。

### 2.2 任务输入哈希

| 任务 | SPEC.md | 头文件 | test_visible.c |
|---|---|---|---|
| T1 | `ee48cc9b7808cde952afe6dcc186bebf5d6a09ac6216de03ff8c964386e1ef88` | `576070c30b04c25335e353d3214a0a9cf7ab52fa960eea46879019bf4ae92e6f` | `c16864629756bd61dc3bdffa62ff1ddf8919ecf86ab57f2b835372463e4d3813` |
| T3 | `a0a58c76e0298b7257c3549f863902d76b7f369c6cf9bdad2316d3e4b810b1d1` | `5937f8c3b649a344751157f0dfefe7df1c7b445678c70540afd2b50bbdc67446` | `c6b96f6980e8acf67849531c378ad52b24b6e0aff24c2864c5972fe39f4e568c` |
| T4 | `6628951d921e306112853a0478debc58dd7aee4d6686541ed8726f891e194a52` | `77af72ea7d6dc137f5fa106b8e96cbf36977c5de30d462251a1b0af0fc0785e2` | `9f622c6d669fd40c7c572f0c5faa523ea013eece6cd40516c01896fcc717bdd8` |
| T6 | `f2808ee3efbbbafde125720838d78a6504385d2f1d58ebd73f82f88af5ff19d9` | `9280c467bbf0c8d64bc7f54c9624dbd216d6c52f901b8ef1426756762a8e5923` | `715c9aceca941f89e0d6ea62a858f9ebd442ea2d37940b3186f1476e84f1a5b8` |

### 2.3 Harness 哈希

| 任务 | test_hidden.c | probe_edges.c | requirements.md | run_hidden.sh | run_asan.sh |
|---|---|---|---|---|---|
| T1 | `6d3786c5e989cbe49846510f231c430049cb41e76850f6257e46b0f7299ec56e` | 无（n/a） | `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b` | `34d120c3ef8ee164d2cbbf80db42f375f83884a85d2a8ec02cf234f2772b3ffe` | `0316ed622316b301a2a57f9f0056fee3acb7c4c526e61ac3648a62d8c91a26cd` |
| T3 | `05a3567c009f3ccad718845ea24326a7f31648920450e8a7dce53fdc4efca989` | `7cf0296efd73b36647a0f9e1f115b0f8cd86bf6e5d1fc90eb09b7c7ae9b54ea9` | `72cc143326bd92b0863ffd5072e2d0609b9af9ef40626a25b1ba6f45d7a786d0` | `dfb990ef070c1c4454ea1d53f2b8306c4058c31478d66849149f8bfb9dce0978` | `b6a82f239bfe1211733d243d9bd54cce271c55ea53194ec58e3f62e247be0eee` |
| T4 | `bbe4aa79f1e073835789be8cb9f9b36c56b0998d0927d649309680bfd1f51e81` | `d722532e1c7c5134d240e34115ec792673ead1300cacd3571e0dd0f7bd56fac2` | `80e502f94584bc25ea739777d581c77b155cc45d655df894b86bc73c28e67c27` | `050f16a5cb4258e557f49e32f482bed4e7c72372514dbb003ed7448547e5f022` | `d1727d47192d79b2fa8e9ba741da728c67b89738d36d670204b68c477e161b0e` |
| T6 | `b4c06449f073479fae2c83f19ed227edfc580c24a3c74a3a9aa7266a3e5faef9` | `d9dd8a6b9e26b8cc35fe062f02a45ce8300b821fe6514cdf0690fcdfa3d6fdcd` | `cf20a760ad1f664e863de2992ca9b96d7126b5a34b6413b1435021243fcf316c` | `83b00eb08b4b2007992c5ddebc78c681fe5492f63bdf6a6c5f23ddc18b0a1b19` | `0439649b8503f3fe5d716de49613227358a022f441cc8ed59f73132af02fee82` |

## 3. 臂的精确定义

所有臂的编译命令、停止条件、目录结构相同，**只有契约文件与提示词不同**。

### A0 `baseline`
- 目录：`task/SPEC.md`、`task/{HDR}`、`task/test_visible.c`。
- 提示词：`baseline.md` 逐字替换 `{DIR}`、`{HDR}`、`{IMPL}`。
- 只迭代到 `VISIBLE TESTS PASSED`；不给 hidden/probe/ASan 反馈。

### A1 `contract`
- 目录多一个 `contract.md`（逐字复制，记录 SHA-256）。
- 提示词：`core.md` 逐字替换。
- 同样只迭代到可见测试通过；不给 hidden 反馈。

### A2 `contract+repair`
- 只对 **A1 未通过隐藏闸门**的产物修复；A1 已通过的不动。
- 修复工作目录 = A1 目录副本；可读 `contract.md`、三件任务文件、`EVIDENCE.md`、实现。
- `EVIDENCE.md` 由主控从 hidden/probe 失败项生成；不贴 hidden 源码。
- 提示词：`repair.md` 逐字替换；只修根因，不改契约/头文件/测试，不特判。
- 一轮修复；修后重新编译并跑可见测试，必须仍打印 `VISIBLE TESTS PASSED`。

## 4. 主结局与判定

**主结局（A0 vs A1）**：单元级“全闸门通过”率。通过 = visible PASS ∧ hidden 默认 PASS ∧ seeds 1..20 全 PASS ∧ probe 0 失败（T1 记 n/a）∧ ASan/UBSan 无诊断文本。

- hidden：退出码 0 且输出 `ALL HIDDEN TESTS PASSED`；支持 seed 的 4 个套件另跑 seed 1..20。
- probe：退出码 0 且无 `FAIL ` / `SKIP ` 行；T1 无 `probe_edges.c`，记 `n/a`。
- ASan：**看诊断文本**（`AddressSanitizer` / `runtime error:`），不看退出码；hidden 断言失败导致的退出码 1 不算 sanitizer 失败。
- 可见失败记 `visible-fail`；无产物/基础设施失败记 `missing`，最多重试一次（新 `attempt-02`），不进分母。

**A1 vs A2**：同一产物修复前后配对。修复后全闸门通过 = `root_cause_fix`；仍失败 = `no_fix`；A1 已通过的单元 A2 记 `not_needed`。

## 5. 分析计划

1. **逐模型 × 逐任务 × 逐臂**报告通过数（n=5），不先合并成单一比例。
2. **A0 vs A1**：两臂是独立重复，不做 McNemar。每任务做 2×2 Fisher 精确检验与比例差（Newcombe 95% CI）；跨任务用随机截距 logistic（`logit p = α + β·arm + u_task`，`u_task ~ N(0, σ²)`）估计 β，报告 OR 与 95% CI。
3. **A1 vs A2**：同一产物配对，精确 McNemar；报告修复成功率（修复后通过 / 需要修复）与失败项变化。
4. **失败族**：hidden check 名与 probe check 名频次；逐条对照契约，区分“契约写明但模型仍漏”与“契约未写到”（如有）。
5. 小样本 exact test；多重比较标注为探索性、未校正。结论措辞用“支持/估计/关联”，不写“证明”。
6. 若某格 5/5 或 0/5 饱和，不追加重复；只报告饱和。

## 6. 停止规则与偏离

- 固定 5 重复/格；不因中途失败停批；所有 40 个生成单元都跑完。
- 缺失/基础设施失败最多重试一次（新 attempt 目录）；仍缺失记 `missing`。
- 修复只做一轮；仍失败记 `no_fix`。
- 契约与隐藏套件冲突时停止并报告契约有效性问题，不修改契约迁就模型。
- 不跑 T5/T9b/T14；不为凑任务临时写契约。
- 所有偏离写入 `DEVIATIONS.md`；不完整批次在报告标 `incomplete`。

## 7. 隔离与记录

- 生成代理只读单元目录内文件；禁止读 `reference/`、`harness/`、`variants/`、`runs/`、其它臂/模型/任务目录，禁止上网。
- hidden、probe、ASan 只在主控侧运行；生成/修复目录不得出现 hidden 源码或测试二进制。
- 不修改 `own_case_*`、`experiments/expansion/` 既有结果、现有 `runs/`；只写本批次目录。
- 不采信生成/修复代理自述；所有 gate 由主控复跑。
- 产物冻结后才验证；冻结后被改写则重新冻结、重新验证，以最终哈希为准。

## 8. 单元矩阵

`/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/<task>/<arm>/runN/`

| 任务 | baseline | contract | contract+repair |
|---|---:|---:|---|
| T1 | 5 | 5 | 仅 A1 失败单元 |
| T3 | 5 | 5 | 仅 A1 失败单元 |
| T4 | 5 | 5 | 仅 A1 失败单元 |
| T6 | 5 | 5 | 仅 A1 失败单元 |
| **合计** | **20** | **20** | **≤20** |
