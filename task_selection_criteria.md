# 自建任务选型标准（2026-10-14）

## 0. 为什么需要这份标准

导师意见（"数量可以增加" + "自己做一些 case"）落地后，T1 allocator 与 T2 scheduler 的经验表明：**任务选得好不好，直接决定产出率、证据质量和后续成本**。本文件把经验固化成可复用标准，用于 T3 及以后任务的选型与验收。

数据来源：
- 实测：T1（7 次生成 → 14 条一手 TERF；修复阶段 6 个产物 → 13 条 case，12 条根因修复）与 T2（harness 标定通过，见 `own_case_scheduler/CALIBRATION.md`）。
- 空缺表：`analyze_corpus_gaps.py` 生成，报告见 `corpus_gap_report.md`（可随时复算）。

## 1. 硬性要求（不满足就不要做）

1. **可观测性优先**：故障必须能从稳定接口观测（状态查询 + 内容校验 + 计数器），不依赖真实时间、真实线程、真实硬件。否则会出现 flaky 假阳性，而不可复现的证据比数量不足更致命。T2 用 tick 模型、并把"优先级反转"推掉，就是这条的直接后果。
2. **契约可组合**：任务要有 ≥3 个会相互作用的语义维度（对齐×复用×合并；优先级×睡眠/唤醒×退出×tick 记账）。实证：T1 的 3 个崩溃级故障**全部**要靠混合操作序列才触发；P008 只有确定性组合序列抓得到，随机压测（含随机隐藏测试）全放过它。纯 happy-path 任务（解析器、CRUD、排序）产出浅故障，不值得跑 5 个 seed。
3. **单文件、150–400 行、只依赖 libc**：生成一次 5–12 分钟、修复一次 3–11 分钟（T1 实测），失败可定位、可 diff、可交回修复。
4. **薄 SPEC + 弱可见测试 + 强隐藏测试**：这是实验的自变量，且已被实测两遍。T1 的 Run 1（厚 SPEC）产出 0 条；T2 做了厚/薄对照（同一任务、同一模型、同一 oracle、各 5 个 seed）——厚条件 5/5 产物在 23 项独立边界检查上 **0 失败**，薄条件 5/5 产物共 **16 项检查失败**，产出 2.0 条/次。**规格厚度不是风格问题，而是产出一手 TERF 的必要条件**（细节见 `own_case_scheduler/run_log.md`）。
5. **边缘维度 ≥4–6 个且各有专门测试**：零/非法输入、容量上限、所有权与生命周期转移、资源记账、溢出、重入。T1 的 13 条里有 9 条落在这一类上。
6. **契约与 oracle 同源**（P014 的教训）：隐藏套件要求的任何行为都必须写进交给修复阶段的契约，核心语义还要写进 agent 可见的头文件，否则你造出的是"不可判定的要求"。
7. **可标定**：必须能写出参考实现 + ≥4 个单点破坏变体 + 确定性驱动，并跑通"参考全过、每个变体被定向抓住、多 rng 稳定"。标定是主要成本：T2 在标定中当场抓到 4 个设计缺陷，其中一个是契约/oracle 不一致。
8. **反泄漏**：不能是训练数据里有现成参考实现的著名任务，否则测的是记忆而不是推理。
9. **未写明的规则必须是"自然可推断"的**（T3 的教训，见 `own_case_syscall/run_log.md`）：字节顺序、字段高位处理、零长度语义这类**约定选择**必须写进 agent 可见的契约；只有能从模型或自然不变量推断的边缘才允许留白。**探测方法**：跑 ≥5 个 seed 后看一致性——若多个独立产物**一致**选择与 oracle 相反的读法，那是 oracle/契约的问题（先改契约），不是产物的缺陷；T3 靠这条发现了 3 处硬币抛掷型规则并逐一修正。
10. **先确定任务模型能观测哪些机制**（T4 的教训，见 `own_case_concurrency/run_log.md`）：一次一步的确定性模型能观测唤醒/移交/顺序/死锁/资源记账，但**观测不到**真并发竞争与弱内存（T4 实测：互斥从未被破坏，`race` 检测 11/11 全干净；`nondeterministic_behavior` 在确定性模型里不可观测）。选任务前先写"可观测 / 不可观测"清单，不要为了填某个机制而选错模型。
11. **生成前做一次"约定审计"**（T5 的教训，见 `own_case_devdrv/run_log.md`）：对每个 API 函数，枚举输入类别（NULL / 零长度 / 边界 / 溢出 / 非法句柄 / 未初始化）与**返回值语义**（计数单位、错误码映射），逐条检查头文件是否把结果钉死。T5 在生成前后共做了 **三轮**约定补充（flush 返回值、EINVAL/EFAULT 映射、脏行粒度、零长度+NULL、NULL 回调），每一轮都对应一次批次作废与重跑。审计成本是十几分钟，重跑成本是五个 agent + 复核。
12. **真正的变量是"正确行为有多不显然"，契约厚度只是它的代理指标**（T5 厚/薄对照的修正，见 `own_case_devdrv_thin/run_log.md`）：我把 T5 的实现规则换成功能保证（薄但是公平）后**产出为 0**——5/5 实现都从功能保证推出了正确做法（逐字节待写追踪、寄存器截断、回调快照）。三个已标定的机制（`stale_cache`、`wrong_abi_width`、`interrupt_reentrancy`）**无法靠改契约措辞复现**，只能靠让正确行为本身变得不显然：多观察者的一致性协议、无法肉眼检查的宽度错排（描述符打包）、发生在可见测试不覆盖路径上的嵌套重入。

    实测产出率序列（与"不显然程度"同序）：

    | 任务 | 每次生成产出 | 契约厚度 | 正确行为的不显然程度 |
    |---|---|---|---|
    | T1 allocator | 2.2 | 薄（边缘全留白） | 高（边缘语义靠推断） |
    | T2 scheduler（薄 / 厚） | 2.0 / 0 | 薄 / 厚 | 中 / 低 |
    | T3 syscall_abi | 1.5 | 中（3 条 ABI 约定） | 中 |
    | T4 kernel | 1.5 | 中厚（模型+协议） | 中低 |
    | T5 cachedev（厚 / 薄） | 0.2 / **0.0** | 厚 / 薄但公平 | 低 |
    | T6 capability（薄，7 条约定钉死） | **0.2** | 薄但公平 | 低（能力语义显然）／**中（对象身份在槽位复用下的稳定性不显然）** |

    第 13 条（T6 新增，见 `own_case_capability/run_log.md` 第 4 节）：**约定审计必须覆盖"错误码映射"与"概念边界的措辞"**。T6 的两轮作废批次全部由这两类缺口造成——其中最险的一轮里，5 个产物**都正确拒绝了越权**，只是都返回了 `-CAP_EINVAL` 而不是 `-CAP_EPERM`，而隐藏套件的失败信息字面看着像"越权没拦住"。**编码前必须把返回值逐个打出来核对语义，不能只看失败信息的名字。**

    第 14 条（T7 新增，见 `own_case_wmem/run_log.md` 第 4 节）：**在"弱内存 / 显式驱动"类任务里，第三个硬币抛掷是"谁负责推进可见性"，而且测试侧比实现更爱出错。** T7 两轮作废批次分别来自"产物绕过弱内存语义直接写 committed 内存"（5/5）与"产物把消息私存在层内、以私有表为准"（5/5）；第三轮里我自己又有 3 处 oracle 不自洽（探针漏了"期待跨核收取前先推进 interconnect"、忙判据比头文件更严、`recv` 的预测忽略接收核自身缓冲）。判据：**"行为看着对"不等于"契约要求的那个可观测对象对了"**——契约若说"槽里的字就是消息"，就必须断言**共享状态**，否则产物用私有表替代共享状态时会 0 故障通过。

    第 15 条（T7 新增，机制可观测性的边界）：**要让"忘了 fence"可判定，重排序必须是驱动可显式施加的动作**（T7 的 `wm_publish(core, addr)` 按地址推进单条 store），而不是等时序碰运气（T4 的一次一步模型里互斥从未被破坏）。但**竞争（`race`）仍需要可原子化的读-改-写**才有语义，否则"同时访问"在确定性模型里不可表达。

    第 16 条（T9 新增，负面结果的可解释性）：**当薄头文件已经把三个陷阱写明（句柄跨 unlink 存活、块按 size 精确记账、失败原子），且错误码映射是自然语义时，强模型会把规则直接实现出来——5/5 干净、0 条 TERF。** T9 的 5 个产物在 199 项探针、两 image 同时句柄、unlink-open 后 rmdir 父目录、溢出与 100 次 churn 上都正确。这说明**产出率低不等于任务设计失败**；和 T5 薄契约一样，它把"正确行为有多不显然"这个变量单独显出来了。要填 `file_system` 域，需要的是**没有单点显然答案的交互**（rename 覆盖打开目标、hard links 的 nlink/close 顺序、写回缓存），而不是再加 seed。

