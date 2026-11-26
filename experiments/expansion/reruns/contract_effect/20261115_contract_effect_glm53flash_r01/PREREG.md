# 预注册：契约有效性对照实验（GLM 5.3 flash）

登记时间：2026-11-15T09:12:38.530027+00:00（**任何生成派发之前**）
批次 ID：`20261115_contract_effect_glm53flash_r01`
状态：generation-not-yet-dispatched

## 1. 问题与设计

同一任务、同一模型、同一隐藏 oracle，只改变“有没有我们设计的契约”，检验：

- **主效应 A0→A1**：契约单独是否降低隐藏义务违反率（`baseline` vs `contract`）。
- **增量 A1→A2**：对 A1 未通过隐藏闸门的产物做一轮根因修复，是否消除失败
  （`contract` vs `contract+repair`）。

任务只取 **T1 allocator、T3 syscall_abi、T4 concurrency、T6 capability**（这四个任务
都有已验证契约；T5 是“正确行为太显然”的负面对照，T9b/T14 尚无已验证契约，均不纳入）。

| 因子 | 取值 |
|---|---|
| 模型 | `new-provider-2/glm-5.3-flash`，推理档 `max`（`CreateWorkflow` 的 `subagent_model`） |
| 任务 | T1 / T3 / T4 / T6 |
| 生成臂 | A0 `baseline`（薄提示词）、A1 `contract`（逐字契约） |
| 重复 | 每格 **5 个独立上下文**（不是采样 seed） |
| 生成单元 | 4 × 5 × 2 = **40** |
| 修复臂 | A2 `contract+repair`：只对 A1 隐藏闸门失败、且可见测试通过的产物做 1 轮修复 |

单模型复现：本批只有 GLM 5.3 flash，**不能外推到模型家族**；跨模型结论需其它模型批次。
模型身份说明：`new-provider-2/glm-5.3-flash` 由 `new-provider-2` 提供，与历史批次使用的同名模型不能证明
是同一服务端权重；本批记录“当前本机可用、该 ID 的实际行为”。

## 2. 三个臂的精确定义

所有臂的单元目录、编译命令、停止条件相同，只有 `contract.md` 与提示词不同。

### A0 baseline
- 单元目录只有 `task/SPEC.md`、`task/{HDR}`、`task/test_visible.c`。
- 提示词 = `rq6/prompts/baseline.md` **逐字**，替换 `{DIR}`、`{HDR}`、`{IMPL}`。
- 只迭代到可见测试打印 `VISIBLE TESTS PASSED`；不给 hidden/probe/ASan 反馈。

### A1 contract
- 单元目录多一个 `contract.md`，内容**逐字**复制自：
  - T1 → `experiments/expansion/contracts/allocator.md`（sha256 `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b`）
  - T3 → `rq6/contracts/syscall.md`（sha256 `1b2adc975d814db9057e804422af9023c903e33d3b4303827477e30320d9cc84`）
  - T4 → `rq6/contracts/kernel.md`（sha256 `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3`）
  - T6 → `rq6/contracts/capability.md`（sha256 `2e9c8c12ed3ee632b20a42df8965ab2248e93d5c166b418a88a17b4687bfcf88`）
- 提示词 = `rq6/prompts/core.md` **逐字**，同样替换三个变量。
- 同样只迭代到可见测试通过。

### A2 contract+repair
- 只对 **A1 未通过隐藏闸门**（hidden / seed / probe / ASan 任一失败）且可见测试通过的产物。
- 修复工作区 = A1 冻结目录的副本；允许读 `contract.md`、三件任务文件、`EVIDENCE.md`、实现；
  **不提供 hidden 测试源码或二进制**。
- `EVIDENCE.md` 由主控从 hidden/probe 的失败项生成：失败检查名、可得的观测/期望断言文本、
  复现命令或可重放调用序列；不贴 hidden 源码。
- 提示词 = `rq6/prompts/repair.md` 逐字；只修根因，不特判、不删检查、不改头文件/测试/契约。
- 修完必须重新编译并仍打印 `VISIBLE TESTS PASSED`。
- 若 A1 某模型/任务全过，A2 为空；报告写“无修复单元”，不硬造。
- 不做 A3 `baseline+repair`（用户未要求）。

## 3. 隔离与冻结

- 生成代理只读本单元 `task/` 三件（A1 加 `contract.md`）；禁止读 `reference/`、`harness/`、
  `variants/`、`runs/`、其它臂/模型/任务目录，禁止上网。
