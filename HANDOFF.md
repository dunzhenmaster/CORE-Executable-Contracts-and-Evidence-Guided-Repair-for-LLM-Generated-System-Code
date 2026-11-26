# HANDOFF：新会话接手说明（2026-10-31 更新）

> 用途：上一个会话上下文即将用尽。新会话请**先读本文件 + 项目记忆**，然后从第 3 节继续做。
> 本文件是权威交接；所有事实以仓库里的文件为准，本文件只是索引 + 状态 + 铁律。
> **2026-10-17 更新**：T6、T7 已完成并编码（P039、P040）；**P001–P040 双编码与裁决已全部完成**（收口批 P037–P040，见 `own_case_allocator/coding_agreement_closure.md`）。下一件工作是文献 snowballing 与真人编码（见第 3 节）。
>

## 0. 一句话状态

项目根目录：`/root/vibe coding生成os类代码 运行时错误 诊断与修复/`。
一手语料 **50 条**（`own_case_allocator/cases.csv`，P001–P050）、文献语料 **45 条**（`evidence_table_expanded.csv`），编码手册 **codebook v1.6**（16 条规则 R1–R16）。
**T1–T14 已完成**：T8–T14 七个新域依次为 bootloader（P044）、file_system/T9b（P045）、network_stack（P046）、hardware_controller（P047）、compiler（P048）、runtime（P049）、database（P050）；**完整扩展（2 模型 × 7 任务 × 5 seed × 2 臂 = 140 个生成单元 + 24 次修复）已完成**；**真人编码（43 条）与裁决已应用**；T9 直白规则 5/5 干净，T9b 加 rename 后才出 P045。
域覆盖现为 **12/12**，不再有仅文献域（`corpus_gap_report.md`）；错误码映射（P044/P047/P048）、失败路径记账（P049）、恢复策略（P050）三条候选横向模式见 `experiments/expansion/CROSS_DOMAIN_FINDINGS.md`。
剩下的是**需要作者拍板的事**：论文重写/venue 决策（DSN 2027 12/2 在完整扩展下不可行）、（可选）`race` 实例。

## 1. 必读（按顺序）

1. `task_selection_criteria.md` —— 12 条硬性要求、域/机制空缺表、数量目标、每任务交付清单；第 11/12 条是上周期的核心方法学结论。
2. `corpus_gap_report.md` —— 分层分布、"两侧皆无"的取值、一手产出率（`python3 analyze_corpus_gaps.py --write` 可复算）。
3. T6 现状：`own_case_capability/{task/capability.h, harness/requirements.md, reference/capability.c, harness/test_hidden.c}`。
4. 各任务 `run_log.md`：尤其 `own_case_devdrv_thin/run_log.md`（薄契约实验的负面结论）、`own_case_concurrency/run_log.md` 4.2（互斥从未被破坏）、`own_case_syscall/run_log.md` 复核小节（零长度记述更正）。
5. 双编码现状：`own_case_allocator/cases.csv` + `coding_agreement_{P,S,syscall,kernel}.md` + `adjudication_worksheet_*.md`。**P037（T5）与 P038（T4 补编）尚未进入任何 B 表；kernel 输入包需随 P038 更新。**

## 2. 工作流铁律（违反会污染数据）

