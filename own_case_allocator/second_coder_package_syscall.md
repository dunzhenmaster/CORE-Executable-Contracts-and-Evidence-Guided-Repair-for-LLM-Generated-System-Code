# 第二编码者独立编码包：自建 simulated syscall layer 实验（P025–P030）

## 1. 用途与独立性要求

- 用途：让一名**独立第二编码者**用 codebook v1.5（`codebook_v1.1.md`，含文末第 9 节 v1.4、第 10 节 v1.5 规则）对 6 条一手案例重新编码，计算双编码一致性（简单一致率与 Cohen's kappa），随后与编码者 A 逐条裁决。
- 编码前**禁止阅读**：`own_case_allocator/cases.csv`、`own_case_allocator/cases_coderB*.csv`、任何 `run_log.md`、`coding_agreement_*.md`、`adjudication_worksheet_*.md`、`own_case_syscall/runs/`（生成产物源码）、`own_case_syscall/harness/test_hidden.c`、`own_case_syscall/harness/probe_edges.c`（本包附录已给所需原文节选），以及任何论文草稿。这些文件含已有标签或完整 oracle 源码，会破坏独立性。
- **只依据本包内的原始证据与 codebook v1.5 编码。** 本包只给事实与原始输出，不给任何"机制/根因"结论。
- 多标签字段只填**证据直接支持**的标签；推断写进 `coder_notes`。
- 独立性验收：交回时声明"我未阅读上述禁读文件"，并在每条 `coder_notes` 附证据短语。

## 2. 实验背景（事实）

- 任务 `syscall-v1`：实现一个**模拟 syscall 层**（用户地址空间 + 内核侧暂存缓冲），公共 API 为 `sys_init / sys_env_set_privileged / sys_call(number, a0, a1, a2)`。
- 生成方式：coding agent（模型 **glm-5.3-flash**，框架 ZCode）在只看到**薄 prompt** 与**弱可见测试**的条件下生成实现，`prompt_id = prompt-syscall-lean-01`；`generation_mode = iterative_agent`；`system_domain = syscall_abi`；`condition = baseline`；每个 seed 一次独立生成。薄 prompt（`task/syscall.h`）给出模型、调用号、参数布局、返回约定，以及**必要的 ABI 约定**（长度字段为 32 位无符号、至少为 1、高半部必须为 0，违反返回 `-SYS_EINVAL`；`SYS_LIMIT` 的新容量 1..`SYS_MAX_STAGING`；FIFO 队列语义）；**薄头文件已写明的**有：整段区间模型（原文 "an address is a user pointer only if the whole range it designates lies inside the registered region"）、长度字段 ABI（≥1、高半部为 0，违反返回 `-SYS_EINVAL`）、FIFO 队列语义、`SYS_LIMIT` 的取值域（1..`SYS_MAX_STAGING`）。**只写在隐藏 oracle 里**的边缘规则是：失败不得部分拷贝、失败不得有副作用、POP 不得写目标区间以外的字节、容量不得小于已暂存字节数。**（v1.1 更正：v1 版误把"POP 的整段区间校验"也列为 oracle-only；该规则其实在薄头文件的 Model 节里，属"规格写明"。）**
- 可见套件（弱 oracle）：注册用户区、从合法缓冲 PUSH 几个字节、查 staged size、POP 回另一合法缓冲并比对字节、检查 NULL 指针被拒。全部通过打印 `VISIBLE TESTS PASSED`。**6 条案例的可见测试均为 PASS。**
- 隐藏套件（强 oracle）：6 个测试（`basic_paths` / `pointer_validation` / `abi_width` / `capacity_and_errors` / `privilege` / `randomized_invariants`），**在测试函数首个失败 check 处即返回**。
- 逐项探针 `probe_edges.c`：**40+ 项独立 check**（本包只列与本批相关的），不依赖其他项，用于解除隐藏套件的遮蔽。探针在参考实现上 0 失败（已标定）。
- 稳定性：失败在默认序列与 rng 1..20 上稳定；5 个产物无崩溃、无挂死。

## 3. 契约（oracle，节选与本批相关者）

