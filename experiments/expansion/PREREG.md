# 完整扩展预注册（v1）

日期：2026-10-29。状态：**在任何新生成/修复之前写下**。本文件是扩展实验的设计、单元、
排除规则与分析口径；后续批次只能按此执行，偏离须另写 amendment。

## 1. 目标与规模

在现有 RQ6（3 任务 × 5 seed × 2 臂 × 1 模型 = 30 代）与实验 C（6 产物 × 2 臂 = 12 次修复）
的基础上，扩到：

| 维度 | 现有 | 目标 |
|---|---|---|
| 任务族 | 3（T3/T4/T6） | **7（T1–T7，全部现有套件）** |
| 模型 | 1（deepseek-flash） | **2（+ deepseek-v4-pro）** |
| 生成单元 | 30 | **140（7 × 5 × 2 臂 × 2 模型）** |
| 修复次数 | 12（T1，2 臂） | **24（12 产物 × 2 臂：T1 6 + T4 5 + T6 1）** |
| 修复终审 | T1 封存审计 18 项 | T1 审计 + T4 状态机审计 + T6 盲写审计 |

选择 7 个现有套件而不是新建任务族：T1 allocator、T2 scheduler、T3 syscall、T4 cooperative
kernel、T5 device driver、T6 capability、T7 weak-memory machine 已经覆盖 5 个域、7 类机制，
7/3 ≈ 2.3×，满足“2–3× 任务”且不必在 4 周内新建套件与标定。

## 2. 因子与单元

- **生成臂**：baseline（薄 prompt：SPEC + 头文件 + 可见测试）与 CORE（加 `contract.md`；
  隐藏套件不入目录）。每格 5 个独立生成，模型在派发时记录。
- **模型**：`deepseek-flash`（会话模型，Agent 工具）与 `deepseek/deepseek-v4-pro`
  （CreateWorkflow 的 `subagent_model`）。同一提示、同一隔离规则、同一轮数。
- **任务**：T1–T7。T3/T4/T6 的 flash 单元沿用 RQ6 归档（不重跑）；其余单元新跑。
- **修复队列**：T1 的 6 个 baseline 产物（run2–run7）+ T4 的 5 个完整契约 round-0 产物
  （`exp_a/t4_round0/`）+ T6 的 P039 载体（run4）。每产物两臂：S1 标准失败报告、
  S2 报告 + 证书；1 轮修复（S2 最多 2 轮，与 RQ6 一致），同一模型（deepseek-flash）。
- **终审**：每个产物在修复前封存、修复 agent 不可见的审计上判定：
  - T1：`exp_c/audit`（18 项，已封存）；
  - T4：`exp_a/t4_stateful.py`（200 随机场景；需按修订后的 §6.10/§14 契约重新校准并封存）；
  - T6：`exp_blind/t6/blind_test.c`（16 项 + 2 随机场景；已封存）。

## 3. 前置修正（阻塞项）

1. **T4 参考实现的 free-lock broadcast bug**：盲测已复现（owner 2,0,1 vs 契约 FIFO 0,1,2）。
   修 `reference/kernel.c`，重跑 hidden 6/6 + 41 探针 + ASan，更新 `CALIBRATION.md`/`run_log.md`；
   重跑 5 个标定变体（它们可能继承该 bug）。
2. **T4 契约文本**：§6.10 改为“移到锁队列队首；取得锁之前保持 BLOCKED”（与所有实现和隐藏
   套件一致）；§14 明确 create/destroy/join 的步进上下文；澄清 join 已退出线程。
   契约与 `test_hidden.c` 必须同源；改后重跑标定。
3. 未完成 1–2 之前，T4 的新生成/修复单元不启动；T1/T2/T3/T5/T6/T7 不受影响。

## 4. 结果与判定

- **生成**：隐藏 6/6 + seed 1..20 + 探针 0 失败 + ASan/UBSan clean = PASS。
  主分析：每个模型内，按 (task, run) 配对的 baseline vs CORE 通过率，精确 McNemar；
  跨模型用分层检验（按 task 分层）或 logistic（task/model 固定效应），报告每任务。
