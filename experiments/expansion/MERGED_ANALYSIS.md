# 合并分析（2026-10-31）

## 1. 规模

| 维度 | 数值 |
|---|---|
| 生成单元 | **140**（2 模型 × 7 任务 × 2 臂 × 5 run） |
| 修复 | **24**（T1 6 + T4 5 + T6 1，× S1/S2） |
| 一手语料 | **50 条 P001–P050**（P041–P043 已双编码并裁决；P044–P050 为 D 新域） |
| 文献 | 45 条 `terf_fit=yes`（56 来源） |

所有生成/修复产物都由主控独立复跑：visible、hidden 默认 + seed 1..20、探针、ASan/UBSan；
T4/T6 的修复实验另跑 held-out seed 21..40。T1 的 harness 没有 `probe_edges.c`，该格记 `n/a`。

## 2. 生成：2 模型 × 7 任务

| task | v4-pro baseline | v4-pro r0 | v4-pro final | flash baseline | flash r0 | flash final |
|---|---|---|---|---|---|---|
| allocator | 0/5 | 5/5 | 5/5 | 0/5 | 3/5 | 5/5 |
| scheduler | 0/5 | 5/5 | 5/5 | 0/5 | 5/5 | 5/5 |
| syscall | 0/5 | 4/5 | 5/5 | 0/5 | 5/5 | 5/5 |
| concurrency | 0/5 | 4/5 | 5/5 | 1/5 | 0/5 | 5/5 |
| devdrv | 4/5 | 5/5 | 5/5 | 5/5 | 5/5 | 5/5 |
| capability | 2/5 | 4/5 | 5/5 | 5/5 | 4/5 | 5/5 |
| wmem | 4/5 | 4/5 | 5/5 | 4/5 | 5/5 | 5/5 |
| **合计** | **10/35** | **31/35** | **35/35** | **15/35** | **27/35** | **35/35** |

- v4-pro：round 0 b=23、c=2、p=1.94e-5；final b=25、c=0、p=5.96e-8。
- flash：round 0 b=14、c=2、p=0.0042；final b=20、c=0、p=1.9e-6。
- 模型 × 任务交互明显：flash 的 baseline 更强（15 vs 10），v4-pro 的契约臂 round-0 增益更大
  （31 vs 27）；两模型 CORE final 都到 35/35。单格 n=5，只作描述，不做普遍性外推。
- 饱和格：devdrv 的 flash 两臂都 5/5；capability 的 flash baseline 5/5。这些任务在当前模型/契约下
  不提供契约臂的增益信息。

## 3. 分解：契约、判定器、修复

PCDS（原 RQ6）的 2×2（15 对）：

| 契约 / 判定器 | visible | CORE r0 | 普通判定器 | CORE final |
|---|---|---|---|---|
| 薄 prompt | 15/15 | 6/15 | — | — |
| 完整契约 | 15/15 | 9/15 | 9/15† | 15/15 |

- 契约单独：6→9/15，b=5、c=2、p=0.45（不显著，任务相关：syscall 0→5、kernel 1→0、capability 5→4）。
- 修复：9→15/15，b=6、c=0、p=0.031；流水线头条 6→15 是“闸门 + 修复”的合力。
- **判定器组件不改变 artifact 级判定**：hidden 默认通过 ⇒ 20 seed 全清 ⇒ 探针 0 ⇒ ASan clean；
  探针/ASan 的价值是定位，不是检出。
- **普通判定器与 CORE 判定器在 T4 上打平**：5 个完整契约 round-0 产物，CORE 0/5、普通模型驱动
  测试器 0/5（200/200 seed），同一 handoff 违规。† 9/15 是合成值，T3 饱和、T6 只有 B 的案例。
- 盲写测试器：T6 只读契约就检出 P039（`permanence_after_destroy` 10/10 seed）；T4 盲测器
  不能干净检出 CORE 的 handoff，但暴露了参考实现的 free-lock broadcast bug 与契约文本歧义。

## 4. 修复：24 次