1. 生成/修复/编码 agent 一律**全新上下文**的子代理。生成期只给 `task/` 三件套，且**必须预先创建隔离目录**（T4 曾因忘建目录导致隔离退化为"自我约束"，见 `own_case_concurrency/run_log.md` 4.1，那一批已作废重跑）。
2. **模型事实**：`Agent` 工具的子代理跑在**会话模型**上、无法指定模型；要指定模型必须用 `CreateWorkflow`/`AmendWorkflow` 的 `subagent_model`。记录 coder B 模型时写**实测/派发时的实际值**（历史：P001–P014 = glm-5.3-flash、P015–P024 = deepseek-flash、T3/T4 = deepseek-v4-pro）。
3. 任何验证都由主控**独立复跑**（`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh <file>`；脚本从任一任务的 `harness/` 复制改文件名即可），**不采信子代理自述**。
4. **契约必须公平**：未写明的规则必须是"已写明功能保证的推论"；生成前做**约定审计**（逐函数枚举输入类别与返回值语义，检查头文件是否钉死）。若多个独立产物一致采用与 oracle 相反的读法 → 先改契约，不要记成产物缺陷（T3 因此修正 3 处、T5 又 2 处）。
5. 隐藏套件"首错即返"会**遮蔽**同产物后续故障（codebook v1.5 R11）→ 编码前必须跑**逐项探针**；把"实质要求"放在测试末段探测。
6. 报出的每条故障必须**可复现**（多序列重跑）；不可复现的不编码。被约定缺口/流程偏离影响的批次要归档并注明**不计入语料**（已有 `runs_convention_gap/`、`runs_protocol_deviation/`、`runs_pilot_ambiguous/`）。
7. 每个任务的交付物：`task/`（薄 SPEC + 头文件 + 弱可见测试）、`harness/`（`requirements.md` 与隐藏套件**同源**、`test_hidden.c`、`probe_edges.c`、`run_*.sh`）、`reference/`、`variants/`（≥4 个单点破坏变体，各自被**目标测试**抓住、且尽量通过可见测试 = TERF 形态）、`CALIBRATION.md`、`run_log.md`、`runs/`。
8. 生成 agent 的提示词模板：只读该目录的三个文件；写单文件实现；编译并跑到打印 `VISIBLE TESTS PASSED`；不修改给定文件、不用系统分配器/线程/信号；报告路径 + 确认 + 3–4 句设计摘要；**不要写额外文档**。

## 3. 下一步（精确）

**当前状态（截至 2026-10-16）**

| 任务 | 目录 | 一手 case | 关键机制 | 产出率 |
|---|---|---|---|---|
| T6 能力/对象所有权 | `own_case_capability/` | P039 | 首发 `use_after_free`（+`data_corruption;security_violation`） | 1/5 = 0.2 |
| T7 弱内存机器 + mailbox | `own_case_wmem/` | P040 | 首发 `missing_memory_barrier`（+`wrong_output;silent_error`） | 1/5 = 0.2 |
| T8 bootloader 镜像加载器 | `own_case_bootloader/` | P044 | 错误码映射（`filesz>memsz` → EFAULT 等） | 5/5 有故障 |
| T9 in-memory file system | `own_case_filesystem/` | 0 | unlink-while-open 身份、块记账、ENOSPC 原子性；5/5 干净 | 0.0 |

两个任务的交付物都齐全：`task/`、`harness/`（`requirements.md` + 隐藏套件 + 逐项探针：T6 = 98 项、T7 = 70 项 + 三个 `run_*.sh`）、`reference/`、`variants/`（含 `make_variants.py`）、`runs/run1-5`、`runs_convention_gap/`（T6 两轮、T7 两轮，**不计入语料**）、`CALIBRATION.md`、`run_log.md`。

**下一步（按序）**

2. ~~**文献 snowballing + 全文核对 + 双编码**~~ **已完成（2026-10-19）**：两轮 snowballing（42 种子 → 1,993 候选 → 19 条；第二轮 266 候选 → 10 条），全文核对（3 条改判 no），第二编码（deepseek-v4-pro）与裁决。**文献 yes 19→45、来源 41→56（目标达成）**；第一轮双编码机制/根因/逃逸 0.842/0.842/0.842，第二轮 0.500/0.700/0.600（B 更保守；论文按"单编码+保守第二检查"报告）。报告 `coding_agreement_snow.md` / `coding_agreement_snow2.md` 与两份 adjudication worksheet。
3. ~~**P025–P040 双编码收口**~~ **已完成**（P037–P040 收口批；机制层裁决前 4/4 一致）。
4. ~~**修复结果并表**~~ **已完成（2026-10-17）**：独立表 `repair_results.csv`（13 行）；12 root_cause_fix、1 no_fix、0 symptom suppression。
5. **真人第二编码**（抽 20 条左右；当前第二编码者是 AI 助手）。
6. **投稿工程**：按 DSN 模板编译、补作者元数据、artifact 打包。
8. （可选）CORE 的 per-module 消融；`race` 实例（T7 加 `wm_rmw`）。

