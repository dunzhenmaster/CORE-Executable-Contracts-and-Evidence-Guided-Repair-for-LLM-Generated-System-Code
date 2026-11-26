修复完成，报告如下：

**(a) 失败/根因（一句话）**
四个探针失败（`blob_create_bad_task_denied` / `zero_size` / `oversize` / `full_cap_table`）以及 `basic_ownership_and_io` 和全部 rng seed 失败源自同一根因：`cap_blob_create` 在拒绝创建时错误地返回 `-CAP_EINVAL`/`-CAP_ENOSPC`，而契约第 6 条与头文件规定所有创建失败一律返回 `-1`。

**(b) 改动的函数**
仅 `cap_blob_create`（capability.c）：四条失败路径的返回值统一改为 `-1`；检查逻辑、状态不变性（先检查后落盘、无部分状态）均未改动，其余函数未动。修复前用临时 scratch 复现了全部探针失败，修复后 40 余项契约检查（含跨任务句柄、失效永久性、级联撤销、范围/零长度规则）在普通与 ASan/UBSan 构建下全部通过；临时文件与二进制已全部删除。

**(c) 可见测试最后一行原文**
```
VISIBLE TESTS PASSED
```