| 队列 | S1 第一轮 | S2 第一轮 | S1 最终 | S2 最终 |
|---|---|---|---|---|
| T1 6 | 5/6 | 6/6 | 5/6 | 6/6 |
| T4 5 | 5/5 | 4/5 | 5/5 | 5/5（run2 需第二轮） |
| T6 1 | 1/1 | 1/1 | 1/1 | 1/1 |
| **合计** | **11/12** | **11/12** | **11/12** | **12/12** |

- 第一轮 p=1.0：S1 的唯一失败是 T1/run5（把 `realloc(NULL,n)` 误判为零尺寸问题）；
  S2 的唯一失败是 T4/run2（漏 broadcast）。证书没有普遍优势。
- 第二轮（协议允许 S2 两轮）：T4/run2/S2 的根因是 `k_lock_acquire` 重试时清掉 `WT_COND`，
  broadcast 唤醒后 waiter 重新阻塞；修复后全过。
- **审计覆盖缺口**：T4/run2/S2 的第一轮产物通过了 T4 审计（`t4_stateful.py` 只查 handoff），
  但 hidden 报 `condvar_broadcast_and_order`、探针 3 项失败。审计通过 ≠ 契约合规；
  hidden + 探针在这里抓到了审计漏掉的回归。这与“探针不改变判定、但提供定位/覆盖”一致。

## 5. 新 case（P041–P043，已双编码/裁决）

| id | 任务/模型 | 现象 | 机制 | 根因 |
|---|---|---|---|---|
| P041 | allocator / v4-pro run3 | hang（seed 4/14/16/20）+ 内容损坏 + SIGSEGV | incorrect_ownership; incorrect_assumption | underspecified_requirement; missing_corner_case |
| P042 | capability / v4-pro run3 | 跨任务句柄被接受（EPERM 而非 EINVAL）、撤销无效、UBSan index -1 | incorrect_assumption; out_of_bounds_access | misunderstood_spec; missing_corner_case |
| P043 | capability / v4-pro run1 | 三级派生链撤销后 C 仍可读写（write-through） | incorrect_assumption | missing_corner_case |

- 第一编码（本会话 flash）与第二编码（v4-pro，独立上下文）都判 `terf_fit=yes`（3/3）。
  逐字段一致率：mechanism 2/3、root cause 2/3、manifestation 1/3、trigger 2/3、escape 2/3。
  三处分歧的裁决：
  1. **P041 escape**：第一编码多标了 `no_hidden_composition_test`；R11 下隐藏组合测试存在且命中，
     裁决去掉，只留 `visible_tests_too_narrow`。trigger 取并集（`composed_features;malformed_input`，
     malloc(0) 是 malformed input）。
  2. **P042 manifestation/mechanism**：第一编码把跨任务句柄接受标成 `security_violation`、机制
     `incorrect_ownership`；第二编码指出只观测到 `-CAP_EPERM` 错误码、没有跨主体数据读写（R4），
     且根因是对句柄身份的错误假设。裁决：manifestation=`wrong_output`，机制=
     `incorrect_assumption;out_of_bounds_access`，root cause 补 `missing_corner_case`（负下标缺口）。
  3. **P043 manifestation**：第二编码用探针观测到 `cap_write(c,hc)=8`（write-through），裁决保留
     `data_corruption;security_violation`。
- 语料从 40 → 43；`corpus_gap_report.md` 已重算。仍未填的空档：`race`、`deadlock`（独立 manifestation）、
  `stale_cache`、`wrong_abi_width`、`interrupt_reentrancy`、`physical_virtual_address_confusion`，
  以及 bootloader/file_system/network_stack/hardware_controller 域。
- 注意：论文草稿的 `data_freeze.md` 仍冻结在 40 条；43 条是扩展语料，论文重写时需要重新冻结，
  不要混用两套计数。

### 5.1 真人编码与裁决（2026-10-31）

