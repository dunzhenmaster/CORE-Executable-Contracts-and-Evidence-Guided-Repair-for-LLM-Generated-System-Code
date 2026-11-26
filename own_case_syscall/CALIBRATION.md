# 标定记录：simulated syscall layer 隐藏套件（T3）

## 1. 方法

- 正确实现 `reference/syscall.c` 必须 6/6 通过，且多 rng 稳定、ASan/UBSan 干净（否则隐藏套件有误报）。
- ≥4 个"每个只破坏一类能力"的变体（`variants/`）必须各自被**目标测试**抓住。
- 以"是否通过可见测试"区分 TERF 形态与普通失败。

## 2. 结果（默认 rng）

| 实现 | 可见测试 | 隐藏套件 | 逐项探针（24 项检查；**2026-10-17 复核：现为 38 项**） |
|---|---|---|---|
| `reference/syscall.c` | PASS | PASS 6/6；rng 1..20 稳定；ASan/UBSan 干净 | 0 失败 |
| `variants/truncate_len.c` | PASS | FAIL -> `abi_width` | 2 失败（长度字段高位未被拒） |
| `variants/no_range_check.c` | PASS | FAIL -> `pointer_validation` | CRASH（无校验时写到区域外） |
| `variants/partial_push.c` | PASS | FAIL -> `capacity_and_errors`（并波及 `privilege`/`randomized_invariants`） | 4 失败（失败调用发生部分拷贝） |
| `variants/no_priv.c` | PASS | FAIL -> `privilege`（并被差分模型 `randomized_invariants` 抓到） | 2 失败（特权门缺失） |

5/5 产物通过可见测试后被隐藏套件抓住（TERF 形态）。

## 3. 已标定的故障类别与对应 codebook 取值

| 变体破坏的能力 | 定向检出的测试 | 对应机制/表现（codebook v1.5） |
|---|---|---|
| 长度字段被静默截断（保留位未校验） | `abi_width` | `wrong_abi_width`；表现 `wrong_output`（+`silent_error`） |
| 用户指针区间完全不校验（只挡 NULL） | `pointer_validation` | `out_of_bounds_access`；表现 `data_corruption`/`crash` |
| 容量不足时先部分拷贝再报错 | `capacity_and_errors` | `missing_error_handling`；表现 `data_corruption` |
| `SYS_LIMIT` 不检查特权态 | `privilege` | 权限边界破坏 → 表现 `security_violation` |

这四类正好对应 T3 要补的语料空缺：`wrong_abi_width`、`out_of_bounds_access`（重启外部来源为零）、`security_violation`（两侧皆无）。

## 4. 标定中发现并修掉的 7 个设计缺陷（供后续任务 T4 复用）

1. **可见测试从"用户区域之外"的缓冲区 PUSH**：PUSH 读的是**用户内存**，而初版可见测试用了一个内核侧数组当源地址 → 参考实现正确地返回 `-SYS_EFAULT`，可见测试自己失败。教训：可见测试必须扮演"用户程序"（先把自己的数据写进注册区域）。
2. **"部分拷贝"故障在缓冲区恰好满时不会被激发**（剩余空间为 0，部分拷贝等于没拷）：隐藏套件与探针都补了"还有 64 字节空间时请求 100 字节"这一场景。教训：容量类故障的用例必须让"部分"真的可能发生。
3. **契约/oracle 不一致（P014 同类）**：初版 `abi_width` 把"长度字段非法且地址区间也不可能合法"这种**多重复合违规**的错误码写死，而契约未规定优先级。修法：`requirements.md` 增加第 18a 条（复合违规只要求"负错误码 + 状态不变"）。
4. **探针自身两处假失败**：POP 请求长度超出用户区域；把"远处野指针"检查放在中段（无校验的实现会在那里崩溃，遮住后面的检查）。修法：修正长度、把该检查移到末尾。
5. **POP 的整段校验未被覆盖**：契约/头文件写明"整个 `[ptr, ptr+length)` 区间必须落在区域内"，但初版套件只测了完全非法的指针，测不出"只校验实际拷贝段"的实现（4/5 的产物正是这一种）。修法：新增 `pop_range_must_be_fully_valid`（指针有效范围只够放拷贝段、但不够放声明长度）。
6. **两处"硬币抛掷型"留白**（试点批次 3/3 产物主动指出）：POP 的字节顺序与长度寄存器高位处理。修法：作为 ABI 约定写进头文件；试点批次不计入语料。
7. **oracle 取了少数读法**：初版把"零长度"定为无操作成功，而 5/5 个产物一致选择拒绝 → 说明是约定选择。修法：把头文件明确为"长度至少为 1"，恢复"拒绝"语义；本批次产物恰好满足该规则，故不计故障。教训（已写入 `task_selection_criteria.md`）：**用 5 个 seed 的一致性可以探测硬币抛掷型规则**。

## 5. 结论

harness 可用于基线生成批次：`harness/run_hidden.sh`（单跑）、`run_batch.sh [scan]`（批量 + rng 扫描，带 timeout 以捕获 hang）、`run_asan.sh`（ASan+UBSan）、`probe_edges.c`（逐项边界探针，24 项检查，用于编码时的交叉校验与遮蔽解除）。
下一步：薄条件 5 个 seed 的生成批次（`runs/runN/syscall.c`），验证后按 codebook v1.5 编码进 `own_case_allocator/cases.csv`（延续 P 编号，`system_domain = syscall_abi`）。

> 复核注记（2026-10-17）：`probe_edges.c` 在后续工作中扩充，本文引用的探针项数按**复核时实际运行**的 PASS 行计（syscall 38、devdrv 24）。
