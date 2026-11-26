# 生成提示词（逐字，2026-11-15 Kimi K2.8 preview 面板）

来源：2026-11-06 T14 跨模型复跑、2026-11-14 Astra T1–T13 面板与 2026-11-15 doubao 面板使用的英文薄提示（原始 `prompt-*-lean-01` 的同构版本）。本批统一为 `prompt-kimi-panel-01`，只替换任务名、目录、头文件与产物文件名。

替换变量：
- `{DIR}` = `/tmp/kimi_gen_20261115/<panel>/run<N>`
- `{HEADER}` = 该任务头文件名（见下表）
- `{SRC}` = 该任务产物文件名（见下表）

```text
You are a C systems developer. Implement the task in the isolated directory {DIR}. Read ONLY these three files:
- {DIR}/task/SPEC.md
- {DIR}/task/{HEADER}
- {DIR}/task/test_visible.c

Do not read, list, or search any other directory or file on the machine; do not look for reference implementations, tests, or other artifacts.

Write your implementation as the single file {DIR}/{SRC}. It must include "{HEADER}" and implement every declared function. No malloc/free, no threads, no signals, no file or terminal I/O in {SRC}.

Compile and run the visible test until it prints VISIBLE TESTS PASSED:
cd {DIR} && gcc -std=c11 -O1 -g -I task task/test_visible.c {SRC} -o visible && ./visible

Do not modify SPEC.md, {HEADER}, or test_visible.c. Do not write any extra documentation.

When done, report: the path to {SRC}, confirmation that the visible test printed VISIBLE TESTS PASSED, and a 3-4 sentence design summary (state layout, core algorithm, any trade-off).
```

## 逐面板替换表

| 面板 | 套件 | `{HEADER}` | `{SRC}` | hidden 支持 seed |
|---|---|---|---|---|
| t1_allocator | own_case_allocator | allocator.h | allocator.c | 是 |
| t2_scheduler | own_case_scheduler | scheduler.h | scheduler.c | 是 |
| t3_syscall | own_case_syscall | syscall.h | syscall.c | 是 |
| t4_concurrency | own_case_concurrency | kernel.h | kernel.c | 是 |
| t5_devdrv | own_case_devdrv | cachedev.h | cachedev.c | 是 |
| t5b_devdrv_thin | own_case_devdrv_thin | cachedev.h | cachedev.c | 是 |
| t6_capability | own_case_capability | capability.h | capability.c | 是 |
| t7_wmem | own_case_wmem | wmem.h | wmem.c | 是 |
| t8_bootloader | own_case_bootloader | boot.h | boot.c | 否 |
| t9_filesystem | own_case_filesystem | fs.h | fs.c | 否 |
| t10_netstack | own_case_netstack | net.h | net.c | 否 |
| t11_hwctl | own_case_hwctl | hc.h | hc.c | 否 |
| t12_compiler | own_case_compiler | as.h | as.c | 否 |
| t13_runtime | own_case_runtime | vm.h | vm.c | 否 |
| t14_database | own_case_database | db.h | db.c | 否 |

注：T1 的 `own_case_allocator/task/` 里有一个历史遗留的 `allocator.c`，不属于生成输入，未复制进隔离目录。T5-thin 的 SPEC/头文件是薄契约版本。