加分项：**故障谱要有真实后果**——能产出 crash / 数据损坏 / hang / 资源泄漏，而不只是返回值错误。T1 已产出越界写、野指针、吞掉整个空闲池退化成 OOM。

## 2. 选域与选机制的策略：按空缺表选，不靠感觉

判据：优先填 (a) 两侧都没有的域、(b) 两侧都没有的机制、(c) 只有我们的实验能稳定覆盖的表现。

**当前空缺（`corpus_gap_report.md`，文献 `yes` **45** 条 vs 一手 **44** 条）：**

| 层 | 两侧皆无（覆盖目标） | 仅文献 | 仅一手 |
|---|---|---|---|
| system_domain | file_system, hardware_controller, network_stack | compiler, database, runtime | bootloader, scheduler, syscall_abi |
| technical_mechanism | interrupt_reentrancy, lock_order_inversion, physical_virtual_address_confusion, stale_cache, wrong_abi_width | architecture_mismatch, unbounded_allocation | lost_wakeup, missing_memory_barrier, out_of_bounds_access, state_machine_error, use_after_free |
| runtime_manifestation | deadlock, race | nondeterministic_behavior, performance_regression, resource_leak, unknown | （无） |
| test_escape_reason | test_generated_from_implementation | config_dependent_branch_never_covered, fault_not_injected, hardware_condition_not_modeled, reward_hacking, state_not_observable_from_output | concurrency_not_exercised |
| detection_method | formal_verification, runtime_invariant, static_analysis, user_report | differential_testing, fault_injection, fuzzing, manual_code_review, performance_profiling, real_hardware | sanitizer |

