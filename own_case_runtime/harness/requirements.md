# 契约与隐藏套件要求：tiny bytecode VM（T13）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到
`task/SPEC.md`、薄版 `task/vm.h` 与 `task/test_visible.c`；下面的边缘规则不在薄头文件里，是 TERF
的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 参数与初始化

1. `res == NULL` → `-VM_EINVAL`；`code == NULL`、`len == 0`、`len % 4 != 0` → `-VM_EINVAL`；
   `mem == NULL && mem_len != 0` → `-VM_EINVAL`。
2. 寄存器初始为 0；`steps` 从 0 开始；`res` 在返回前总是被填写（参数错误时 code=VM_EINVAL）。
3. 栈/堆/线程都不存在；状态是调用局部的。

## 2. 取指与指令

4. 循环顶部先检查步数预算：`steps >= max_steps` → `-VM_ESTEP`（pc 指向下一条未执行指令，
   steps 为已执行数）；`max_steps == 0` 立即 ESTEP（pc=0, steps=0）。
5. 取指要求 `pc + 4 <= len`，否则 `-VM_EFAULT`（pc 指向取指失败的指令，steps 未增加）。
6. opcode 必须是 1..10，否则 `-VM_EBADOP`（steps 加 1）。
7. 使用到的寄存器字段必须 <= 7；`li/ld/st` 检查 rd，`add/sub/and/or` 检查 rd 和 rs，
   `beqz` 检查 rd；**未使用的字段忽略**（例如 `li` 的 rs 可以是 8）。越界 → `-VM_EBADREG`。
8. `li` 写入 imm8 的零扩展值；`add/sub/and/or` 以 2^32 回绕；`ld` 读 1 字节零扩展；
   `st` 写寄存器低 8 位。
9. `ld/st` 的地址是 imm8，必须 `< mem_len`，否则 `-VM_EFAULT`；mem 为 NULL 且 mem_len=0 时
   ld/st 一律 EFAULT。
10. `beqz` 仅在 rd==0 时跳转；`jmp` 无条件跳转。目标 = `pc + 4 + (int8)imm * 4`，必须满足
    `0 <= target <= len-4` 且 4 对齐，否则 `-VM_EFAULT`（不跳转的 beqz 不检查目标）。
11. 普通指令执行后 pc += 4；`halt` 成功返回 0，pc 指向 halt 之后，steps **包含** halt。
12. trap 时：`res->code` 为正的 VM_E*，`res->pc` 指向出错的指令，`res->steps` 包含出错的指令，
    `res->regs` 是 trap 时刻的快照；trap 之前已产生的寄存器/内存副作用保留。

## 3. 错误优先级

13. 参数 → 步数预算 → 取指 → opcode → 寄存器 → 内存/分支目标。
14. 不得使用系统分配器、线程、信号、原子操作/内存屏障；不得写宿主文件系统。

## 4. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `arithmetic_and_halt` | li/add/sub/and/or 回绕、寄存器快照、steps 含 halt、pc |
| `memory_and_bounds` | st/ld、mem_len 边界、NULL mem、trap 前副作用保留 |
| `control_flow` | jmp 前向、循环、beqz 取/不取、目标越界/负、跳到末尾 halt |
| `bad_code` | 空/非 4 倍数/NULL code、坏 opcode、rd/rs 越界、未用字段忽略 |
| `step_budget` | max=0、恰好 halt、少一步 ESTEP、无限循环 ESTEP |
| `result_metadata` | res NULL、trap 的 code/pc/steps/regs、参数错误填写 |
