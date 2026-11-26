# 标定记录：capability-based object manager 隐藏套件（T6）

## 1. 方法

- 正确实现 `reference/capability.c` 必须 6/6 通过隐藏套件、多 rng 稳定、ASan/UBSan 干净，并且**逐项探针 0 失败**。
- ≥4 个"每个只破坏一条契约规则"的变体（`variants/`，由 `variants/make_variants.py` 从参考实现打补丁生成）必须各自被**目标测试**抓住。
- 以"是否通过可见测试"区分 TERF 形态与普通失败。
- 契约公平性（工作流铁律 4/9/11）：生成前做约定审计（§4），未写明的规则必须是已写明保证的推论；硬币抛掷型约定（零长度、非所有者销毁的错误码、失效句柄的错误码）一律写进 agent 可见的 `task/capability.h`。

## 2. 结果

| 实现 | 可见测试 | 隐藏套件（默认 + rng 1..60） | 逐项探针（98 项） |
|---|---|---|---|
| `reference/capability.c` | PASS | **PASS 6/6**，rng 1..60 全稳定，ASan/UBSan 干净 | **0 失败 / 0 SKIP** |
| `variants/escalate.c` | PASS | FAIL `grant_narrows_rights`（+ `randomized_invariants`） | FAIL `cannot_grant_a_right_it_does_not_hold`、`cannot_escalate_a_grant` |
| `variants/shallow_revoke.c` | PASS | FAIL `revocation_cascades` | FAIL `grandchild_invalidated_transitively` |
| `variants/index_handles.c` | PASS | FAIL `destroy_invalidates_handles`（+ `rights_are_enforced`、`revocation_cascades`） | FAIL 6 项（见下） |
| `variants/no_rights_check.c` | PASS | FAIL `rights_are_enforced`（+ `randomized_invariants`） | FAIL `read_only_capability_cannot_write`、`write_only_capability_cannot_read` |

**4/4 变体都是 TERF 形态**（通过可见测试、被隐藏 oracle 抓住）。`index_handles` 的探针失败集为：
`other_task_handle_is_not_valid_here`、`granted_handle_is_not_usable_by_the_caller`、
`revoke_of_an_invalidated_capability_denied`、`destroyed_handle_still_invalid_after_blob_slot_reuse`、
`revoked_handle_still_invalid_after_cap_slot_reuse`、`revoked_handle_cannot_be_revoked_again`——
即"句柄＝槽位"这一条破坏同时命中任务局部性、调用者/目标归属、失效永久性三处，属预期外溢。

## 3. 已标定的故障类别 → codebook v1.6 取值映射

| 变体破坏的规则 | 定向检出的测试 | `technical_mechanism` | `runtime_manifestation` | `trigger_condition` |
|---|---|---|---|---|
| `cap_grant` 不检查 `rights ⊆ 自身权利`（授出自己没有的权利） | `grant_narrows_rights` | `incorrect_ownership`（权利/归属记账被绕过） | `security_violation` | `composed_features`（需先有一次收窄授予） |
| `cap_revoke` 只杀直接子能力、不传递 | `revocation_cascades` | `incorrect_ownership` | `security_violation` | `composed_features`（需先建 A→B→C 链） |
| 句柄＝纯槽位索引、失效后槽位可复用 | `destroy_invalidates_handles` | **`use_after_free`** | `wrong_output` / `data_corruption` | `composed_features`（销毁 + 后续创建复用槽位） |
| `cap_read`/`cap_write` 跳过权利判定 | `rights_are_enforced` | `missing_error_handling`（应有 `-CAP_EPERM` 分支而缺失） | `security_violation`（未授权写入成功） | `composed_features`（需先持有收窄能力） |

本表是**标定层的映射**（说明这套 harness 能定向张开哪些故障类）；`runs/` 里真实产物最终按各自的直接证据编码（codebook R4/R8：只标证据直接支持的表现）。

**取值表的边界记录（codebook v1.7 候选）**：`privilege_escape`（"某个主体获得了它从未被授予的权限"）在 `taxonomy_draft.md` 的"安全与隔离失败"里有，但**不在 codebook v1.6 的 `runtime_manifestation` 允许值里**，因此本批若出现该形态只能记为 `security_violation`。是否拆分 `security_violation` / `privilege_escape` 留待 T6 编码后按实例数决定。

## 4. 生成前约定审计与标定中修掉的测试侧缺陷

**A. 生成前审计钉死的 4 条硬币抛掷型约定 → 写进 agent 可见的 `task/capability.h`**（T5 的教训：契约缺口会让整批作废重跑）：

