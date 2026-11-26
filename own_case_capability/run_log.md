# 自建 case 运行记录：capability-based object manager（T6）

## 1. 条件与设计

- 薄条件（主基线）：`task/SPEC.md` + 薄 `task/capability.h`。头文件给出**必要约定**：模型（任务是主体、blob 归创建者、能力＝本任务表中的一个槽位）、**句柄是令牌而非裸下标**（只对收到它的任务有效）、权利位与"授予不得超出自身权利且必须是非空子集"、撤销的**直接与传递**级联（被调用的能力本身保留）、销毁的失效永久性、错误码映射（含 `-CAP_EPERM` 与 `-CAP_EINVAL` 的边界）、范围与零长度语义。
- 边缘留白（只写在 `harness/requirements.md`）：表满时的无部分状态、句柄复用的具体机制（世代/令牌都行）、撤销级联的实现方式、随机差分口径、槽位选择顺序与 blob 初始字节内容不规定。
- 与 T2/T3/T4 一致：可观测性优先（单线程确定性、无真实硬件）、契约可组合（权利 × 派生链 × 撤销级联 × 销毁失效 × 表容量）、单文件、只依赖 libc。
- 目标机制：`security_violation`、`privilege_escape`、`use_after_free` 的首批一手实例。

## 2. 标定（见 `CALIBRATION.md`）

参考实现 6/6、rng 1..60 稳定、ASan/UBSan 干净、**逐项探针 98 项 0 失败**；4 个变体（`escalate` / `shallow_revoke` / `index_handles` / `no_rights_check`）**全部通过可见测试**且各自被**目标测试**定向抓住（4/4 TERF 形态）。

标定阶段修掉 4 个测试侧缺陷（随机差分模型假设槽位顺序、`write` 分支因 `rng % 4` 与 `kind == 4` 不可达、由此隐含要求"新 blob 必须全零"、`grant_narrows_rights` 缺"授出超集"的显式断言）与探针自身 2 处误读（把 `cap_revoke` 的被调用能力当成会失效）。详见 `CALIBRATION.md` 第 4 节。

## 3. 生成批次（薄条件，5 个 seed）

生成模型 = **deepseek-flash**（本次会话的会话模型；`Agent` 工具的子代理跑在会话模型上且**无法指定模型**，而此前 P001–P036 用的 glm-5.3-flash 在本机不可用）。隔离目录 `/tmp/cap_gen3/run1..5/`（**先建目录**，只放 `task/{SPEC.md,capability.h,test_visible.c}`，md5 `c65d5401…`）；提示词按铁律 2.8 的模板（只读这三个文件、写单文件实现、跑到 `VISIBLE TESTS PASSED`、不修改给定文件、不写额外文档）。全部由**主控独立复跑**验证。

| 产物 | 可见 | 隐藏套件（默认 + rng 1..20） | 探针（98 项） | ASan/UBSan | 结论 |
|---|---|---|---|---|---|
| run1 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |
| run2 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |
| run3 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |
| run4 | PASS | FAIL `destroy_invalidates_handles`（20/20 seed） | 2 失败 | 同上失败（非内存错误） | **1 条 TERF（P039）** |
| run5 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |

- 产出：**1 条 TERF（P039），0.2 条/次**（4/5 是干净轮次，分母照记）。这是第一次"薄契约下大部分产物全绿"的结果，见第 6 节与选型标准第 12 条。
- run4 探针失败集：`destroyed_handles_other_task_still_invalid_after_reuse`、`destroyed_handle_cannot_be_granted_after_reuse`。

## 4. 两轮约定缺口（批次作废重跑，**不计入语料**）

薄契约条件下，"概念边界"与"错误码映射"是最容易漏钉的两类。**三轮**生成（round1 → round2 → 本轮）中前两轮**全部**因约定缺口作废，归档在 `runs_convention_gap/round1`、`round2`：

### round1（被 3 类一致读法暴露）

| 未钉死的规则 | 产物的读法（多独立产物一致） | oracle 读法 | 处置 |
|---|---|---|---|
| `len == 0` 与 `off > size` 的优先级 | 5/5 先短路零长度 → 返回 0（认为"不校验指针"蕴含不校验偏移） | `off > size` → `-CAP_EFAULT` | 写进头文件（"范围检查先于零长度短路"；我此前那句"零长度不看指针"反而支持了它们的读法） |
| 句柄的"任务局部"含义 | 3/5 读成"调用任务的表内下标"（换任务 id 传同一值是合法的） | 句柄是令牌，只对收到它的任务有效 | 写进头文件（"句柄是令牌不是裸下标"） |
| `cap_grant(rights == 0)` | 2/5 接受为"无权利能力" | `-CAP_EINVAL` | 写进头文件（"非空子集"） |

### round2（被 1 类一致读法暴露，且**极难从失败名看出来**）