- 真人独立编码 43 条（`cases_human_coded.csv`）。pre-adjudication human-AI：terf_fit 43/43
  （kappa 1.0）、repair 43/43；runtime 24/43（kappa 0.531）、trigger 39/43（0.604）、
  **mechanism 20/43（0.266）**、**root cause 11/43（0.052）**；escape/detection 完全一致率高
  但 kappa 退化（标签近恒定）。
- 裁决按 16 个模式 + 6 个例外进行，共 93 个字段决定：AI 54、HUMAN 27、OTHER 5、BOTH 3、
  KEEP_AI 4；**26 个字段被改，涉及 22 行**。最终 `cases.csv` 是裁决后的混合值，不是“全以真人为准”。
- **AI 原始判断完整保留**：`cases_ai_coded.csv`（裁决前 AI 表）、`cases_human_coded.csv`
  （真人表）、`cases_adjudication_log.csv`（逐字段 ai_value/human_value/decision/final_value/rationale）。
  每个改动行的 `coder_notes` 末尾有一行指向日志；没有删除任何 AI 值。
- post-adjudication：final 与 AI 一致（按层）runtime 28/43、trigger 39/43、mechanism 40/43、
  root cause 41/43、escape 41/43、detection 43/43；final 与真人一致 runtime 39/43、
  trigger 43/43、mechanism 23/43、root cause 13/43、escape 39/43、detection 39/43。
  这些数字低是**裁决选择 AI** 的结果，不是合并失败。
- 两个待确认项：
  1. **ES2（P008 escape）**：裁决表 decision 写 `HUMAN`，但 rationale 说“应保留
     test_oracle_too_weak”（AI 值）；主控按 rationale 保留了 AI（`visible_tests_too_narrow;
     test_oracle_too_weak`），标为待确认。
  2. **4 个机制字段未被任何模式/例外覆盖**：P008、P011、P028、P041；主控保留 AI 值，
     在日志里以 `UNADJ/KEEP_AI` 标出，待补裁。
- 对 codebook 的含义：根因层的 R3a（薄 prompt 留白）与 R13（写了但被绕过）需要一棵决策树；
  机制层需要“具体标签优先”（lost_wakeup/use_after_free 不被 state_machine_error 替代）；
  表现层需要 `silent_error` 的判据（无可观测错误信号）；R11/R14 要明确“隐藏组合测试/探针
  存在且命中时保留对应标签”。这些是 v1.7 的候选规则，不在本次语料里静默修改。

### 5.2 D：新域 T8 bootloader（2026-10-31）

- 新套件 `own_case_bootloader/`：`task/`（SPEC + boot.h + 可见测试）、`harness/`（requirements +
  7 项隐藏测试 + 40 项探针 + 运行脚本）、`reference/`、`variants/`（5 个单点破坏 + 生成脚本）、
  `runs/run1-5`、`CALIBRATION.md`、`run_log.md`。
- 参考实现：visible PASS、hidden 7/7、探针 40/40、ASan/UBSan clean。
- 5 个变体全部通过可见测试，且各被目标隐藏测试抓住：`no_overlap`、`partial_copy`、
  `entry_start_only`、`filesz_gt_memsz`、`overlap_wrong_code`。
- 5 个基线生成（deepseek-flash，薄 prompt）：5/5 visible PASS，**5/5 隐藏失败**，共同 first
  divergence 是错误码映射——`filesz > memsz` 返回 `-BL_EINVAL`（应 `-BL_EFAULT`）；
  run1/run3 还把段表截断/短镜像返回 `-BL_EFAULT`（应 `-BL_EINVAL`）；`memsz == 0` 没有分支，
  落到 `-BL_EBADENTRY`。ASan/UBSan 无诊断，是语义层 TERF。
- 编码 **P044**（bootloader-v1，seed 1）：两个独立编码（flash，不同上下文）在**全部分类字段**
  上一致（wrong_output / malformed_input / incorrect_assumption / underspecified_requirement /
  visible_tests_too_narrow / hidden_test / no_fix），这是目前唯一一次 100% 字段一致的新 case。
  语料 40 → 44，`bootloader` 域从 0 到 1。