**2026-10-29 实验增量（按用户要求：先加实验、暂不改论文）**

- `experiments/exp_a/`：用归档的逐轮 gate 记录做契约/判定器/修复三因子分解。结果：契约（薄→完整，同一 CORE 判定器，round 0）6/15→9/15，5 好 2 坏，p=0.453；修复（round 0→final）9/15→15/15，6 好 0 坏，p=0.031。分任务：syscall 0→5、kernel 1→0、capability 5→4。**探针/ASan/20 seed 没有改变任何一个 artifact 级判定**（hidden 默认通过 ⇒ 三者皆通过），它们的作用是定位与置信，不是检出。报告 `results_a.md`，`python3 analyze_ablation.py --write` 重算。**缺失的“完整契约 + 普通判定器”格子已用 T4 补齐（2026-10-29）**：重新生成 5 个完整契约 round-0 kernel 产物（`experiments/exp_a/t4_round0/`），CORE 闸门 0/5、自建普通模型驱动测试器（`t4_stateful.py`，200 场景）也 0/5，同一 handoff 违规；仪器校准参考 0/50、5 个变体全抓。T4 上检测器不是差异来源；报告 `t4_cell.md`。
- `experiments/exp_b/`：ctypes + 逐步模型驱动的普通有状态测试器（无 Hypothesis，本机不可装），预算 5000 次 API 调用。对 T6 五个产物：plain / strong-caller / strong-all 都漏 P039 的安全语义；strong-late（保留退役句柄、在表复用后再用）5/5 检出，31–272 次调用（中位 69）。含参考实现与 4 个干净产物的 0 violation 校验。结论：知道义务时普通强测试器也能检出，CORE 的增量在“契约→义务”“可回放证书”“版本判定”，不是原始检出。报告 `exp_b/README.md`。
- `experiments/exp_c/`：修复可靠性 + untouched audit 已完成（2026-10-29）。6 个 T1 baseline 产物 × 2 臂（S1 标准结构化失败报告；S2 同报告 + 证书/可重放复现器），同一 deepseek-flash、1 轮。审计 18 项在修复前写完并封存（sha256 `fd53ae5a…`）。结果：S1 hidden+audit 5/6，S2 6/6；配对差异 1 例（run5），McNemar p=1.000，n=6 仅描述性。唯一 no_fix 是 S1/run5：它把 `realloc(NULL,n)` 误判成零尺寸问题，未改 grow 路径；S2/run5 凭证书里的 `malloc→grow→shrink→realloc(NULL)` 序列修好。11 个成功修复清掉了所有审计失败项（含隐藏套件没报的 `align_invalid_word`、`zero_realloc`），0 回归、0 症状抑制。报告 `exp_c/README.md`、`exp_c/results_c.md`。
- `experiments/exp_blind/`：盲写普通测试器（2026-10-29）。两个全新上下文 agent 只拿 contract + 头文件 + SPEC 写测试器，运行前封存 hash。**T6 干净正结果**：盲测器 16/16 过参考与 4 个干净产物，run4（P039）在 `permanence_after_destroy` 上 10/10 seed 稳定检出——B 的 oracle 泄漏威胁解除。**T4 是负结果/不确定**：盲测器在参考实现上失败 6 项，独立复现确认其中 free-lock broadcast 是参考实现的真 bug（owner 顺序 2,0,1，契约要求 FIFO 0,1,2；隐藏套件与 41 探针都没覆盖）；另两项是契约文本问题（§6.10 “转 READY” vs 所有实现/隐藏套件的 BLOCKED；§14 步进上下文与 create/destroy/join 约定不一致）。**投稿前建议修参考实现的 broadcast、修 §6.10/§14 措辞、重跑 T4 标定与变体校准**；T4 的“参考 98/98 探针”目前只能声明为“在该 oracle 覆盖范围内”。报告 `exp_blind/README.md`、`results_blind.md`。
- **2026-10-29 完整扩展启动**（用户选择 2–3× 任务、2 模型、20–30 次修复）：预注册在 `experiments/expansion/PREREG.md`。目标 = 7 个现有任务族（T1–T7）× 5 seed × 2 臂 × 2 模型 = 140 代；修复 = 12 产物 × 2 臂 = 24 次（T1 6 + T4 5 + T6 1），终审用三个已封存审计（T1 18 项、T4 状态机、T6 盲写）。已完成前置：参考实现 free-lock broadcast 修复（`CALIBRATION.md` §6，hidden 6/6、探针 0、ASan clean、t4_stateful 50/50）与契约 §3/§6.10/§6.11/§14 澄清（两处副本同步）。批次 A（v4-pro，sql/acc 的 T3/T6 × 5 × 2 = 20 单元）已通过 CreateWorkflow 启动（`dwfrun-41041f7a`）；主控需独立复跑 hidden/probe/ASan 后才能计入。DSN 2027 12/2 在完整扩展下不可行，venue/截止日待作者决定。**批次 A 复验完成**：v4-pro 20 单元，20/20 visible；round 0 syscall 4/5、capability 4/5（2 个失败为 syscall `pointer_validation`、capability `revocation_cascades`，均 0/20 seed）；2 个失败由 v4-pro 修复后 hidden 6/6 + 20/20 + 探针 0 + ASan clean，**CORE final 5/5 + 5/5**。baseline vs CORE final 合计 b=8, c=0, p=0.0078；round 0 为 b=7, c=1, p=0.070。capability 的 v4-pro baseline 仅 2/5（flash 5/5），run3 含 UBSan `index -1` 越界（候选新 case）。结果 `experiments/expansion/results_v4pro_A.md`。 **阶段 2 已启动**（2026-10-30）：v4-pro 的 T1/T2/T4/T5/T7 × 2 臂 × 5 run = 50 单元，`dwfrun-597b91e9`；T4 使用修订后的契约与已修复参考；契约文件在 `experiments/expansion/contracts/`（T1/T2/T5/T7）与 `contracts/kernel.md`（T4）；验证脚本 `verify_v4pro_b.py` 已就绪（visible + hidden 20 seed + 探针 + ASan，产物冻结到 `v4pro_stage2_frozen/`）。 **批次 B 复验（round 0，2026-10-30）**：断联后存活 T1/T2 20 个 + 补跑 T4/T5/T7 30 个，50/50 visible；结果 allocator 0→5、scheduler 0→5、concurrency 0→4、devdrv 4→5、wmem 4→4（baseline→CORE r0）。7 任务合计 baseline 10/35 vs CORE r0 31/35，b=23、c=2、p=1.94e-5。4 条 CORE round-0 失败（syscall r1、capability r4、concurrency r5、wmem r5）进入 v4-pro 修复。新候选：allocator baseline run3 hang（seed 4/14/16/20）、run2 SEGV in list_remove、scheduler exit_and_capacity、wmem mailbox/litmus 等。结果 `results_v4pro_B.md`。 **CORE final（2026-10-30）**：4 条 round-0 失败全部由 v4-pro 修复（syscall `SYS_POP` 指针校验先后；capability `cap_revoke` 先收集闭包；concurrency `k_join` 对 K_UNUSED 返回 EINVAL；wmem `wm_send` 增加跨核 slot_pending 检查），均 hidden 6/6 + 20/20 + 探针 0 + ASan clean。**7 任务 × 5 run 的 CORE final = 35/35，baseline 10/35，b=25 c=0，精确 McNemar p=5.96e-8**；round 0 为 b=23 c=2 p=1.94e-5。修复产物归档 `v4pro_final/`、`v4pro_stage2_final/`。 **阶段 3（flash T1/T2/T5/T7，2026-10-30）完成**：40 单元全部可见通过并复验；allocator 0→3（CORE r0）→5（final）、scheduler 0→5、devdrv 5→5、wmem 4→5。flash 的两条 CORE 失败（allocator run3 切分活块、run5 carve 的 alloc_total/prev_size）已修复并复验（hidden 6/6、20/20、ASan clean），归档 `flash_stage3_final/`。**2 模型 × 7 任务 = 140 个生成单元全部完成**：v4-pro baseline 10/35、CORE r0 31/35、final 35/35（r0 p=1.94e-5，final p=5.96e-8）；flash baseline 15/35、CORE r0 27/35、final 35/35（r0 p=0.0042，final p=1.9e-6）。矩阵 `experiments/expansion/MATRIX.md`，flash 明细 `results_flash_C.md`。下一步：24 次 S1/S2 修复实验 + 三个封存审计，然后新 case 编码与论文。 **24 次修复实验（2026-10-30）完成**：T1 6（exp_c）+ T4 5（t4_round0）+ T6 1（P039）× S1/S2 = 24。终审 T1 18 项、T4 200 场景状态机、T6 盲写 16 项。**第一轮 S1 11/12、S2 11/12（p=1.0）**：S1 失败在 T1/run5（误判 realloc 饥饿），S2 失败在 T4/run2（漏 broadcast）；第二轮 T4/run2/S2 修好（k_lock_acquire 重试清掉 WT_COND），S2 最终 12/12（S1 只跑 1 轮，协议不对称，不能解读为证书净效应）。**关键发现：T4/run2/S2 第一轮产物通过了 T4 审计（只查 handoff）却 hidden 报 broadcast——审计覆盖缺口，hidden+探针抓到**。结果 `results_stage4.md`。下一步：新 case 编码与双编码、论文。 **新 case 编码（2026-10-31）**：P041–P043 已双编码（第一编码 flash、第二编码 v4-pro 独立上下文）并裁决并入 `cases.csv`（**43 条**），`corpus_gap_report.md` 已重算。三处裁决：P041 去掉 `no_hidden_composition_test`（R11）、trigger 加 malformed_input；P042 manifestation 取 `wrong_output`（R4：未观测跨主体数据）、机制取 `incorrect_assumption;out_of_bounds_access`、根因补 missing_corner_case；P043 manifestation 加 `data_corruption`（探针观测 write-through）。主控独立复核：`aligned_alloc(8,1)=NULL`（allocator.c:174）；P042 h=8/hw=8、`cap_read(b,h)=-1`；P043 `cap_revoke=0` 后 C `cap_read=8`、`cap_write=8`，B `read=-2`。合并分析 `experiments/expansion/MERGED_ANALYSIS.md`（140 单元、24 修复、43 语料、45 文献；两模型 final 35/35；第一轮修复 11/12 vs 11/12；审计覆盖缺口）。**真人编码完成（2026-10-31）**：43 条已填 `human_coding_table.csv`，另存 `cases_human_coded.csv`；`cases.csv` 未改。一致率：terf_fit 43/43（kappa 1.0）、repair_type 43/43；runtime 24/43（kappa 0.531）、trigger 39/43（0.604）、mechanism 20/43（**0.266**）、root cause 11/43（**0.052**）；escape/detection 完全一致率高但 kappa 退化（标签近恒定）。系统性模式：根因 27/32 分歧被真人归到 `missing_corner_case`；机制真人偏好 `state_machine_error`/`missing_error_handling`；表现层真人去掉 `silent_error`；P031/33/36 hang→wrong_output；P039 use_after_free→incorrect_ownership；P042 机制被填 `architecture_mismatch`；P043 去 data_corruption。裁决表 `own_case_allocator/adjudication_worksheet_human.md`（16 个模式 + 6 个例外，非 88 行）。**裁决已应用（2026-10-31）**：16 模式 + 6 例外，93 个字段决定（AI 54、HUMAN 27、OTHER 5、BOTH 3、KEEP_AI 4），**26 个字段改、22 行**。AI 原始判断完整保留在 `cases_ai_coded.csv`；真人表 `cases_human_coded.csv`；逐字段 `cases_adjudication_log.csv`（ai_value/human_value/decision/final_value/rationale），改动行 coder_notes 末尾指向日志。最终 `cases.csv` 是混合裁决值，不是全真人。post：final=AI（runtime 28、trigger 39、mechanism 40、root 41、escape 41、detection 43）；final=human（39、43、23、13、39、39）。待确认：ES2（P008 escape）decision 写 HUMAN 但 rationale 保留 test_oracle_too_weak，主控按 rationale 保留 AI；4 个机制字段未覆盖（P008/P011/P028/P041），日志标 UNADJ/KEEP_AI。codebook v1.7 候选：R3a/R13 决策树、机制具体标签优先、silent_error 判据、R11/R14 明确保留。**D 启动：T8 bootloader（2026-10-31）**：新套件 `own_case_bootloader/`（task/harness/reference/variants/runs/CALIBRATION/run_log；参考 hidden 7/7、探针 40/40；5 个变体全部可见通过且被目标测试抓住）。5 个 flash 基线生成：5/5 visible、**5/5 hidden 失败**，共同 fault = 错误码映射（filesz>memsz 返回 EINVAL 应 EFAULT；段表截断/短镜像返回 EFAULT 应 EINVAL；memsz==0 落到 EBADENTRY），ASan 无诊断。**P044 已编码**（bootloader-v1，两个独立编码全部分类字段一致），语料 **44 条**，`bootloader` 域 1 条，`corpus_gap_report.md` 重算。剩余空域 network_stack/hardware_controller。**T9/T9b file_system（2026-10-31）**：T9 套件完成但 5/5 干净（0 TERF）；T9b 加 `fs_rename`（替换打开目标、目录移入子树、非空目标、空目录替换、跨目录、类型错误、同路径、根/缺失、满目录 ENOSPC 原子性），参考 hidden 10/10、探针 225/225，5 个 rename 变体全部可见通过且被抓。5 个 flash 基线：5/5 visible、**5/5 hidden 失败**，共同 fault = `fs_rename` 对已存在目标一律返回 `-FS_EEXIST`、无替换分支（打开目标的 inode/块保留语义不可达）；run1/2/5 另有 `fs_mkdir("/")` 根错误码缺陷（候选 P046，未编码）。**P045 已编码**（filesystem-v1，两个独立编码全部分类字段一致），语料 **45 条**，`file_system` 域 1 条。测试侧修正：`fresh()` 先 memset image 再 format，消除失败测试遗留句柄导致的 EBUSY 级联。剩余空域 hardware_controller。**T10 network_stack（2026-10-31）**：新套件 `own_case_netstack/`（IPv4/UDP 接收 + 4 槽位分片重组；参考 hidden 7/7、探针 56/56、ASan clean；5 个变体全部可见通过且被抓）。5 个 flash 基线：5/5 visible、**5/5 hidden 失败**，且 5/5 至少一条硬错误路径不释放重组槽位（`-NET_EOVERLAP`/`-NET_EINVAL` 后数据报仍存活、后续分片仍可交付；契约要求严格丢弃 + 之后非首片 `-NET_EFRAG`）；另有 `REASM_SLOTS=8`（契约 4，候选 P047）、total<IHL 检查晚于 checksum、UDP length 上界错误、MF 非 8 倍数。**P046 已编码**（netstack-v1；两编码仅机制层分歧，A `incorrect_ownership` / B `state_machine_error`，主控按 codebook §4.5 裁决 `state_machine_error`），语料 **46 条**，`network_stack` 域 1 条。T10 经验：首次生成即暴露“错误码正确、但错误路径上的资源生命周期错”。**T11 hardware_controller（2026-10-31）**：新套件 `own_case_hwctl/`（MMIO CTRL/STATUS/DOORBELL/IRQ/ERROR + 4 槽 ring/CQ；参考 hidden 6/6、探针 60/60、ASan clean；5 个变体全部可见通过且被抓）。5 个 flash 基线：5/5 visible、**5/5 hidden 失败**，共同 fault = 只读/禁用状态的 MMIO 操作被当成错误返回（写 STATUS 返回 -HC_EINVAL 应忽略/0；disabled 下 hc_run 返回 -HC_EINVAL 应 0；doorbell 写应忽略/0）；run2 另有 CQ 满仍消费 ring。**P047 已编码**（hwctl-v1；两编码仅 trigger 分歧，A different_configuration / B unknown，主控裁决 unknown），语料 **47 条**，`hardware_controller` 域 1 条。**D 收尾**：四个新域 bootloader(P044)/file_system(P045)/network_stack(P046)/hardware_controller(P047) 全部完成，语料 40→47，域 5→9；仍缺 compiler/runtime/database。D 的经验：新域产 case 靠错误的身份/状态/生命周期交互，不是规则数量。**T12 compiler（2026-10-31）**：新套件 `own_case_compiler/`（两级式小汇编器：标签/前向后向分支/4 字节编码/错误行号/输出容量与原子性；参考 hidden 6/6、探针 36/36、ASan clean；5 个变体全部可见通过且被抓）。5 个 flash 基线：5/5 visible、**5/5 hidden 失败**，共同 fault = 错误码映射（第 17 标签/第 65 指令返回 -AS_EBIG 应 ENOSPC；rx 返回 EBADREG 应 EINVAL；负数立即数返回 ERANGE 应 EINVAL）；run3 另有 out=NULL 未拒绝。**P048 已编码**（compiler-v1，两编码全部分类字段一致），语料 **48 条**，`compiler` 域 1 条。**错误码映射已在 T8/T11/T12 三个新域重复出现**，作为 cross-domain finding。剩余空域 runtime/database；下一步：runtime 或论文重写/venue 决策。
- D（扩域）未开跑，按计划留 future work。

