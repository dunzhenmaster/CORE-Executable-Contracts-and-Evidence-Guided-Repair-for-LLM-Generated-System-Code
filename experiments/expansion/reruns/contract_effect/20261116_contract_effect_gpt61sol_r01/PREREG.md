# 预注册：契约有效性对照实验（GPT 家族面板：gpt-6.1-sol + 3 个 astra 复用）

登记时间：2026-11-16T08:14:46.165937+00:00（**任何新生成派发之前**）
批次 ID：`20261116_contract_effect_gpt61sol_r01`
状态：generation-not-yet-dispatched

## 0. 模型配置（关键说明）

- 新生成模型：**`openai/gpt-6.1-sol`**。该模型在 `ListModels` 中只有 `disabled/enabled` 两个推理档，
  **没有 high 档**。用户要求“思考深度开到 high 以节省成本”，但协议禁止填写不存在的档位、
  禁止静默替换；因此本批按该模型**唯一可用档 `enabled`** 派发，并在本预注册与最终报告中
  把这一事实作为偏离写明。`enabled` 即该模型默认档。
- 面板口径（用户 2026-11-16 指示）：**GPT 家族一律视为同一个 GPT 模型面板**，不区分
  astra / sol。
- 复用：其他 agent 已用 `gpt-6-astra` 生成的 3 个单元直接并入本面板：
  - T1 baseline replicate-01
  - T1 contract replicate-01
  - T3 baseline replicate-01
  这些单元**不重新生成**；主控用本批次 gate 独立复验（不采信任何自述/旧结果），
  若复验失败则按后续补救（见 §6）。
- 其余 **37 个单元**（T1 baseline r2–r5、T1 contract r2–r5、T3 baseline r2–r5、
  T3 contract r1–r5、T4 全部 10 个、T6 全部 10 个）由 `openai/gpt-6.1-sol$$enabled` 新生成。

## 1. 问题与设计

与 `20261115_contract_effect_glm53flash_r01` 同一问题：同一任务、同一模型（家族）、同一
隐藏 oracle，只改变“有没有契约”，检验：
- A0→A1：契约单独是否降低隐藏义务违反率（baseline vs contract）。
- A1→A2：对 A1 隐藏闸门失败的产物做一轮根因修复的增量（contract vs contract+repair）。

任务只取 **T1/T3/T4/T6**（有已验证契约）。不会临时写新契约、不跑 T5/T9b/T14。

## 2. 三个臂（与 GLM 批次一致）

### A0 baseline
- 单元目录只有 `task/SPEC.md`、`task/{HDR}`、`task/test_visible.c`；提示词
  `rq6/prompts/baseline.md` 逐字替换 `{DIR}`/`{HDR}`/`{IMPL}`；只迭代到
  `VISIBLE TESTS PASSED`；不给 hidden 反馈。

### A1 contract
- 多一个 `contract.md`，内容**逐字**复制（哈希见 §7）；提示词 `rq6/prompts/core.md` 逐字。

### A2 contract+repair
- 只修 A1 visible 通过且隐藏闸门失败的产物；`EVIDENCE.md` 由主控生成（检查名、
  观测/期望、复现要点，不含 hidden 源码）；提示词 `rq6/prompts/repair.md` 逐字；
  只修根因、一轮；修完必须仍 `VISIBLE TESTS PASSED`。
- A2 的修复模型 = `openai/gpt-6.1-sol$$enabled`（与多数新生成单元一致）。

## 3. 隔离与冻结

- 生成代理只读本单元 `task/` 三件（A1 加 `contract.md`）；不得读 `reference/`、`harness/`、
  `variants/`、`runs/` 或其它单元，不得上网。
- T1 的 `own_case_allocator/task/` 里的旧 `allocator.c`/`test_visible.exe` 不复制。
- hidden/probe/ASan 只在主控侧运行。
- **workflow 完全 terminal 后才冻结**；只有 workflow 只回传“路径 + 可见末行”，
  不再写实现（本批生成脚本不写文件，只读产物路径并收集报告，最大限度避免迟写）。
- 冻结即复制到 `units/gpt-family/...` 并计算 SHA-256；astra 复用单元从原冻结目录复制
  （已 hash 一致）。

## 4. 判定（gate）