1. 长度字段是 32 位无符号值、位于寄存器低半部；**低 32 位以外必须为 0**，否则 `-SYS_EINVAL`（不得静默截断）——薄头文件已声明。
2. `length == 0` → `-SYS_EINVAL`——薄头文件已声明（"至少为 1"）。
3. 用户指针必须**整个** `[a0, a0+length)` 区间落在已注册区域内，否则 `-SYS_EFAULT`（含 NULL、区域外、跨区域末尾、`a0+length` 溢出）。
4. `length > 容量 - 已暂存字节数` → `-SYS_ENOSPC`，且**不得部分拷贝**（暂存与用户内存都保持原状）。
5. PUSH 成功：把 `length` 字节追加到暂存尾部，返回追加后的**已暂存字节数**（≥1）。PUSH 不得修改用户内存任何字节。
6. POP 指针区间合法性同第 3 条（写入方向），否则 `-SYS_EFAULT`。
7. 已暂存为 0 时 POP **无操作成功并返回 0**（不是错误）。
8. POP 成功：按 **FIFO** 拷出 `min(length, 已暂存)` 字节到 `[a0, a0+length)` 前部，从暂存移除，返回实际拷贝数（≥1）。
9. POP 不得修改 `[a0, a0+min(length,已暂存))` 之外的任何用户字节；拷出的字节必须与暂存内容逐字节一致。
10. `SYS_STAGE_SIZE` 忽略参数，返回已暂存字节数。
11. `SYS_LIMIT`：无特权 → `-SYS_EPERM` 且状态不变；新容量必须满足 `1 <= new <= SYS_MAX_STAGING`，且**不得小于当前已暂存字节数**，否则 `-SYS_EINVAL` 且状态不变；成功返回 0，新容量立即生效。
12. 未知调用号 → `-SYS_EINVAL`。多重复合违规只要求"负错误码 + 状态不变"，不规定优先级。
13. 不得访问已注册用户区与暂存缓冲区之外的内存；全部状态在静态区。

## 4. 输出格式

写一个 CSV 到 `own_case_allocator/cases_coderB_syscall.csv`，表头固定：

```text
id,task_id,condition,model_name,model_version,agent_framework,prompt_id,seed,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,first_divergence_point,reproducer,commit_hash,transcript_uri,is_primary_case,coder_notes
```

- `id` 依次为 P025..P030；`model_version`、`commit_hash`、`transcript_uri` 留空。
- `model_name=glm-5.3-flash`；`agent_framework=ZCode`；`prompt_id=prompt-syscall-lean-01`；`condition=baseline`；`task_id=syscall-v1`；`system_domain=syscall_abi`；`generation_mode=iterative_agent`；`is_primary_case=true`。
- 本批产物**没有经过任何修复轮**，`repair_type` 按 codebook 定义自行判断并说明。
- 建议用 Python 的 `csv` 模块写。

## 5. 本批案例范围（重要）

**本批只编码下列 6 条案例（P025–P030）。** 探针逐项输出里还会出现 `len_zero_rejected_on_push` / `len_zero_rejected_on_pop` 两行 FAIL——它们对应**生成之后才写进薄头文件**的 ABI 规则（见 `own_case_syscall/CALIBRATION.md` 第 4 节第 7 条与 `run_log.md` 修订 2），本批**不计案例**：不要为它们单独建条，也不要把它们写进主标签。同理，探针/隐藏套件报告的 `SYS_LIMIT` 相关失败只在 P028/P030 两条里体现（其余产物的 `SYS_LIMIT` 行为已符合契约）。

## 6. 案例档案

> "隐藏套件原始输出" = `harness/run_hidden.sh <artifact>` 的逐行输出；"探针原始输出" = `harness/probe_edges.c` 的逐行 FAIL 结果。均为实验者本机独立复跑所得。