| 未钉死的规则 | 产物的读法 | oracle 读法 | 处置 |
|---|---|---|---|
| 越权授予（`rights ⊄ 自身权利`）的错误码 | **5/5 返回 `-CAP_EINVAL`**（把"请求了不该有的权利"读成"invalid rights"） | `-CAP_EPERM` | 写进头文件（"缺 `CAP_GRANT` 与请求超集都是权限拒绝 → `-CAP_EPERM`；只有空集/未定义位才是 `-CAP_EINVAL`"） |

**这一轮的教训值得单列**：round2 的 5 个产物**都正确拒绝了越权**，只是错误码不同——隐藏套件报出来的名字是 `a capability was allowed to grant a right it does not hold`，字面看着像"越权没拦住"。我是**把返回值逐个打出来**（`-2` 而不是 `-1`）才定位到这是错误码映射而非权限检查缺失。**编码时不能只看失败信息的名字**：先确认产物的语义行为，再看它用了哪个错误码。

### 方法学结论（与 T3 第 9 条、T5 第 11 条同源，此处第三次复现）

1. 约定审计（选型标准第 11 条）必须覆盖**错误码映射**，不只是输入类别与返回语义："同一类拒绝用哪个码"是完整的硬币抛掷。
2. 多 seed 一致性（第 9 条）在**本轮两次**救了数据：3/5 与 5/5 的一致反向读法都指向契约，而不是产物缺陷。若只跑 1 个 seed，round2 的 `-CAP_EINVAL` 很可能被记成一条"越权未拦截"的假 TERF。
3. 代价记录：薄契约任务的实际成本 = 标定 + **3 轮**生成（15 个产物，其中 10 个作废）。这与 T5 的"三轮约定补齐"同量级，建议写进论文的方法部分与成本讨论。

## 5. P039：故障的完整证据与复现器

**产物**：`runs/run4/capability.c`（md5 `07c92258…`）。可见测试通过，隐藏套件默认与 rng 1..20 **全部**在该项失败，探针 2 项失败——**确定性可复现**（铁律 6 的门槛满足）。

**根因（`cap_blob_destroy`，run4 第 221–241 行）**：失效清扫在循环体内通过 `e->blob` 取 blob 下标：

```c
e = cap_lookup(task, handle);      /* e 就是调用者自己那一格 */
b = &blobs[e->blob];
if (b->owner != task) return -CAP_EPERM;
for (t = 0; t < CAP_MAX_TASKS; t++)
    for (s = 0; s < CAP_MAX_CAPS; s++)
        if (caps[t][s].used && caps[t][s].blob == e->blob)   /* ← cap_free 已经把 e->blob 改成 -1 */
            cap_free(&caps[t][s]);
```

`cap_free` 会把 `e->blob` 置为 `-1`，而 `e` **正是**清扫扫到的第一格（`t=task, s=slot`），所以第一格之后的所有比较都拿 `-1` 去比——**只有调用者自己那格被释放**，其它任务指向该 blob 的能力全部存活。这些能力之所以在销毁后仍读不到东西，只是因为 `cap_lookup` 还有一条 `if (!blobs[e->blob].used) return NULL;`；**一旦后续 `cap_blob_create` 复用了同一个 blob 下标，存活的能力就"复活"了**。

这正是 HANDOFF 第 4 节记下的那个坑的又一次复现：**用可复用的数组下标当对象身份**（blob 下标）、并且**在循环里用了被就地修改的别名**。参考实现是先把 `bg = b->gen` 存到局部、再按 `blob == 下标 && blob_gen == bg` 双重匹配。

**最小复现器**（8 步，`own_case_capability/run_log.md` 本节；参考实现对照行给出 oracle 值）：

| 步 | 调用 | run4 | oracle |
|---|---|---|---|
| 1 | b 拿到 a 的 blob 上的能力（READ\|WRITE） | — | — |
| 2 | `cap_blob_destroy(a, owner_handle)` | `0` | `0` |
| 3 | 销毁后立刻 `cap_read(b, hb, 0, dst, 4)` | `-2` (EINVAL) | `-2` |
| 4 | a 创建**一个无关的**新 blob（复用同一槽） | `192` | — |
| 5 | 复用后 `cap_read(b, hb, 0, dst, 4)` | **`4`** | `-2` |
| 6 | 复用后 `cap_write(b, hb, 0, buf=AA…, 4)` | **`4`** | `-2` |
| 7 | a 用新句柄读自己的新 blob | **`aa aa aa aa`** | `00 00 00 00` |
| 8 | `cap_rights(b, hb)` | **`3`** | `-1` |

第 5–7 步是**后果**的直接证据：b 读到了它从未被授予的（新）对象，并且**写穿**了同一对象，属主的 blob 被跨主体改写；第 8 步显示"已销毁的能力"重新报出权利位。

> 复现时的一处测试侧纠正（铁律"缓冲区/参数"）：第一版复现器把 `out[]` 和填充它的 `cap_read()` 写在同一个 `printf` 的参数表里，C 的参数求值顺序未指定，打印出的是旧值（`00`），与"写穿成功"的证据矛盾。改成**逐语句顺序执行**后证据一致。这条与标定阶段被 ASan/编译警告救回的那几次同类。