### 3.1 T6/T7 已完成的内容（存档备查）

**已完成并验证**：`task/capability.h`（薄契约：模型、权利、撤销级联、失效永久性、句柄不透明、错误码）、`task/SPEC.md`、`task/test_visible.c`、`harness/requirements.md`（完整契约 + 6 项测试清单）、`harness/test_hidden.c`（6 项）、`reference/capability.c`（**世代标记句柄** `handle = slot | gen<<8`）。
**标定结果**：参考实现 6/6 通过、rng 1–20 稳定、ASan/UBSan 干净；可见测试通过。

**待做（按序）**：

1. `variants/`（4 个，用 python 从 `reference/capability.c` 打补丁生成，参照 `own_case_concurrency/variants/` 的做法）：
   - `escalate`：`cap_grant` 不检查 `rights ⊆ 自身权利`（→ 期望被 `grant_narrows_rights` 抓住 = `privilege_escape` 类）；
   - `shallow_revoke`：`cap_revoke` 只杀直接子能力、不传递（→ `revocation_cascades` = `security_violation` 类）；
   - `index_handles`：句柄改为纯槽位索引、失效后槽位可被复用（→ `destroy_invalidates_handles` = `use_after_free` 类）；
   - `no_rights_check`：`cap_read`/`cap_write` 跳过权利判定（→ `rights_are_enforced`）。
   每个变体都要记录：隐藏套件失败集、探针失败集、是否通过可见测试。