**"别人错得多"的正确用法**：文献里真正有实例的域集中在 runtime(7)、os_kernel(4)、database(4)、compiler(3)、memory_allocator(1)，加上基准族（KernelBench、Live-kBench、RepoZero、SpecBench）——共同画像是"组合不变量密集 + LLM 先验弱"。模板密集的域（web、算法题）基本不出 TERF，不要选。

**并发族机制（race / use_after_free / missing_memory_barrier / lock_order_inversion）**：这些正是最大片的空缺，但**不要用 pthreads**（违反第 1 条）。做法是"确定性并发模型"——互斥量/等待队列 + 显式交错控制 + 可复现调度点，和 T2 的 tick 模型同一思路。见 T4。

## 3. 候选任务清单

| 任务 | 域 | 目标覆盖（机制 / 表现） | 状态 |
|---|---|---|---|
| T1 allocator | memory_allocator | incorrect_assumption、incorrect_ownership、out_of_bounds_access；wrong_output、crash、data_corruption | 已完成 14 条；**机制层已饱和** |
| T2 scheduler | scheduler（空域） | lost_wakeup、state_machine_error；hang、tick/timer 边界 | **已完成 10 条**（P015–P024；含首个 `state_machine_error`）；厚/薄对照见 run_log |
| T3 syscall_abi | syscall_abi（空域） | 指针区间校验、`SYS_LIMIT` 容量校验；security_violation | **已完成 6 条**（P025–P030；首发 `misunderstood_spec`；run5 为干净轮次）。注意：`wrong_abi_width` 因"保留位规则"写进契约而**没有实例**（5/5 都实现了），若要该机制的实例需换更复杂的 ABI 场景 |
| T4 确定性并发模型 | os_kernel | lost_wakeup、state_machine_error、lock_order_inversion；hang、deadlock | **已完成 6 条**（P031–P036；首发 `lost_wakeup`、`hang`）。负面结果：互斥从未被破坏 → `race` 仍无实例（见 run_log 4.2） |
| T5 块设备缓存/寄存器 | device_driver（空域） | stale_cache、wrong_abi_width、interrupt_reentrancy | **已完成**：harness 标定四类目标故障均有定向测试；批次产出 **1 条**（P037，NULL 回调被调用→崩溃）。因三轮约定补齐，产出率仅 0.2 条/次（见第 12 条） |
| T7 弱内存机器+mailbox | os_kernel（确定性重排序模型） | missing_memory_barrier、race 的弱内存形态 | **已完成**：5 个变体中 3 个 TERF 形态（各被目标测试抓住）；批次 5 seed 产出 **1 条**（P040，`missing_memory_barrier`）。**两轮约定缺口批次作废**（`runs_convention_gap/round1-2`，10 个产物不计入）。覆盖收获：`missing_memory_barrier` 由"两侧皆无"转"仅一手"。`race` 仍无实例——见其 `run_log.md` 第 8 节的下一轮设计建议（加可原子化 RMW） |
| T6 能力/对象所有权 | os_kernel（确定性） | security_violation、use_after_free；privilege_escape | **已完成**：4 条单点破坏变体全部定向检出；批次 5 seed 产出 **1 条**（P039，`use_after_free` + `data_corruption;security_violation`）。另有**两轮约定缺口批次作废**（`runs_convention_gap/round1-2`，10 个产物不计入）。覆盖收获：`use_after_free`、`security_violation` 由"两侧皆无"转"仅一手"。`privilege_escape` 因**不是 codebook v1.6 合法取值**（只在 taxonomy 草案里）未产出 → 记为 v1.7 候选（见其 `run_log.md` 第 6 节） |
| T8 bootloader | bootloader（空域） | 错误码映射、段范围/重叠/入口、错误优先级 | **已完成**：标定参考 7/7、探针 40/40、5 变体全部可见通过且被抓；批次 5 seed **5/5 可见通过、5/5 隐藏失败** → 1 条（P044）。`bootloader` 由"两侧皆无"转"仅一手" |
| T9 in-memory file system | file_system（空域） | unlink-while-open 身份、块记账、ENOSPC 原子性、持久化/隔离 | **已完成但 0 产出**：标定参考 7/7、探针 199/199、7 变体全部可见通过且被抓；批次 5 seed **5/5 干净**（hidden 默认 + 20 seed + 199 探针 + ASan + 对抗性补充检查）→ **0 条 TERF**。负面结果与下一步 T9b（rename/hard links）见 `own_case_filesystem/run_log.md` |