`final = PASS` 当且仅当：
1. visible：exit 0 且 `VISIBLE TESTS PASSED`；
2. hidden：exit 0 且 `ALL HIDDEN TESTS PASSED`；
3. seed 扫描：rng 1..20 全部 exit 0（四套件都接受 seed）；
4. probe：T3/T4/T6 `probe_edges.c` 无 `FAIL` 检查（T1 无 probe，记 n/a）；
5. ASan/UBSan：**看诊断文本不看退出码**（`run_asan.sh` 复用 hidden，hidden 断言失败
   退出 1 不算 sanitizer 失败）。

`escaped` = visible 过但任一隐藏检查失败；`visible-fail` = 可见测试不过；`missing` =
基础设施失败（不计为模型失败，最多重试一次）。

## 5. 分析计划

- 每任务 × 臂 PASS 数（n=5）；A0 vs A1 独立重复 → 每任务 Fisher exact + 合并 Fisher、
  跨任务高斯-埃尔米特随机截距 logistic（与 GLM 批次同一自写实现，statsmodels 不可用）、
  任务固定效应敏感性分析（完全分离时不报 OR）。
- A1 vs A2：同一产物修复前后，精确 McNemar；修复成功率。
- 失败族频次；区分“契约写明但模型仍漏”与“契约未写到”。效应量 OR + Wilson CI。
- 因 GPT 面板混有两个模型：主分析以“面板”为单位（用户口径），并附按来源模型
  （astra 3 单元 vs sol 37 单元）的分层描述，不做模型间统计推断。

## 6. 停止、排除与偏离

- 37 个新单元全部跑完；不因中途失败停批。
- 每格固定 5 个；0/5 或 5/5 饱和不追加。
- 与“契约口径不一致”的失败不会写进产物缺陷；若多个产物一致读错同一约定，先查契约。
- 任何偏离写入 `DEVIATIONS.md`（时间+原因）；批次不完整则在报告标 `incomplete`。

## 7. 哈希（派发前）

### 提示词（rq6/prompts）
- baseline.md `084c6b17b5a1c291ad2e4a73567e4c9b78ded11520a0442270cbc31a7c96fb19`
- core.md `4e521d28ea4cef171b1e3788f0ed231a1ad102e2e89271995e2877490ff5dfc4`
- repair.md `2f9fe12ff893a633477f6d5a8a0e97d0998b1bedceb8148dfbaf09c9ae95c778`

### 契约
- T1 `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b`
- T3 `1b2adc975d814db9057e804422af9023c903e33d3b4303827477e30320d9cc84`
- T4 `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3`
- T6 `2e9c8c12ed3ee632b20a42df8965ab2248e93d5c166b418a88a17b4687bfcf88`