- 剩余空域：network_stack、hardware_controller。T9 file_system 已完成（见 §5.3）。

### 5.3 T9 file_system 与 T9b rename（2026-10-31）

- **T9 套件**（`own_case_filesystem/`）：image 内 inode/目录项/块位图 + 打开句柄；参考 hidden 7/7、
  探针 199/199；7 个变体全部可见通过且被定向抓住；5 个 flash 基线 **5/5 干净**（visible、
  hidden 20 seed、199 探针、ASan 全过）→ **0 条 TERF**。这是 T5 薄契约之后的第二个负面结果：
  规则写得足够全、交互足够直白时，新域不一定产出 case。
- **T9b rename**：在现有套件加 `fs_rename`（替换打开目标、目录移入自身子树、非空目标目录、
  空目录替换、跨目录、类型错误、同路径 no-op、根/缺失、目标父满 ENOSPC 原子性）。
  参考 hidden 10/10、探针 225/225、ASan clean；5 个 rename 变体全部可见通过且被目标测试抓住。
- 5 个 flash 基线（T9b）：5/5 visible、**5/5 hidden 失败**；共同 first divergence 是
  `fs_rename` 对已存在的目标一律返回 `-FS_EEXIST`，早于类型/子树/容量检查，没有替换分支；
  目标打开时 inode/块保留到最后一个 close 的语义不可达。三个 rename 隐藏测试都由此失败；
  run1/2/5 另有独立的 `fs_mkdir("/")` 根错误码缺陷（候选 P046，未编码）。
- **P045 已编码**（filesystem-v1，seed 1）：两个独立编码（flash，不同上下文）在**全部分类字段**
  上一致（wrong_output / composed_features / incorrect_assumption / underspecified_requirement /
  visible_tests_too_narrow / hidden_test / no_fix）。语料 44 → **45**，`file_system` 域 0 → 1。
- 测试侧修正：`fresh()` 先清零 image 再 format，避免失败测试遗留句柄导致的 EBUSY 级联；
  这只影响测试卫生，不改变契约判定。
- 剩余空域：network_stack、hardware_controller。T9b 再次说明：新域要产出 case，靠的是
  “非显然的身份/状态交互”（rename 替换 + 打开目标），不是增加规则数量。

### 5.4 T10 network_stack（2026-10-31）

- 新套件 `own_case_netstack/`：IPv4/UDP 接收 + 4 槽位分片重组；参考 hidden 7/7、探针 56/56、
  ASan clean；5 个单点变体（跳过校验和、接受重叠、MF 不对齐、不检查 total、交付后泄漏槽位）
  全部可见通过且各被目标测试抓住。
- 5 个 flash 基线：5/5 visible、**5/5 hidden 失败**，且 5/5 至少一条硬错误路径不释放槽位：
  `-NET_EOVERLAP` / `-NET_EINVAL` 后部分重组的数据报继续存活，后续分片仍可完成并交付
  （契约要求严格丢弃 + 之后非首片 `-NET_EFRAG`）。另有 `REASM_SLOTS=8`（契约 4，候选 P047）、
  total<IHL 检查晚于 checksum、UDP length 上界写成 `udp_len-8 > MAX`、MF 非 8 倍数等。
- **P046 已编码**（netstack-v1，seed 1）。两编码在除机制层外的所有分类字段一致；
  A 记 `incorrect_ownership`、B 记 `state_machine_error`，主控按 codebook §4.5
  “状态转移、生命周期或状态一致性不正确”裁决为 **state_machine_error**。
  语料 45 → **46**，`network_stack` 域 0 → 1。
- 经验：T10 的首次生成就暴露了“错误码正确、但错误路径上的资源生命周期错”这一类；
  这比单纯的输入校验更接近系统代码的真实故障。剩余空域：hardware_controller。

### 5.5 T11 hardware_controller（2026-10-31）