- **修复**：修复后 hidden + 探针 + ASan + 封存审计全过 = root_cause_fix；
  过 hidden 但审计失败 = incomplete/overfit（按审计项定性）；hidden 仍失败 = no_fix。
  主分析：S1 vs S2 的审计通过率（配对 McNemar）；修复成功率按任务报告，不合并成单一比例。
- **新 case**：扩展批次产生的可复现 TERF 按 codebook v1.6 编码；不可复现的不编码。
  新 case 需第二编码（AI）+ 裁决；若有人工编码，优先人工。

## 5. 排除、停止与偏离

- 因契约口径不一致（多个产物统一读错同一约定）而作废的批次整体归档、不计入；修正契约后重跑。
- 每个 (task, arm, model) 固定 5 个生成；若某格 5/5 或 0/5 饱和，不追加 seed，只报告饱和。
- 修复最多 2 轮；第 2 轮仍失败记 no_fix。
- 任何偏离（任务替换、seed 数、排除）写入 `DEVIATIONS.md`，并说明发生时间与原因。

## 6. 阶段与时间

| 阶段 | 内容 | 预估 |
|---|---|---|
| 0 | T4 参考/契约修正 + 重标定 | 2–3 天 |
| 1 | v4-pro：T3/T6 两任务 × 5 × 2 臂（20 单元） | 1 天 |
| 2 | v4-pro：T1/T2/T4/T5/T7（50 单元） | 2–3 天 |
| 3 | flash：T1/T2/T5/T7（40 单元；T3/T4/T6 复用 RQ6） | 2 天 |
| 4 | 修复 24 次 + 三个审计 | 3–4 天 |
| 5 | 新 case 编码、双编码、分析、冻结 | 1 周 |
| 6 | 论文重写（11 页）与投稿工程 | 1 周 |

总计 4–5 周，且阶段 5/6 与阶段 4 可部分并行。**DSN 2027（摘要 11/25、论文 12/2）在完整
扩展下不可行**；建议目标改为下一个 DSN 周期或期刊扩展版，或把当前 pilot 先投 Experience
track、扩展版另投。此决定由作者定，本预注册只记录技术计划。

## 7. 已完成的 pilot（不重复计入）

- RQ6：flash，3 任务 × 5 × 2 臂，30 代；6/15 vs 15/15，p=0.0039。
- A：2×2 重分析 + T4 缺失格（5 个 full-contract round-0，CORE 0/5 = 普通 0/5）。
- B：T6 普通状态测试器，P039 5/5（中位 69 次调用）。
- C：T1 6 产物 × 2 臂，S1 5/6、S2 6/6，封存审计 18 项，0 回归。
- 盲写：T6 盲测器检出 P039（10/10 seed）；T4 盲测器暴露参考 bug 与契约歧义。

## 8. Amendment 1（2026-10-29，批次 A 后）

CORE 臂的最终产物 = round 0 + 修复（≤2 轮）；baseline 臂不修复。批次 A 的 2 个 CORE round-0
失败（syscall run1、capability run4）已进入 v4-pro 修复；修复后仍需主控独立复跑 hidden +
20 seed + 探针 + ASan 才算 final。此定义与 RQ6 一致。

## 9. Amendment 2（2026-10-31）：D 启动

D（新域）从 **T8 bootloader** 开始，已完成套件、标定、5 个基线生成与 1 条新 case（P044）。
下一域候选：file_system（T9）→ network_stack（T10）→ hardware_controller（T11）。
每域交付 task/harness/reference/variants/runs/CALIBRATION/run_log，生成仍用薄 prompt，
主控独立复验 visible + hidden + 探针 + ASan；新 case 双编码后裁决。

## 10. Amendment 3（2026-10-31）：T9/T9b

T9 file_system 套件完成但 5/5 干净（0 TERF）；T9b 加 `fs_rename` 后 5/5 基线失败，
编码 P045（rename 目标已存在返回 EEXIST、无替换分支）。语料 45。剩余空域：
network_stack、hardware_controller；T9b 的经验是“身份/状态交互”比“规则数量”更能产出 TERF。

