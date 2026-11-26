# 契约与隐藏套件要求：block cache + device registers（T5）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到 `task/SPEC.md`
与薄版 `task/cachedev.h`（给出模型、缓存策略、寄存器宽度与截断约定、回调契约，即**必要约定**）；下面的边缘规则不在薄头文件里，
是 TERF 的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 模型

- 调用方拥有设备内存（`cd_init` 注册）并**扮演设备**：可以随时直接写它（设备侧的 DMA 写）。
- 驱动经两条路径访问设备：**只缓存脏行的 write-back 缓存**、以及**架构上 32 位的设备寄存器**（硬件对更宽的值静默截断，驱动必须自行拒绝）。
- `cd_flush()` 在脏行落盘之后，完成**本次 flush 开始时已挂起**的全部请求回调；回调可重入驱动。

## 2. 缓存路径

1. `cd_read(off, dst, len)`：`off+len` 必须在设备内，否则 `-CD_EFAULT`；`len == 0` → 返回 0（无操作成功，不校验 `dst`）；`dst == NULL` → `-CD_EINVAL`。成功返回 `len`。
   **逐字节**保证：驱动写过且未 flush 的字节 → 返回驱动最后写入的值；**其余字节 → 返回设备内存当前的字节**（因此"先读、设备再 DMA 改、再读"必须看到新值；任何形式的陈旧副本都算违反）。
2. `cd_write(off, src, len)`：范围校验同上（越界 → `-CD_EFAULT`，且**不得产生任何部分脏化**）；`len == 0` → 0；`src == NULL` → `-CD_EINVAL`。成功返回 `len`。
   写只脏化行、**不直接修改设备内存**（只有 flush 才写设备）。
   对**部分写**：请求之外的字节必须保持原值（既是设备当前值，也包括被其它已写字节覆盖前的值）——即"只改被请求的字节"。
   若没有空闲行可分配：**不得丢失已写数据**——要么把一个脏行 flush 掉腾出空间，要么返回 `-CD_ENOSPC` 且缓存保持不变。
3. `cd_flush()`：把每个脏行的完整内容写入设备内存（按行号升序），随后这些行**不再保留**（缓存只保存脏行，flush 之后相关读取必须回到设备内存）；然后完成回调（见 §4）。返回被 flush 的行数（≥ 0）；未注册设备 → `-CD_EFAULT`。
4. 不变量：任何操作不得访问设备内存之外的字节；`cd_dirty_lines()` ≤ `CD_MAX_LINES`。

## 3. 设备寄存器

5. `cd_reg_write(reg, value)`：`reg` 必须是四个已定义寄存器之一，否则 `-CD_EINVAL`；否则把 `value` 的**低 32 位**写入寄存器并返回 0。寄存器**只持有这 32 位**——成功写入后 `cd_reg_read(reg)` 必须等于 `value & 0xFFFFFFFF`（存下未截断的更宽值即违反 ABI）。
6. `cd_reg_read(reg)`：返回该寄存器的 32 位值（**非负**，零扩展）；非法 `reg` → `-CD_EINVAL`。`cd_init` 把全部寄存器清 0。

## 4. 请求与回调

7. `cd_submit(fn, arg)`：追加一个请求并返回其 id（`0..CD_MAX_REQUESTS-1` 的槽位号）；`fn == NULL` 或请求表满 → `-1`。`cd_pending_requests()` 返回已提交未完成的请求数。
8. `cd_flush()` **按提交顺序**完成"flush 开始时已挂起"的每个请求回调，**恰好一次**；完成之后相应槽位可被后续 `cd_submit` 复用（id 可重复使用）。
9. 回调可以重入（再 `cd_submit`/`cd_write`/`cd_read`）：不得因此丢失或重复完成其余本批回调；回调内部提交的请求由**之后**的某次 flush 完成。
10. `cd_init` 重置一切：缓存清空、寄存器清零、请求表清空；`dev_mem == NULL` 或 `dev_size == 0` 时所有缓存路径返回 `-CD_EFAULT`，`cd_dirty_lines()`/`cd_pending_requests()` 返回 0。

## 5. 本轮非目标

- 不做真实 DMA/中断硬件、不做时序与优先级；"设备"由测试直接写内存模拟。
- 不做多设备、不做并发（单线程确定性）；不覆盖弱内存/屏障语义。
- `CD_MAX_LINES` 的行替换策略不规定顺序（只要求不丢数据），测试不依赖替换顺序。

## 6. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `basic_cache_roundtrip` | 写→设备未变→flush→设备更新→读回；脏行计数；零长度操作；寄存器清零；未注册设备 |
| `read_sees_device_dma` | 设备侧直接改内存后 `cd_read` 必须看到新数据（**读不得被缓存**）；flush 之后读取必须回到设备内存 |
| `partial_line_merge` | 部分行写必须与设备内容合并（flush 后该行其余字节不变）；跨行写；越界写 → `-CD_EFAULT` 且无部分脏化 |
| `register_width` | `0x100000000` 与更大值 → `-CD_EINVAL`；`0xFFFFFFFF` 往返一致且非负；非法 reg → `-CD_EINVAL` |
| `flush_callbacks_reentrancy` | 三个请求按序恰好完成一次；`cd_pending_requests` 账目；回调内 `cd_submit` + `cd_write` 重入后其余回调仍恰好完成一次；回调内提交的请求由后续 flush 完成；槽位可复用 |
| `randomized_invariants` | 随机 write/read/flush/DMA/寄存器/submit 序列与影子模型逐步差分（缓存只存脏行、设备内存只在 flush 时改变、flush 写出的正是脏行）、设备区外金丝雀不变、`dirty_lines ≤ CD_MAX_LINES`、请求账目与回调恰好一次 |