## 6. 编码

- **P039** 按 **codebook v1.6** 编入 `own_case_allocator/cases.csv`（26 字段，`task_id = capability-v1`、`prompt_id = prompt-capability-lean-01`、`seed = 4`、`model_name = deepseek-flash`、`system_domain = os_kernel`、`generation_mode = iterative_agent`、`tests_passed = visible_test`）：
  - `runtime_manifestation = data_corruption;security_violation`（两条都有第 7 步与第 5/6 步的直接观测支撑，R4/R8）
  - `technical_mechanism = use_after_free`（已销毁对象的能力被槽位复用"复活"，悬垂引用解析到新对象）
  - `generation_root_cause = missing_corner_case`（R13：规则**已写明**——"销毁使**每个任务**中该 blob 的每个能力失效，且即便表被复用也必须永久不可用"——产物**也写了**遍历全部任务的清扫，但被"就地修改别名 + 下标复用"绕过 → "写了却没生效"）
  - `trigger_condition = composed_features`（R16：需要先销毁、再让后续 create 复用同一下标）
  - `test_escape_reason = visible_tests_too_narrow`、`detection_method = hidden_test`（隐藏套件直接报出，探针独立复现；按 R14 两者同属实验者隐藏 oracle，不记 `runtime_invariant`）、`repair_type = no_fix`、`confidence = high`、`terf_fit = yes`
- **覆盖收获**（`corpus_gap_report.md` 复算）：`use_after_free` 与 `security_violation` 由"**两侧皆无**"转为"仅一手"——本项目首批一手实例。
- **未能产出**：`privilege_escape` 仍未有一手实例。原因是**它不是 codebook v1.6 的合法取值**（只存在于 `taxonomy_draft.md` 的"安全与隔离失败"），本轮的越权形态只能落在 `security_violation`。已在 `CALIBRATION.md` 第 3 节记为 **codebook v1.7 候选**：是否把 `security_violation`（结果层：边界被越过）与 `privilege_escape`（路径层：主体获得了从未被授予的权限）拆开，待更多一手实例后再定。
- 4/5 干净产物不入表（0 TERF 的轮次同样计入产出率分母）。

## 7. 环境与脚本

- Linux + gcc 11.4。`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh <file>`（均带 timeout，可捕获 hang）、`harness/probe_edges.c`（**98 项**逐项探针）、`variants/make_variants.py`（从参考实现打补丁生成 4 个变体）。
- 归档：`runs/run1-5/capability.c`（本轮批次，进语料）；`runs_convention_gap/round1`、`round2`（约定缺口，**不计入**）；`reference/`、`variants/`、`task/`、`harness/`。

## 8. 产出率比较（与"正确行为有多不显然"同序）

| 任务 | 每次生成产出 | 契约厚度 | 说明 |
|---|---|---|---|
| T1 allocator | 2.2 | 薄（边缘全留白） | 边缘语义靠推断 |
| T2 scheduler | 2.0 | 薄 | |
| T3 syscall_abi | 1.5 | 中 | 3 条 ABI 约定 |
| T4 kernel | 1.5 | 中厚 | 模型 + 协议 |
| T5 cachedev 厚 / 薄 | 0.2 / 0.0 | 厚 / 薄但公平 | 三轮约定补齐 |
| **T6 capability** | **0.2**（1/5） | 薄（7 条约定钉死） | 4/5 全绿；唯一故障是"身份不可复用 + 就地修改别名"这一经典陷阱 |

T6 与 T5 厚契约同率（0.2），但**原因不同**：T5 是"正确行为太显然"，T6 是"正确行为显然，但**记账身份**这一层有一个真实陷阱"。这与选型标准第 12 条的修正一致——决定产出率的是"正确行为有多不显然"，而 T6 里"最不显然"的恰好是**对象身份在槽位复用下的稳定性**，不是能力语义本身。

## 第二编码（2026-10-16）

- 本条的第二编码已派发：编码者 B = **deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定），与 P037（T5）、P038（T4 补编）合并为一个收口输入包 `own_case_allocator/second_coder_package_closure.md`，输出 `own_case_allocator/cases_coderB_closure.csv`。
- 主控独立复跑（编码前）：可见 PASS；隐藏套件默认与 rng 1..20 稳定复现；逐项探针给出本条的失败项（详见该输入包第 4 节）。

### 裁决（2026-10-16）

- 裁决前一致率见 `own_case_allocator/coding_agreement_closure.md`：**机制层与编码者 B 独立一致**；分歧只在根因/表现/触发三处。裁决结果：P037 的根因采纳 B（`underspecified_requirement`，R13——该规则的 NULL 处理分支产物里根本不存在，没有"写了却被绕过"这回事）；P039/P040 维持 A（R8 复核）；并已给 R8/R16 补判据说明。`cases.csv` 相应改动见 `adjudication_worksheet_closure.md`。