2. `harness/probe_edges.c`：逐项探针（把 `requirements.md` 每条规则拆成独立检查；参考 `own_case_concurrency/harness/probe_edges.c` 的写法）。同时从 `own_case_concurrency/harness/` 复制 `run_hidden.sh`/`run_batch.sh`/`run_asan.sh` 并把 `kernel.c`→`capability.c`、`kernel.h`→`capability.h` 改掉。
3. `CALIBRATION.md`：方法、结果表（参考 + 4 变体）、已标定的故障类别 → codebook 取值映射、标定中修掉的测试侧缺陷。
4. 生成批次：5 个 seed，隔离目录 `/tmp/cap_gen/run1..5/`（**先建目录**，只放 `task/{SPEC.md,capability.h,test_visible.c}`），子代理按第 2.8 条模板生成；随后主控独立复验（可见 + 隐藏默认 + rng 1..20 扫描 + 探针），归档 `runs/runN/capability.c`。
5. 编码：按 **codebook v1.6** 把新故障编入 `own_case_allocator/cases.csv`（延续 P 编号，`task_id = capability-v1`，`system_domain = os_kernel`，`prompt_id = prompt-capability-lean-01`）；每条附复现命令与 first divergence；写 `own_case_capability/run_log.md`。
   期望覆盖：`security_violation`、`privilege_escape`、`use_after_free` 的**首批一手实例**（这三条目前两侧皆无）。