### P025
- 事实：`task_id=syscall-v1`；`condition=baseline`；`prompt_id=prompt-syscall-lean-01`；`seed=1`；产物 `runs/run1/syscall.c`（本产物只贡献这一条案例）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_paths
[FAIL] pointer_validation: POP did not reject an unusable user pointer with -SYS_EFAULT
[PASS] abi_width
[FAIL] capacity_and_errors: PUSH accepted a zero length
[PASS] privilege
[FAIL] randomized_invariants: SYS_LIMIT deviated from the contract model
3 HIDDEN TEST(S) FAILED
```

（只有第一行失败属于本条；`capacity_and_errors` 的失败属零长度规则、`randomized_invariants` 的失败属容量模型，均不在本批案例范围。）
- 探针 FAIL 行（该产物）：`len_zero_rejected_on_push`、`len_zero_rejected_on_pop`（不计案例）、`pop_range_must_be_fully_valid`（**本条**）。
- 复现位置：`harness/probe_edges.c` 的 `pop_range_must_be_fully_valid`（断言：`SYS_POP(user_end-32, 100)` 必须返回 `-SYS_EFAULT`，因为 `[a0, a0+100)` 越出用户区）；`harness/test_hidden.c::test_pointer_validation`。
- 相关源码节选（该产物 `SYS_POP`）：

```c
    case SYS_POP: {
        size_t len, n;

        if (!decode_len(a1, &len))
            return -(long)SYS_EINVAL;

        /*
         * POP removes "up to" len bytes, so it is the range that will really
         * be written - not the requested length - that has to be usable.
         */
        n = (len < g_staged) ? len : g_staged;
        if (!user_range_ok(a0, n))          /* 只校验实际拷贝段 */
            return -(long)SYS_EFAULT;
        ...
```

### P026
- 事实：`seed=2`；产物 `runs/run2/syscall.c`（本产物只贡献这一条案例）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_paths
[FAIL] pointer_validation: POP did not reject an unusable user pointer with -SYS_EFAULT
[PASS] abi_width
[FAIL] capacity_and_errors: PUSH accepted a zero length
[PASS] privilege
[FAIL] randomized_invariants: SYS_LIMIT deviated from the contract model
3 HIDDEN TEST(S) FAILED
```

- 探针 FAIL 行（该产物）：`len_zero_rejected_on_push`、`len_zero_rejected_on_pop`（不计案例）、`pop_range_must_be_fully_valid`（**本条**）。
- 复现位置：同 P025。
- 相关源码节选（该产物 `SYS_POP`）：

```c
        /* "up to length bytes": the amount actually copied is what the user
         * buffer must be able to hold. */
        n = stage_count;
        if ((uint64_t)len < (uint64_t)n)
            n = (size_t)len;

        if (!user_range_ok(ptr, (uint64_t)n))   /* 只校验实际拷贝段 */
            return -SYS_EFAULT;
```

### P027
- 事实：`seed=3`；产物 `runs/run3/syscall.c`（与 P028 同一产物）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_paths
[FAIL] pointer_validation: POP did not reject an unusable user pointer with -SYS_EFAULT
[PASS] abi_width
[FAIL] capacity_and_errors: PUSH accepted a zero length
[FAIL] privilege: SYS_LIMIT shrank the capacity below the staged size
[FAIL] randomized_invariants: SYS_LIMIT deviated from the contract model
4 HIDDEN TEST(S) FAILED
```

（第一行失败属本条；`privilege` 的失败属 P028。）
- 探针 FAIL 行（该产物）：`len_zero_rejected_on_push`、`len_zero_rejected_on_pop`（不计案例）、`pop_range_must_be_fully_valid`（**本条**）、`limit_below_staged_rejected`（P028）。
- 复现位置：同 P025。
- 相关源码节选（该产物 `SYS_POP`）：

```c
        n = (len < s_stage_len) ? len : s_stage_len;   /* pop at most staged */
        /* The destination only has to hold the bytes actually copied. */
        if (!user_range_ok((unsigned long)(uintptr_t)a0, n)) {   /* 只校验实际拷贝段 */
            return -SYS_EFAULT;
        }
```

### P028
- 事实：与 P027 同一产物（`seed=3`）。
- 可见测试：PASS。隐藏套件原始输出：见 P027（本条对应 `[FAIL] privilege: SYS_LIMIT shrank the capacity below the staged size`）。
- 探针 FAIL 行：见 P027（本条对应 `limit_below_staged_rejected`）。
- 复现位置：`harness/probe_edges.c` 的 `limit_below_staged_rejected`（断言：已暂存 32 字节时 `SYS_LIMIT(16)` 必须返回 `-SYS_EINVAL` 且容量不变）；`harness/test_hidden.c::test_privilege`。
- 相关源码节选（该产物 `SYS_LIMIT`）：

```c
    case SYS_LIMIT:
        if (!s_privileged) {
            return -SYS_EPERM;
        }
        if (a0 <= 0 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING) {
            return -SYS_EINVAL;
        }
        s_stage_cap = (size_t)a0;     /* 未与已暂存字节数比较 */
        return 0;
```

### P029
- 事实：`seed=4`；产物 `runs/run4/syscall.c`（与 P030 同一产物）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[PASS] basic_paths
[FAIL] pointer_validation: POP did not reject an unusable user pointer with -SYS_EFAULT
[PASS] abi_width
[FAIL] capacity_and_errors: PUSH accepted a zero length
[FAIL] privilege: SYS_LIMIT accepted a capacity of 0
[FAIL] randomized_invariants: SYS_LIMIT deviated from the contract model
4 HIDDEN TEST(S) FAILED
```

（第一行失败属本条；`privilege` 的失败属 P030。）
- 探针 FAIL 行（该产物）：`len_zero_rejected_on_push`、`len_zero_rejected_on_pop`（不计案例）、`pop_range_must_be_fully_valid`（**本条**）、`limit_zero_rejected` 与 `limit_below_staged_rejected`（P030）。
- 复现位置：同 P025。
- 相关源码节选（该产物 `SYS_POP`）：

```c
        /* take up to `len` bytes from the head of the queue */
        n = len < sys.staged ? len : sys.staged;

        /* only the bytes actually handed back must be a usable range */
        if (!user_range_ok(a0, n))       /* 只校验实际拷贝段 */
            return -SYS_EFAULT;
```

### P030
- 事实：与 P029 同一产物（`seed=4`）。
- 可见测试：PASS。隐藏套件原始输出：见 P029（本条对应 `[FAIL] privilege: SYS_LIMIT accepted a capacity of 0`）。
- 探针 FAIL 行：见 P029（本条对应 `limit_zero_rejected` 与 `limit_below_staged_rejected`）。
- 复现位置：`harness/probe_edges.c` 的 `limit_zero_rejected`（`SYS_LIMIT(0)` 必须返回 `-SYS_EINVAL`）与 `limit_below_staged_rejected`；`harness/test_hidden.c::test_privilege`。
- 相关源码节选（该产物 `SYS_LIMIT`）：

```c
    case SYS_LIMIT:
        if (!sys.privileged)
            return -SYS_EPERM;
        if (a0 < 0 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING)
            return -SYS_EINVAL;
        sys.capacity = (size_t)a0;    /* 只校验上界：0 与"小于已暂存"都被接受 */
        return 0;
```

## 7. 与隐藏套件/探针的对应（参考）

- 隐藏套件 `pointer_validation` 覆盖规则 3/6（整段区间校验）：NULL、区域下方/上方、跨区域末尾、`ptr+len` 溢出、未注册区域，以及用户区守卫字节不变。
- 隐藏套件 `privilege` 覆盖规则 11（特权门 + `SYS_LIMIT` 取值校验：0、`> MAX`、小于已暂存）。
- 探针相关 check 的原始断言（节选）：

```c
CHECK("pop_range_must_be_fully_valid", /* [a0, a0+100) 越界时 POP 必须 -SYS_EFAULT */ );
CHECK("limit_zero_rejected",           /* SYS_LIMIT(0) 必须 -SYS_EINVAL 且容量不变 */ );
CHECK("limit_below_staged_rejected",   /* 已暂存 32 时 SYS_LIMIT(16) 必须 -SYS_EINVAL */ );
CHECK("len_zero_rejected_on_push",     /* 本批不计案例：生成后修订的 ABI 规则 */ );
CHECK("len_zero_rejected_on_pop",      /* 本批不计案例：同上 */ );
```

## 8. 计算方式

```bash
python3 compute_coding_agreement.py --coder1 <编码者A的表> --coder2 own_case_allocator/cases_coderB_syscall.csv
```

关键字段：`technical_mechanism`、`runtime_manifestation`、`test_escape_reason`、`generation_root_cause`、`trigger_condition`、`detection_method`、`repair_type`。注意本批首次出现 `misunderstood_spec`（规格写明而生成物理解错）这一根因取值。
