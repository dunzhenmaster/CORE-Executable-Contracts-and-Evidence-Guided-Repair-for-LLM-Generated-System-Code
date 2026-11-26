# 契约与隐藏套件要求：tiny two-pass assembler（T12）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到
`task/SPEC.md`、薄版 `task/as.h` 与 `task/test_visible.c`；下面的边缘规则不在薄头文件里，是 TERF
的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 输入与行处理

1. `src`/`out`/`out_len` 为 NULL → `-AS_EINVAL`；`strlen(src) > AS_MAX_SOURCE` → `-AS_EBIG`。
2. 行以 `\n` 分隔；行尾 `\r` 忽略；首尾空格/制表符忽略；`;` 到行尾是注释；空行忽略。
3. 单行超过 159 字符 → `-AS_EINVAL`（实现可用固定缓冲）。

## 2. 标签

4. 标签行是 `name:`，冒号后只能有空白/注释；名字 `[A-Za-z_][A-Za-z0-9_]*`，长度 1..15。
5. 标签必须唯一；重复 → `-AS_EDUPLABEL`（行号指向重复行）。
6. 标签最多 16 个；第 17 个 → `-AS_ENOSPC`。
7. 标签指向**下一条指令**的 pc；允许出现在文件末尾（指向 `instruction_count`）。

## 3. 指令与操作数

8. mnemonic 必须是小写 `li/add/sub/and/or/ld/st/beqz/jmp/halt`；否则 `-AS_EINVAL`。
9. 寄存器必须严格是 `r0`..`r7`；`r8`/`r9` → `-AS_EBADREG`；其他形式 → `-AS_EINVAL`。
10. `li`/`ld`/`st` 的 imm 是十进制 `0..255`；`>255` → `-AS_ERANGE`；负数/非数字 → `-AS_EINVAL`。
11. 操作数用逗号分隔；数量必须精确匹配（`halt` 0 个，`jmp` 1 个，`beqz` 2 个，其余 2 个）；
    缺少/多余/空操作数 → `-AS_EINVAL`。
12. `beqz`/`jmp` 的操作数是标签名；未定义 → `-AS_EUNDEF`（行号指向该指令）。

## 4. 编码与分支

13. 每条指令 4 字节：`[opcode, rd, rs, imm]`；opcode 见 SPEC；未用字段为 0。
14. 分支 imm = `target_pc - (pc + 1)`，signed 8-bit；越界 → `-AS_ERANGE`。
15. 前向/后向引用都必须解析；标签在末尾也合法；`jmp self` 的 offset 是 -1（0xFF）。

## 5. 输出、原子性与错误

16. 指令最多 64 条；第 65 条 → `-AS_ENOSPC`。
17. `cap < 4 * instruction_count` → `-AS_ENOSPC`；失败时 `*out_len` 必须保持 0，`out` 不得被依赖。
18. 成功：写 `4 * n` 字节，`*out_len = 4 * n`，返回 0。
19. 错误时返回负的 `AS_E*`，若 `err != NULL` 填 `err->line`（1-based；全局错误为 0）与 `err->code`
    （正的 AS_E*）；`err == NULL` 也必须正常返回错误码。
20. 错误优先级：参数/源长度 → 行处理 → 标签/指令语法 → 操作数 → 未定义标签/分支范围 → 输出容量。
21. 不得使用系统分配器、线程、信号、原子操作/内存屏障；不得写宿主文件系统。

## 6. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `basic_encoding` | 注释/空行、前向/后向分支、标签在末尾、精确字节 |
| `label_errors` | 重复/非法/带尾随内容的标签、17 个标签、未定义引用 |
| `operand_errors` | r8/rX、imm 256/负数、缺/多操作数、halt 带操作数、大写 mnemonic |
| `branch_and_pc` | jmp self=-1、beqz 前向、末尾标签、行号 |
| `capacity_atomic` | cap 太小、65 条指令、源 >1024、失败时 out_len=0 |
| `error_metadata` | 行号 1-based、err NULL、out/out_len NULL、错误码 |