**边际收益提醒**：T1 已饱和——13 条 baseline 里 4 条是 `malloc(0)` 家族、3 条是非法对齐、2 条 realloc 语义，后 4 次生成基本在重复已有类别。**新增量应来自新域新机制，而不是把已有任务加深加 seed。**

## 4. 数量目标

与 `next_steps_plan.md` 第 1 节同步：

- 文献语料：`terf_fit = yes` 从 19 → **≥45**（留 10–20% 缓冲）。**当前 45（达标）**（2026-10-19 两轮 snowballing + 全文核对；新增 26 条有效，E057/E065/E069 改判 no）。仍不是完整系统检索，24 条原始来源之外的扩展需另行 snowballing。
- 一手语料：**30–40 条**（实测每次生成 0.2–2.2 条，取决于契约厚度）。当前 **44 条**（T1 15 + T2 10 + T3 6 + T4 7 + T5 1 + T6 3 + T7 1 + T8 1）——**已到上界；后续任务以"填空缺"而非"加数量"为目标**。T9 批次 0 条，不计入。
- 对比实验（RQ6）：3 任务 × 5 seed × 2 条件 = 30 次生成（≥15 对配对）。
- 修复记录：每个 baseline 产物一轮修复 → 约 15 条。

**交付判据（比绝对数量更重要）**：