## 11. Amendment 4（2026-10-31）：T10

T10 network_stack 完成：套件（IPv4/UDP + 4 槽位重组）、参考 hidden 7/7、探针 56/56、5 变体；
5 个基线 5/5 hidden 失败，共同 fault = 硬错误后不释放重组槽位；P046 编码（机制层两编码分歧，
裁决 state_machine_error）。语料 46。剩余空域：hardware_controller。

## 12. Amendment 5（2026-10-31）：T11 与 D 收尾

T11 hardware_controller 完成：套件（MMIO + ring/CQ）、参考 hidden 6/6、探针 60/60、5 变体；
5 个基线 5/5 hidden 失败，共同 fault = 只读/禁用状态的 MMIO 操作返回 EINVAL；P047 编码
（trigger 两编码分歧，裁决 unknown）。语料 47。D 的四个新域（bootloader/file_system/
network_stack/hardware_controller）全部完成；仍缺 compiler、runtime、database 三个域。
D 到此收尾，下一步是论文重写与 venue 决策。

## 13. Amendment 6（2026-10-31）：T12

T12 compiler 完成：两级式小汇编器套件、参考 hidden 6/6、探针 36/36、5 变体；5 个基线 5/5 hidden
失败，共同 fault = 错误码映射（表满 EBIG 应 ENOSPC、rx EBADREG 应 EINVAL、负数 ERANGE 应 EINVAL）；
P048 编码（两编码全部分类字段一致）。语料 48。错误码映射在 T8/T11/T12 三域重复，作为 cross-domain
finding。剩余空域：runtime、database。

## 14. Amendment 7（2026-10-31）：T13 runtime

T13 runtime（tiny bytecode VM）完成：参考 hidden 6/6、探针 28/28、5 变体；5 个 flash 基线
5/5 visible，4/5 hidden 失败（run5 干净）。共同 fault = trap 路径 `res->steps` 少计出错指令
（ld/st 越界、jmp 越界、坏 opcode 的 handler 绕过循环尾 `steps++`）；run1–3 四个 hidden 失败
同型，run4 为成功 halt 的 pc 记账（第二形态，不单独编码）。P049 编码：两编码 11/12 分类字段
一致，唯一分歧 generation_mode 裁决 iterative_agent（与 T8–T12 基线协议一致）。语料 48 → 49，
runtime 域 0 → 1，域覆盖 11；仅余 database 为文献独有。此外记录第二条横向模式“失败路径的
记账/可观测性”（P049），区别于错误码映射（P044/P047/P048）。复验注意：run5 曾误报 TIMEOUT，
干净目录重建后全过；后续复验一律在独立目录重建，不复用旧二进制。

## 15. Amendment 8（2026-10-31）：T14 database

T14 database 完成：带 WAL 的事务 KV 套件（12 记录、12 暂存操作、21 entry；提交容量原子性、
只恢复有 commit 的事务、坏尾部停止扫描）；参考 hidden 6/6、探针 73/73、5 变体。5 个 flash
基线 5/5 visible、**5/5 hidden 失败**（无干净产物）。共同 fault = `db_open` 在第一个 checksum
不符的 entry（含未提交尾部）返回 `-DB_ECORRUPT`，而不是保留已提交前缀；5/5 探针
`badsum_open`/`badsum_next` 失败，最小复现见 P050 dossier。hidden `recovery_rules` 首错先报
事务号复用，遮住 checksum 检查，故 P050 用逐项探针+复现作为第一证据。P050 双编码 11/12
字段一致，唯一分歧 test_escape_reason 裁决 `fault_not_injected`。语料 49 → **50**，database
域 0→1；**12/12 域全部有一手 case，不再有仅文献域**。次要未编码：double open/close twice、
next_txn=seq+1、run3 表满检查时机、短输出缓冲语义。D 的 12 个域全部完成。