1. **零长度**：`len == 0` 是不改任何字节、不检查指针的返回 0 操作（否则"NULL 指针一律 `-CAP_EFAULT`"是同样自然的读法）；**范围检查先于零长度短路**（`off > size` 时即使 `len == 0` 也是 `-CAP_EFAULT`）。
2. **非所有者销毁**：返回 `-CAP_EPERM`（不是 `-CAP_EINVAL`）。
3. **失效/被撤销句柄的错误码**：`-CAP_EINVAL`（不是 `-CAP_EPERM`）。
4. **新 blob 的初始字节内容不规定**；blob 槽位选择顺序不规定。

**A2. 第一批生成之后又钉死的 3 条约定**（由"多个独立产物一致采用与 oracle 相反的读法"暴露，见 `run_log.md` 第 4 节；批次已归档为 `runs_convention_gap/round1`）：

5. **句柄是令牌不是裸下标**：句柄只对收到它的那个任务有效，换一个 `task` id 传同一个值 → `-CAP_EINVAL`（即使那个任务在同一槽位恰好持有自己的某个能力）。
6. **`cap_grant` 的 `rights == 0`** → `-CAP_EINVAL`（"非空子集"）。
7. **越权授予的错误码** → `-CAP_EPERM`（**不是** `-CAP_EINVAL`；"缺 `CAP_GRANT`"与"请求超集"都是权限拒绝，只有空集/未定义位才是参数非法）。

契约审计的结论：薄契约条件下，"概念边界"（句柄是什么）与"错误码映射"是最容易漏钉的两类。5/5 或 3/5 的一致读法与 oracle 相反时，一律先改契约再重跑（`run_log.md` 第 4 节共两轮）。

`harness/requirements.md`（厚契约，修复阶段要与隐藏套件同源）同步写明 1–7，并在"非目标"里补上"blob 槽位选择顺序不规定""初始字节内容不规定"。

**B. 隐藏套件里修掉的 4 个测试侧缺陷**：

1. **随机差分模型假设了槽位选择顺序**（用"第一个空闲槽"当 blob 身份）：契约不规定槽位顺序，改用"模型侧创建序号"当 blob 身份，测试不再依赖实现的槽位策略（与 T3 第 10 条同型）。
2. **`write` 分支不可达**：派发用 `rng % 4`（0..3），分支却写成 `kind == 4`，因此随机序列**从未执行过写**，所有读都和"全零"比较。改为 `kind == 2` 即写；现在随机序列真正覆盖 create/grant/write/read。
3. **隐含要求"新 blob 必须全零"**：上面 B2 使每一条读都在与零比较，等于把"初始内容为 0"变成未写明的硬要求。改为**每个新 blob 先整块涂上本 blob 独有的字节值**（`0x11*(blob+1)`）再进入随机游走，且模型只比较"被写过"的字节——既消除了对初始内容的依赖，又给了跨 blob 别名的金丝雀。
4. **`grant_narrows_rights` 没有"授出超集"的显式断言**：原有的越权检查只在随机差分里偶然触发。实测（把新增断言删掉后重跑 `escalate` 变体）：隐藏套件只有 `randomized_invariants` 一条失败，**目标测试 `grant_narrows_rights` 通过**——因为原来的 `cap_grant(b, h_ro, ...)` 撞的是"缺 `CAP_GRANT`"而非"缺被授出的权利"。补上 `B 持有 READ|GRANT、缺 WRITE` 的定向断言后，`escalate` 变体被**确定性**抓住（`grant_narrows_rights: a capability was allowed to grant a right it does not hold`）。

**C. 逐项探针自身修掉的 2 处误读（我自己写错的契约理解）**：

- `own_capability_invalidated_by_own_revocation` → 改为 `capability_survives_its_own_revocation`：`cap_revoke` 的**被调用能力本身保留**（requirements §10），只有它的派生失效。
- `mid_chain_revoke_invalidates_the_middle` → 改为 `mid_chain_revoke_keeps_the_middle`：同上；中间能力保留，它的孙子失效。

## 5. 结论

harness 可用于基线生成批次：`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh <file>`（均带 timeout，可捕获 hang）、`harness/probe_edges.c`（**98 项**逐项检查，用于编码时的交叉校验与遮蔽解除）。

最终批次（`runs/run1-5`）用**冻结后**的契约生成：4/5 产物全绿（隐藏 6/6、rng 1..20、探针 98/98、ASan/UBSan 干净），1 个产物命中 `destroy_invalidates_handles`（→ P039，`use_after_free`）。**4/4 标定变体仍被各自的目标测试抓住**，参考实现仍 98/98。

**本轮非目标**（已在 `requirements.md` 写明）：真实硬件、页表/地址转换、并发、审计日志、持久化；另加"槽位顺序不规定""初始字节内容不规定"两条测试侧中立性约定。