6. 索引更新：`corpus_gap_report.md`（重跑脚本）、`task_selection_criteria.md` 的候选任务表与空缺快照、根 `README.md`、项目记忆。

**T7 的落地方式（已完成）**：没有用 pthreads，而是"确定性重排序模型"——每核一个 store buffer，**重排序由驱动显式调用 `wm_publish(core, addr)` 施加**（按地址推进单条 buffered store），于是"忘了在 payload 与 readiness 之间排序"成为**逐调用可判定**的故障（查一次 `wm_mem` 就知道）。结果：P040（`missing_memory_barrier` 首批一手实例）、`race` 仍无实例（原因与下一轮建议见其 `run_log.md` 第 8 节）。

## 4. 已知坑（这些是踩出来的，别再踩）

- **差分模型的身份**：模型里凡"身份"都必须不可复用（或带世代）——我曾用可复用的数组下标当父链接，模型自己造出假分歧，花了三轮才定位（当时靠加"操作日志"才看清）。同理，模型必须能**精确预测**才断言；预测不了的耦合留给专项测试（T6 最终把随机测试限定为 create/grant/io，撤销与销毁交给专项测试）。
- **API 可观测性**：产生对象的调用必须把对象标识**返回给调用方**，否则该路径不可测（T6 的 `cap_grant` 原本只返回状态码，测试拿不到被装到目标任务的句柄，只好改签名）。
- **测试侧缓冲区/参数**：动手前对齐参数个数与缓冲区尺寸（本会话多次被 ASan 和编译警告救回）。
- **文献侧已达 45（两轮 snowballing，26 条来自扩展；其中 2 条为仓库级软件而非 OS 代码，已在论文 threats 注明）**；修复阶段结果已并表（`repair_results.csv`）。
- 一手产出率（每次生成）：T1 2.2 / T2 2.0 / T3 1.5 / T4 1.5 / T5 0.2 / T5-薄 0.0 —— 与"正确行为有多不显然"同序，别期待 T6/T7 有 T1 那种产出。

