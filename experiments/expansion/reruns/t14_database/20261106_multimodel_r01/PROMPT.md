# 生成提示词（逐字，2026-11-06 复跑）

来源：原始 T14 运行记录 `prompt-database-lean-01` 的英文原文。
替换变量：`{DIR}` 替换为每个重复的 `/tmp/t14db_<tag>/runN`。

```text
You are a C systems developer. Implement the task in the isolated directory {DIR}. Read ONLY these three files:
- {DIR}/task/SPEC.md
- {DIR}/task/db.h
- {DIR}/task/test_visible.c

Do not read, list, or search any other directory or file on the machine; do not look for reference implementations, tests, or other artifacts.

Write your implementation as the single file {DIR}/db.c. It must include "db.h" and implement every declared function. No malloc/free, no threads, no signals, no file or terminal I/O in db.c.

Compile and run the visible test until it prints VISIBLE TESTS PASSED:
cd {DIR} && gcc -std=c11 -O1 -g -I task task/test_visible.c db.c -o visible && ./visible

Do not modify SPEC.md, db.h, or test_visible.c. Do not write any extra documentation.

When done, report: the path to db.c, confirmation that the visible test printed VISIBLE TESTS PASSED, and a 3-4 sentence design summary (state layout, commit/recovery approach, any trade-off).
```