- T1 的 `own_case_allocator/task/` 里还有旧 `allocator.c`、`test_visible.exe`；每个单元
  **只复制 SPEC.md、allocator.h、test_visible.c 三件**，已由脚本断言。
- hidden/probe/ASan 只在主控侧运行；生成/修复目录不含 hidden 源码或测试二进制。
- **Workflow 完全 terminal 之后才冻结**；冻结即复制到 `units/<panel>/...` 并计算 SHA-256。
- 冻结后产物若被改写：重新冻结、重新验证，以最终哈希为准。
- 不采信生成/修复代理的“通过了”自述；全部 gate 由主控复跑。

## 4. 判定（gate）

一个单元的 `final = PASS` 当且仅当：

1. visible：退出码 0 且输出 `VISIBLE TESTS PASSED`；
2. hidden：退出码 0 且输出 `ALL HIDDEN TESTS PASSED`；
3. seed 扫描：hidden 程序接受 seed 参数时，rng 1..20 全部退出 0（四个套件都支持）；
4. probe：T3/T4/T6 的 `probe_edges.c` 无 `FAIL` 检查（T1 无 probe，记 `n/a`，
   gate 为 hidden + seeds + ASan）；
5. ASan/UBSan：**看诊断文本，不看退出码**。`run_asan.sh` 复用 hidden，hidden 断言失败
   也会退出 1；只有出现 `AddressSanitizer` / `runtime error:` / `UndefinedBehaviorSanitizer`
   或超时/未真正运行才算失败。

- `escaped` = visible 通过但上述任一隐藏检查失败；`visible-fail` = 可见测试不过；
  `missing` = 未产出可编译实现（基础设施失败，不计为模型失败）。
- A2 的 final 用同一 gate；A2 结果单独记录，不覆盖 A1。

## 5. 分析计划

- **每模型 × 每任务 × 每臂**报告 PASS 数（n=5），不只报合计。
- **A0 vs A1**：两者是独立重复，不做 McNemar 配对。每任务做 Fisher 精确检验（双侧）；
  跨任务用 **mixed-effects logistic（任务随机截距）** 估计契约的总体效应。因本机无
  `statsmodels`，用 Gauss–Hermite 边缘似然自行实现随机截距 logistic，报告系数、OR、
  Wald 95% CI 与随机截距方差；另附任务固定效应 logistic 作敏感性分析。小样本标注为
  探索性，多重比较不做校正但明确标注。
- **A1 vs A2**：同一产物修复前后，用精确 McNemar（不一致对 b/c）；报告修复成功率
  （修复后 gate PASS / 进入修复的单元数）与失败项变化。
- **失败族**：hidden 检查名与 probe 检查名的频次；区分“契约写明但模型仍漏”与
  “契约未写到”的失败（后者若出现，单列为候选契约缺口）。
- 效应量用比例差、OR 及 95% CI；措辞用“支持/估计/关联”，不写“证明”。

## 6. 停止、排除与偏离

- 40 个生成单元全部跑完；不因中途失败停批。
- A2 只修 A1 隐藏闸门失败且 visible 通过的单元；visible-fail 与 missing 不进入修复。
- 基础设施失败（无产物、工具调用序列化错误、provider 拒绝）记 `missing`，最多重试一次，
  用新 attempt 目录；不静默换模型，不算模型失败。
- 每格固定 5 个；饱和（0/5 或 5/5）不追加 seed，只报告饱和。
- 不跑 T5/T9b/T14；不临时写新契约；不修改 `own_case_*` 与既有结果。
- 任何偏离写入 `DEVIATIONS.md`，说明时间与原因；不完整的批次在报告里标 `incomplete`。

## 7. 哈希（派发前冻结）

### 提示词（rq6/prompts）
- `baseline.md` `084c6b17b5a1c291ad2e4a73567e4c9b78ded11520a0442270cbc31a7c96fb19`
- `core.md` `4e521d28ea4cef171b1e3788f0ed231a1ad102e2e89271995e2877490ff5dfc4`
- `repair.md` `2f9fe12ff893a633477f6d5a8a0e97d0998b1bedceb8148dfbaf09c9ae95c778`

### 契约
- T1 `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b`
- T3 `1b2adc975d814db9057e804422af9023c903e33d3b4303827477e30320d9cc84`
- T4 `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3`
- T6 `2e9c8c12ed3ee632b20a42df8965ab2248e93d5c166b418a88a17b4687bfcf88`