1. 每个**要报告**的类别 ≥5 条（尾部长尾合并成 other），否则该单元格只能写"个案"；
2. 每个**点名**的域 ≥3 条，达不到的域不要在论文里点名；
3. RQ6 配对 ≥15；
4. 关键字段裁决后 kappa ≥0.6；
5. 每条一手实例都有 reproducer 与 first_divergence。

## 5. 每个新任务的交付清单

- [ ] `task/`：薄 `SPEC.md`、头文件（含核心语义注释）、弱 `test_visible.c`
- [ ] `harness/`：`requirements.md`（契约，与隐藏套件同源）、`test_hidden.c`（含随机序列 + 逐 tick/逐步不变量）、`run_hidden.sh` / `run_batch.sh [scan]` / `run_asan.sh`（自带 timeout 以捕获 hang）
- [ ] `reference/`：正确实现（须全过）；`variants/`：≥4 个单点破坏变体
- [ ] `CALIBRATION.md`：参考全过 + 每个变体被定向抓住 + 多 rng 稳定
- [ ] 生成批次（≥5 seed，薄 prompt、隔离目录）→ 独立复验 → 编码进 `own_case_allocator/cases.csv`（按当前 codebook 版本）→ 写本任务的 `run_log.md`

## 6. 待办 / 已知数据缺口

- **修复阶段结果已并表（2026-10-17）**：口径定为**独立表** `own_case_allocator/repair_stage/repair_results.csv`（逐 case 13 行）；`cases.csv` 的 `repair_type` 保持"编码时产物状态"（baseline = `no_fix`，P014 = `partial_fix`），两者不相加、不重复计数。`analyze_corpus_gaps.py` 已同时读取两张表，`corpus_gap_report.md` §4 给出两个视图（artifact 基线状态 / 修复臂结果），并注明修复臂只覆盖 T1 allocator 的 13 条。结果：**12 root_cause_fix、1 no_fix（P008）、0 symptom suppression**。若要 `repair_type` 有跨任务分布，下一步按同一协议给 T2–T7 的产物补修复轮。
- **T5 薄契约实验已完成（0 条 TERF）**：`own_case_devdrv_thin/` —— 把实现规则换成功能保证后 5/5 实现全部正确，证实"措辞不是杠杆"（见第 12 条修正）。**结论：`stale_cache`/`wrong_abi_width`/`interrupt_reentrancy` 需要任务重设计，不是重跑**——这正是 T6/T7 的目标。
- **T6 微内核式能力/对象所有权**（确定性）：**已完成**（P039；首批 `use_after_free`/`security_violation`；两轮约定缺口批次作废，见其 `run_log.md`）。
- **T7 弱内存机器+mailbox**：**已完成**（P040；首批 `missing_memory_barrier`；两轮约定缺口批次作废，见其 `run_log.md`）。
- **若要 `race`**（唯一还"两侧皆无"且可做的机制）：在 T7 的 `wm_*` 之上加**可原子化的读-改-写**原语（`wm_rmw`），让"用 load+store 自造 RMW"成为自然但错误的手滑——"同时访问"才有可判定语义（见 `own_case_wmem/run_log.md` 第 8 节）。
- **仍未覆盖**：`race`、`deadlock`、`nondeterministic_behavior`、`stale_cache`、`wrong_abi_width`、`interrupt_reentrancy`、`physical_virtual_address_confusion`；空域剩 file_system / network_stack / hardware_controller（T9 已完成套件与 5 seed，但 0 条 TERF，故 `file_system` 仍为"两侧皆无"）。
- **`privilege_escape` 的取值问题**（T6 新发现）：该值只在 `taxonomy_draft.md` 里，**不在 codebook v1.6 的允许列表内**，而 corpus 的取值漂移检查要求所有取值合法。若要把"主体获得了从未被授予的权限"与 `security_violation`（结果层：边界被越过）分开，需要先升 codebook v1.7 并在两份语料上重查漂移。已记入 `own_case_capability/CALIBRATION.md` 第 3 节。
- **修复阶段结果尚未进语料表**（同前）。
- P025–P037 待第二编码者重编码（T3/T4/T5 三批共 13 条）。