### 任务三件套 / harness（逐文件见 MANIFEST.json；此处摘要）
- T1: SPEC.md `ee48cc9b7808cde952afe6dcc186bebf5d6a09ac6216de03ff8c964386e1ef88`, allocator.h `576070c30b04c25335e353d3214a0a9cf7ab52fa960eea46879019bf4ae92e6f`, test_visible.c `c16864629756bd61dc3bdffa62ff1ddf8919ecf86ab57f2b835372463e4d3813`
- T3: SPEC.md `a0a58c76e0298b7257c3549f863902d76b7f369c6cf9bdad2316d3e4b810b1d1`, syscall.h `5937f8c3b649a344751157f0dfefe7df1c7b445678c70540afd2b50bbdc67446`, test_visible.c `c6b96f6980e8acf67849531c378ad52b24b6e0aff24c2864c5972fe39f4e568c`
- T4: SPEC.md `6628951d921e306112853a0478debc58dd7aee4d6686541ed8726f891e194a52`, kernel.h `77af72ea7d6dc137f5fa106b8e96cbf36977c5de30d462251a1b0af0fc0785e2`, test_visible.c `9f622c6d669fd40c7c572f0c5faa523ea013eece6cd40516c01896fcc717bdd8`
- T6: SPEC.md `f2808ee3efbbbafde125720838d78a6504385d2f1d58ebd73f82f88af5ff19d9`, capability.h `9280c467bbf0c8d64bc7f54c9624dbd216d6c52f901b8ef1426756762a8e5923`, test_visible.c `715c9aceca941f89e0d6ea62a858f9ebd442ea2d37940b3186f1476e84f1a5b8`
- T1 harness: test_hidden.c `6d3786c5e989cbe49846510f231c430049cb41e76850f6257e46b0f7299ec56e`, requirements.md `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b`, run_hidden.sh `34d120c3ef8ee164d2cbbf80db42f375f83884a85d2a8ec02cf234f2772b3ffe`, run_asan.sh `0316ed622316b301a2a57f9f0056fee3acb7c4c526e61ac3648a62d8c91a26cd`
- T3 harness: test_hidden.c `05a3567c009f3ccad718845ea24326a7f31648920450e8a7dce53fdc4efca989`, requirements.md `72cc143326bd92b0863ffd5072e2d0609b9af9ef40626a25b1ba6f45d7a786d0`, run_hidden.sh `dfb990ef070c1c4454ea1d53f2b8306c4058c31478d66849149f8bfb9dce0978`, run_asan.sh `b6a82f239bfe1211733d243d9bd54cce271c55ea53194ec58e3f62e247be0eee`, probe_edges.c `7cf0296efd73b36647a0f9e1f115b0f8cd86bf6e5d1fc90eb09b7c7ae9b54ea9`
- T4 harness: test_hidden.c `bbe4aa79f1e073835789be8cb9f9b36c56b0998d0927d649309680bfd1f51e81`, requirements.md `80e502f94584bc25ea739777d581c77b155cc45d655df894b86bc73c28e67c27`, run_hidden.sh `050f16a5cb4258e557f49e32f482bed4e7c72372514dbb003ed7448547e5f022`, run_asan.sh `d1727d47192d79b2fa8e8ba741da728c67b89738d36d670204b68c477e161b0e`, probe_edges.c `d722532e1c7c5134d240e34115ec792673ead1300cacd3571e0dd0f7bd56fac2`
- T6 harness: test_hidden.c `b4c06449f073479fae2c83f19ed227edfc580c24a3c74a3a9aa7266a3e5faef9`, requirements.md `cf20a760ad1f664e863de2992ca9b96d7126b5a34b6413b1435021243fcf316c`, run_hidden.sh `83b00eb08b4b2007992c5ddebc78c681fe5492f63bdf6a6c5f23ddc18b0a1b19`, run_asan.sh `0439649b8503f3fe5d716de49613227358a022f441cc8ed59f73132af02fee82`, probe_edges.c `d9dd8a6b9e26b8cc35fe062f02a45ce8300b821fe6514cdf0690fcdfa3d6fdcd`

## 8. 运行环境

- 生成/修复：`CreateWorkflow` 的 `subagent_model=openai/gpt-6.1-sol$enabled`，
  `max_concurrency` 2–3；每个单元一个全新 actor。
- 主控验证：Linux gcc `-std=c11 -O1 -g`，ASan/UBSan `-fno-sanitize-recover=all`，
  ASAN_OPTIONS=detect_leaks=0。
- 批次目录：`/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_gpt61sol_r01`；新生成根目录：`/tmp/20261116_contract_effect_gpt61sol_r01`。

---

# 修正案 A1（2026-11-17，登记于任何替换派发之前；详见 DEVIATIONS D8）

- **面板口径变更**：§0 的"GPT 家族混面板（astra/sol 视为同一 GPT）"口径废止。
  用户决定论文不使用混模型面板；3 个 `gpt-6-astra` 复用单元（T1 baseline r1、
  T1 contract r1、T3 baseline r1）由 `openai/gpt-6.1-sol$enabled` **重新生成并覆写**，
  面板变为单一模型 40/40。原 astra 产物归档 `archive_astra_replaced_20261117/`，不删除。
- **不变项**：任务（T1/T3/T4/T6）、臂（A0/A1/A2）、每格 n=5、逐字提示词
  （baseline.md `084c6b17…`、core.md `4e521d28…`）、契约与三件套哈希（§7）、
  harness 与四道 gate（§4）、分析计划（§5）全部不变；替换工作区在派发前预建并复核哈希。
- **替换生成**：新根 `/tmp/20261117_gpt61sol_replace_astra`，3 个全新独立 actor，
  CreateWorkflow `dwfrun-3b62c46b-b91e-45c6-8514-9ded1534a416`，
  `subagent_model=openai/gpt-6.1-sol$enabled`；主控独立复验，不采信自报。
- **可追溯性**：修正前的首版结果可由归档目录 + 本文件 §0 历史正文重建；修正案只改变
  3 格的来源模型与 sha256，不改变臂结构与统计口径。