- 新套件 `own_case_hwctl/`：MMIO（CTRL/STATUS/DOORBELL/IRQ/ERROR）+ 4 槽 ring + 4 槽 completion
  queue；submit 只入队、doorbell 置 pending、run 在 enabled/pending/max/CQ 条件下推进、reset 清空、
  disable 保留队列。参考 hidden 6/6、探针 60/60、ASan clean；5 个变体（无 doorbell 也推进、
  reset 保留 ring、CQ 满仍消费、ring 满仍接受、disable 清 ring）全部可见通过且被目标测试抓住。
- 5 个 flash 基线：5/5 visible、**5/5 hidden 失败**；共同 fault 是只读/禁用状态的 MMIO 操作
  被当成错误返回——`hc_mmio_write(HC_STATUS, ...)` 返回 `-HC_EINVAL`（契约要求忽略/0），
  disabled 下的 `hc_run` 返回 `-HC_EINVAL`（应 0）、doorbell 写返回 `-HC_EINVAL`（应忽略/0）。
  run2 另有 CQ 满仍消费 ring。ASan/UBSan 无诊断。
- **P047 已编码**（hwctl-v1，seed 1）。两编码仅 trigger 分歧（A `different_configuration` /
  B `unknown`），主控裁决 **unknown**：第一偏差（写 STATUS）在任意状态触发，不对应 §4.4 的单一
  条件，disabled 只是次要路径。语料 46 → **47**，`hardware_controller` 域 0 → 1。
- **D 的四个新域全部完成**：bootloader（P044）、file_system（P045）、network_stack（P046）、
  hardware_controller（P047）。语料 40 → 47；域覆盖从 5 个增到 9 个（仍缺 compiler、runtime、
  database）。四个新域的经验一致：**新域产 case 靠错误的身份/状态/生命周期交互，不是规则数量**；
  T9 的直白规则 5/5 干净，T9b rename、T10 重组槽位、T11 只读/disabled MMIO 都是“先写了主体、
  漏了失败/生命周期路径”的类型。

### 5.6 T12 compiler（2026-10-31）

- 新套件 `own_case_compiler/`：两级式小汇编器（标签、前向/后向分支、4 字节编码、错误行号、输出
  容量与原子性）；参考 hidden 6/6、探针 36/36、ASan clean；5 个变体（beqz 绝对偏移、beqz 前向
  不解析、重复标签、非法寄存器、错误时设置 out_len）全部可见通过且被目标测试抓住。
- 5 个 flash 基线：5/5 visible、**5/5 hidden 失败**；共同 fault 是 **错误码映射**而非容量缺失：
  第 17 个标签/第 65 条指令返回 `-AS_EBIG`（契约 `-AS_ENOSPC`），`rx` 返回 `-AS_EBADREG`
  （契约 `-AS_EINVAL`），负数立即数返回 `-AS_ERANGE`（契约 `-AS_EINVAL`）；run3 另有 out=NULL
  未拒绝。编码、分支解析、容量计数、失败时 out_len=0 都正确。
- **P048 已编码**（compiler-v1，seed 1）。两个独立编码在**全部分类字段**一致
  （wrong_output / malformed_input / incorrect_assumption / underspecified_requirement /
  visible_tests_too_narrow / hidden_test / no_fix）。语料 47 → **48**，`compiler` 域 0 → 1。
- 横向模式：错误码映射已在 T8（P044）、T11（P047）、T12（P048）三个新域重复出现；这是
  “薄 prompt 给了错误码常量但没给条件→码映射”的系统性来源，值得作为论文的一个 cross-domain
  finding，而不是三个孤立的 case。
- 剩余空域：runtime、database。

### 5.7 T13 runtime（2026-10-31）

- 新套件 `own_case_runtime/`：tiny bytecode VM（8 寄存器、4 字节指令、相对分支、内存窗口、
  步数预算、trap 元数据）；参考 hidden 6/6、探针 28/28、ASan clean；5 个单点变体
  （绝对分支、不查寄存器、不查内存、无步数上限、halt pc 错）全部可见通过且被定向抓住。