### 任务三件套
- T1: SPEC.md `ee48cc9b7808cde952afe6dcc186bebf5d6a09ac6216de03ff8c964386e1ef88`, allocator.h `576070c30b04c25335e353d3214a0a9cf7ab52fa960eea46879019bf4ae92e6f`, test_visible.c `c16864629756bd61dc3bdffa62ff1ddf8919ecf86ab57f2b835372463e4d3813`
- T3: SPEC.md `a0a58c76e0298b7257c3549f863902d76b7f369c6cf9bdad2316d3e4b810b1d1`, syscall.h `5937f8c3b649a344751157f0dfefe7df1c7b445678c70540afd2b50bbdc67446`, test_visible.c `c6b96f6980e8acf67849531c378ad52b24b6e0aff24c2864c5972fe39f4e568c`
- T4: SPEC.md `6628951d921e306112853a0478debc58dd7aee4d6686541ed8726f891e194a52`, kernel.h `77af72ea7d6dc137f5fa106b8e96cbf36977c5de30d462251a1b0af0fc0785e2`, test_visible.c `9f622c6d669fd40c7c572f0c5faa523ea013eece6cd40516c01896fcc717bdd8`
- T6: SPEC.md `f2808ee3efbbbafde125720838d78a6504385d2f1d58ebd73f82f88af5ff19d9`, capability.h `9280c467bbf0c8d64bc7f54c9624dbd216d6c52f901b8ef1426756762a8e5923`, test_visible.c `715c9aceca941f89e0d6ea62a858f9ebd442ea2d37940b3186f1476e84f1a5b8`

### harness
- T1: test_hidden.c `6d3786c5e989cbe49846510f231c430049cb41e76850f6257e46b0f7299ec56e`, requirements.md `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b`, run_hidden.sh `34d120c3ef8ee164d2cbbf80db42f375f83884a85d2a8ec02cf234f2772b3ffe`, run_asan.sh `0316ed622316b301a2a57f9f0056fee3acb7c4c526e61ac3648a62d8c91a26cd`
- T3: test_hidden.c `05a3567c009f3ccad718845ea24326a7f31648920450e8a7dce53fdc4efca989`, requirements.md `72cc143326bd92b0863ffd5072e2d0609b9af9ef40626a25b1ba6f45d7a786d0`, run_hidden.sh `dfb990ef070c1c4454ea1d53f2b8306c4058c31478d66849149f8bfb9dce0978`, run_asan.sh `b6a82f239bfe1211733d243d9bd54cce271c55ea53194ec58e3f62e247be0eee`, probe_edges.c `7cf0296efd73b36647a0f9e1f115b0f8cd86bf6e5d1fc90eb09b7c7ae9b54ea9`
- T4: test_hidden.c `bbe4aa79f1e073835789be8cb9f9b36c56b0998d0927d649309680bfd1f51e81`, requirements.md `80e502f94584bc25ea739777d581c77b155cc45d655df894b86bc73c28e67c27`, run_hidden.sh `050f16a5cb4258e557f49e32f482bed4e7c72372514dbb003ed7448547e5f022`, run_asan.sh `d1727d47192d79b2fa8e8ba741da728c67b89738d36d670204b68c477e161b0e`, probe_edges.c `d722532e1c7c5134d240e34115ec792673ead1300cacd3571e0dd0f7bd56fac2`
- T6: test_hidden.c `b4c06449f073479fae2c83f19ed227edfc580c24a3c74a3a9aa7266a3e5faef9`, requirements.md `cf20a760ad1f664e863de2992ca9b96d7126b5a34b6413b1435021243fcf316c`, run_hidden.sh `83b00eb08b4b2007992c5ddebc78c681fe5492f63bdf6a6c5f23ddc18b0a1b19`, run_asan.sh `0439649b8503f3fe5d716de49613227358a022f441cc8ed59f73132af02fee82`, probe_edges.c `d9dd8a6b9e26b8cc35fe062f02a45ce8300b821fe6514cdf0690fcdfa3d6fdcd`

## 8. 运行环境

- 生成/修复：`CreateWorkflow` 的 `subagent_model=new-provider-2/glm-5.3-flash$max`，
  `max_concurrency` 2–3；每个单元一个全新 actor。
- 主控验证：Linux gcc `-std=c11 -O1 -g`，`-fsanitize=address,undefined
  -fno-sanitize-recover=all`；ASAN_OPTIONS=`detect_leaks=0`。
- 生成根目录：`/tmp/20261115_contract_effect_glm53flash_r01_glm53flash`；批次目录：`/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01`。