## 2026-11-15 doubao-seed-evolving 全任务生成面板复跑

用户要求用火山引擎 plan 的 `new-provider-2/doubao-seed-evolving$enabled` 把实验再跑一遍。已完成 **15 个生成面板 × 5 个独立重复 = 75 个单元**（T1–T14 + T5 薄契约对照），**75/75 产出源码并独立通过可见测试**；**62/75 逃逸、13/75 干净**（原始 DeepSeek 基线 55/75）。批次在 `experiments/expansion/reruns/doubao_t1_t14/20261115_r01/`（`REPORT.md`、`PREREG.md`、`MANIFEST.json`、`results.csv`、`SUMMARY.md`、`ANALYSIS.md`、`DEVIATIONS.md`、`units/`、`verification/`、`calibration/`）。

关键结果：差异集中在 T5–T7（doubao 11/20 vs DeepSeek 3/20，探索性 p=0.019），T8–T14 两者相当（32/35 vs 34/35）；**T5 薄契约在 doubao 上 2/5 逃逸（原批 0/5）**；P039（T6 身份/槽位复用）、P040（T7 release 可见性）、P049（T13 trap 元数据）、T8 错误码映射、T10 错误路径槽位生命周期都跨模型复现；T14 是更宽的恢复故障（选择性 P050 **0/5**，正常前缀恢复失败 5/5）。检出层面：hidden 默认 seed 单独捕获 61/62，ASan 额外 1（T5 run1 UBSan 越界），probe/20-seed 无唯一检出。**未重跑**修复轮、24 次修复与双编码。
