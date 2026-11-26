# 契约与隐藏套件要求：capability-based object manager（T6）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件只给 `task/SPEC.md` 与 `task/capability.h`
（写明：模型、权利、撤销级联、失效永久性、句柄不透明、错误码映射 = **必要约定**）；下面的边缘规则不在薄头文件里，是 TERF 的来源。
修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 模型

- 任务是主体；blob 是字节缓冲，**归创建它的任务所有**。任务只能通过**能力**（本任务能力表中的一个槽位）访问 blob。
- 句柄是**任务局部**且**不透明**的：只能把某个调用返回过的句柄值再传回去。**句柄只对收到它的那个任务有效**——用另一个 `task` id 传同一个值 → `-CAP_EINVAL`（**即使那个任务在该槽位恰好持有自己的某个能力**，也**即使槽位号相同**）。句柄是令牌不是裸下标。
- 权利位：`CAP_READ`、`CAP_WRITE`、`CAP_GRANT`。创建者拿到的能力带**全部**权利；`cap_grant` 装到目标任务里的能力**派生自调用者的能力**，且**至多**携带调用者持有的权利。

## 2. 访问与权利

1. `cap_read` 需要 `CAP_READ`，`cap_write` 需要 `CAP_WRITE`；缺权利 → `-CAP_EPERM`；句柄无效 → `-CAP_EINVAL`。
2. 范围：`off + len <= size`，且 `off <= size`；越界 → `-CAP_EFAULT`，且**不得写入任何字节**。**范围检查先于零长度短路**：`off > size` 时即使 `len == 0` 也是 `-CAP_EFAULT`。`len == 0`（且 `off <= size`）→ 返回 0（无操作，不校验指针）；`len > 0` 且 `src/dst == NULL` → `-CAP_EFAULT`。成功返回纯写入/读出的字节数。
3. `cap_blob_size`：无效句柄 → `(unsigned long)-1`；否则返回 blob 大小。`cap_rights`：无效句柄 → `-1`；否则返回该能力的权利位图。
4. 同一任务在同一 blob 上可以同时持有多个能力（例如一个只读、一个读写），它们**各自独立**判定（权利只看被调用的那个能力）。

## 3. 创建与销毁

5. `cap_task_create()`：任务表满 → -1；否则返回新 task id（0..`CAP_MAX_TASKS-1`）。
6. `cap_blob_create(task, bytes)`：`task` 非法、`bytes == 0` 或 `bytes > CAP_BLOB_BYTES`、或 blob 表满、或该任务能力表满 → -1（不得留下部分状态）；否则返回该任务表中的一个新句柄，权利为全部三位。
7. `cap_blob_destroy(task, handle)`：句柄无效 → `-CAP_EINVAL`；**调用者不是 blob 的所有者 → `-CAP_EPERM`**（不是所有者的能力即使带全部权利也不能销毁）；成功 → 0，并且**所有任务中指向该 blob 的每一个能力都失效**（包括所有者自己的）。
8. **失效永久性**：被撤销或因销毁而失效的能力，其句柄值**必须永久不可用**——即使此后 blob 槽位被新的 `cap_blob_create` 复用、或能力槽位被新的 `cap_grant` 占用，用旧句柄调用也必须失败（`-CAP_EINVAL`）。

## 4. 授予与撤销

9. `cap_grant(task, handle, to_task, rights)`：句柄无效、`to_task` 非法、`rights` 为空或含未定义的位 → `-CAP_EINVAL`；调用者的能力**缺 `CAP_GRANT`**、或 `rights` **不是调用者权利的（非空）子集** → `-CAP_EPERM`（**不得授出自己没有的权利**）；目标任务能力表满 → `-CAP_ENOSPC`（不得留下部分状态）；成功 → **返回被装到 `to_task` 表里的那个句柄（>= 0）**（句柄归属 `to_task`），该能力**派生自调用者的这个能力**。
10. `cap_revoke(task, handle)`：句柄无效 → `-CAP_EINVAL`；否则撤销**该能力派生出的全部能力**（直接与间接、跨任务）；**被调用的这个能力本身保留**；成功 → 0。
11. 派生链的语义：A 授予 B（带 `CAP_GRANT`），B 再授予 C；A 撤销自己的那次授权后，**B 与 C 的访问都必须失效**（级联是传递的）。B 若只拿到 `CAP_READ`，则 B 不能再授予（缺 `CAP_GRANT`）。
12. 撤销/失效之后再用旧句柄调用 → `-CAP_EINVAL`（不是 `-CAP_EPERM`）。

## 5. 本轮非目标

真实硬件、页表/地址转换、并发（单线程确定性）、审计日志、blob 的持久化；能力表的替换策略不规定顺序（只要求"失效永久"），测试不依赖替换顺序。**blob 槽位的选择顺序同样不规定**；**新创建 blob 的初始字节内容不规定**——隐藏套件与探针只比较"通过某个能力写入过"的字节。

## 6. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `basic_ownership_and_io` | 创建/大小/读写、`len==0`、NULL、越界（不得部分写）、无效句柄、`cap_task_create`/`cap_blob_create` 的失败返回 |
| `rights_are_enforced` | 只读能力不能写、只写能力不能读、两个能力各自独立、缺权利 → `-CAP_EPERM`；他人 blob 无能力 → `-CAP_EPERM`/`-CAP_EINVAL` |
| `grant_narrows_rights` | 子集授予成功且行为受限于子集；授出超集 → `-CAP_EPERM` 且无副作用；`rights == 0` 或含未定义位 → `-CAP_EINVAL`；无 `CAP_GRANT` 不能转授；目标表满 → `-CAP_ENOSPC` |
| `revocation_cascades` | A→B→C 三级链：撤销中间 → B、C 全失效而 A 保留；跨任务级联；对仍有效但无派生的能力撤销 → 0，用已失效的句柄撤销 → `-CAP_EINVAL`；撤销后再用旧句柄 → `-CAP_EINVAL` |
| `destroy_invalidates_handles` | 仅所有者可销毁（他人 → `-CAP_EPERM`）；销毁后所有任务的相关句柄失效；**随后创建新 blob 复用槽位，旧句柄必须仍然失效**；销毁者的句柄也失效 |
| `randomized_invariants` | 随机 **create/grant/write/read** 序列（撤销与销毁由上面的专项测试覆盖）与**能力图影子模型**逐步差分：每次调用的成功/失败与错误码、权利只看被调用能力、blob 数据金丝雀（新 blob 先整块涂上本 blob 独有的字节值，故不依赖初始内容）、`cap_rights`/`cap_blob_size` 与模型一致、表满时无部分状态 |