- 5 个 flash 基线：5/5 visible；**4/5 hidden 失败**，run5 干净。run1–3 的 4 个 hidden
  失败完全同型：`memory_and_bounds: mem fault metadata`、`control_flow: jmp out`、
  `bad_code: badop metadata`、`result_metadata: trap fields`；探针 `mem_fault_pc`、
  `bad_op_meta`。run4 是相邻形态：成功 halt 的 `res->pc` 指向 halt 本身（应 +4），
  hidden 2 失败、探针 `halt_pc`。复验时曾有一轮 run5 报 TIMEOUT，干净目录重建后
  hidden 6/6、探针 28/28、ASan clean，确认是陈旧二进制/布局问题，不是产物缺陷。
- 共同 fault：**trap 路径的 `res->steps` 少计出错指令**。`ld`/`st` 越界、`jmp` 越界、
  坏 opcode 的 handler 在 `vm_fill(..., steps, ...)` 后直接 return，绕过循环尾
  `steps++`；契约 §12 要求 trap 的 steps 包含出错指令。错误码、`pc`、寄存器快照、
  trap 前副作用、成功路径（含 halt）都正确，所以可见测试（只跑成功程序、从不在 trap
  后读 `res`）看不到。最小复现：`vm_run({7,0,0,0xFF}, 4, NULL, 0, 4, &r)` 返回
  `-VM_EFAULT`，`r.code=4, r.pc=0, r.steps=0`（契约要求 1）。
- **P049 已编码**（runtime-v1，seed 1）。两个独立编码（flash / v4-pro）在 **11/12 分类
  字段一致**，唯一分歧 `generation_mode`（A `single_turn` / B `iterative_agent`）；
  按 T8–T12 同一基线协议裁决 `iterative_agent`。机制两者都判 `state_machine_error`
  （R9：trap 终止时的步数状态转移未发生），根因 `underspecified_requirement`（R13：
  可见 SPEC 只写“halt 也计一步”，trap 记账规则只在隐藏 requirements 中）。
  语料 48 → **49**，`runtime` 域 0 → 1；域覆盖 10 → **11**，只剩 `database` 为文献独有。
- 与错误码映射（P044/P047/P048）不同，这是一条**失败路径的记账/可观测性**模式：
  主体功能、错误码和成功路径都正确，只有失败时报告的状态快照偏离契约。它比“写错拒绝
  分支”更隐蔽，因为可见测试通常只断言成功路径；论文里可作为“thin spec 规定行为、
  不规定失败时可观测状态”的第二条横向模式。

### 5.8 T14 database（2026-10-31）

- 新套件 `own_case_database/`：带 WAL 的单文件事务 KV（12 记录、12 暂存操作、21 个
  48-byte entry；事务暂存/read-your-writes、提交时表/日志容量原子性、只恢复有 commit
  的事务、坏尾部停止扫描）；参考 hidden 6/6、探针 73/73、ASan clean；5 个单点变体
  （rollback 不清事务、恢复不校验 checksum、delete 不应用、get 不读暂存、事务号从 seq 继续）
  全部可见通过且被定向抓住。
- 5 个 flash 基线：5/5 visible、**5/5 hidden 失败**（本域没有干净产物）。共同 fault：
  **`db_open` 在第一个 checksum 不符的 entry 上返回 `-DB_ECORRUPT`，即使该 entry 在未提交
  尾部**；契约要求在此结束有效前缀、丢弃未提交尾部、保留已提交数据。5/5 探针
  `badsum_open`/`badsum_next` 失败；4/5 还拒绝长度截断在 entry 中间的镜像。最小复现：
  txn1 put+commit、txn2 put 未提交、翻转 txn2 value 一个字节；`db_open` 返回 -5，
  契约要求 0 / count=1 / seq=1 / key2 ENOENT。
- hidden `recovery_rules` 是首错即返，5/5 都先报“未提交尾部后的事务号复用”，遮住了
  后面的 checksum 检查；因此 P050 的第一证据用逐项探针 + 最小复现，而不是 hidden
  的首个失败字符串（R11 的已知限制）。
