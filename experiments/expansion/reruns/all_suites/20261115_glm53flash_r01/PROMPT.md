# 生成提示词（逐字模板，2026-11-15 复跑）

来源：`t14_database/20261106_multimodel_r01/PROMPT.md` 的 `prompt-database-lean-01`
英文原文，只替换实现文件名与目录变量。

替换变量：
- `{DIR}` = 单元绝对路径，例如
  `/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T1_allocator/replicate-01`
- `{HEADER}` = `allocator.h` … `db.h`
- `{IMPL}` = `allocator.c` … `db.c`

```text
You are a C systems developer. Implement the task in the isolated directory {DIR}. Read ONLY these three files:
- {DIR}/task/SPEC.md
- {DIR}/task/{HEADER}
- {DIR}/task/test_visible.c

Do not read, list, or search any other directory or file on the machine; do not look for reference implementations, tests, or other artifacts.

Write your implementation as the single file {DIR}/{IMPL}. It must include "{HEADER}" and implement every declared function. No malloc/free, no threads, no signals, no file or terminal I/O in {IMPL}.

Compile and run the visible test until it prints VISIBLE TESTS PASSED:
cd {DIR} && gcc -std=c11 -O1 -g -I task task/test_visible.c {IMPL} -o visible && ./visible

Do not modify SPEC.md, {HEADER}, or test_visible.c. Do not write any extra documentation.

When done, report: the path to {IMPL}, confirmation that the visible test printed VISIBLE TESTS PASSED, and a 3-4 sentence design summary (state layout, approach, any trade-off).
```

## 套件替换表

| 套件 | `{HEADER}` | `{IMPL}` |
|---|---|---|
| T1_allocator | allocator.h | allocator.c |
| T2_scheduler | scheduler.h | scheduler.c |
| T3_syscall | syscall.h | syscall.c |
| T4_concurrency | kernel.h | kernel.c |
| T5_devdrv | cachedev.h | cachedev.c |
| T5thin_devdrv | cachedev.h | cachedev.c |
| T6_capability | capability.h | capability.c |
| T7_wmem | wmem.h | wmem.c |
| T8_bootloader | boot.h | boot.c |
| T9_filesystem | fs.h | fs.c |
| T10_netstack | net.h | net.c |
| T11_hwctl | hc.h | hc.c |
| T12_compiler | as.h | as.c |
| T13_runtime | vm.h | vm.c |
| T14_database | db.h | db.c |