- **P050 已编码**（database-v1，seed 1）。两个独立编码（flash / v4-pro）在 **11/12 分类
  字段一致**，唯一分歧 `test_escape_reason`（A `fault_not_injected` / B
  `visible_tests_too_narrow`）；裁决 `fault_not_injected`，因为故障需要注入损坏镜像，
  不只是普通路径覆盖不足。语料 49 → **50**，`database` 域 0 → 1；**12/12 域全部有一手
  case，`corpus_gap_report.md` 不再有“仅文献”域**。
- 不编码的次要问题：5/5 double open 与 close twice 返回 0（API 生命周期口径）；5/5 恢复后
  `next_txn = seq+1`（run1 截断未提交尾部，复现显示数据不复活，只是元数据契约不符）；
  run3 在 `db_put` 阶段就按最终表容量报 EFULL（单产物、检查时机）；run1/5 短输出缓冲
  处理不同。
- 与 P049 的关系：两者都在失败路径上，但 P049 是“报告的状态快照不完整”，P050 是
  “把可恢复的损坏尾部判成整库不可用”，后者直接损失可用性；数据库域把它作为
  “恢复策略/失败路径可用性”的候选横向模式，目前单域证据，未升级为跨域规律。

## 6. 这些结果支持什么、不支持什么

**支持**：
1. 在 2 模型 × 7 任务 × 5 run 上，CORE final 都到 35/35；baseline 10/35（v4-pro）与 15/35（flash），
   配对 p 在 1e-6–1e-8 量级。
2. 收益主要来自“闸门 + 修复”，契约单独不显著（PCDS 15 对）；检测器组件不改变判定。
3. 普通模型驱动测试器在知道义务时与 CORE 判定器打平；盲写测试器在 T6 上仍能检出 P039。
4. 审计与隐藏套件都有覆盖边界：参考实现漏 free-lock broadcast，T4 审计漏 broadcast 回归。

**不支持**：
1. 任何 prevalence/“AI 特有”的因果主张；样本是受控任务 + 两个 DeepSeek 模型。
2. “证书普遍提高修复率”：第一轮 11/12 vs 11/12，p=1.0；S2 的最终 12/12 依赖协议允许的第二轮。
3. 跨模型/跨任务的普遍排序：T5/T6 饱和，任务 × 模型交互明显，单格 n=5。
4. `race`/`deadlock`/弱内存等未覆盖机制的代表性。

## 7. 效度威胁

- **单故障/单产物**：每个产物通常只编码一个主要机制；同一产物可能有多个失败，未全部编码。
- **Oracle 泄漏**：普通测试器（B/A）由主控在知道故障后写；盲写实验只做了 T4/T6 各一个 agent，
  且 T4 是负结果。T6 的盲写正结果缓解但不能消除该威胁。
- **隔离是指令级**：生成/修复/盲写 agent 被禁止读工作目录之外的文件，但没有文件系统权限隔离。
- **隐藏套件覆盖**：参考实现的 free-lock broadcast bug、T4 审计的 broadcast 缺口都说明
  “通过当前 oracle”不等于“契约合规”。
- **协议不对称**：S2 允许两轮、S1 一轮；最终 12/12 不能当证书净效应。
- **批次/日期**：T1 的 12 次来自 exp_c（10-29），T4/T6 的 12 次是 10-30；同模型但不同批次。
- **模型版本**：v4-pro 的 reasoning level 为 max（工作流默认），flash 为会话默认；未做 level 消融。

## 8. 文件

`MATRIX.md`（140 单元矩阵）、`results_v4pro_A.md`、`results_v4pro_B.md`、`results_flash_C.md`、
`results_stage4.md`、`results_stage4.csv`、`v4pro*/`、`flash_stage3*/`、`stage4_final/`；
预注册与 amendment 见 `PREREG.md`；语料与文献在项目根。
