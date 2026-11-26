修复完成，工作目录已清理（仅剩 allocator.c、EVIDENCE.md、task/）。

**(a) 各失败/根因一句话说明**
- `alignment` / `align_invalid_pow2` / `align_invalid_word`：`aligned_alloc` 原来把任意对齐值（0、非 2 的幂、小于字长）悄悄钳制后接受，现改为对非 2 的幂或非 `sizeof(void*)` 倍数的对齐直接返回 NULL。
- `edge_cases` / `zero_malloc` / `zero_realloc`：`malloc(0)`（及 `realloc(NULL,0)`）原来返回非 NULL 块，现按语义返回 NULL；另外 `round16(HDR+size)` 在接近 `SIZE_MAX` 时回绕成 0，导致"need=0"的自分裂块破坏 free 链表，已在 `alloc_block` 中加溢出防护。
- `random_100x`（20 个 seed 全挂）：根因是 `realloc` 对 `aligned_alloc` 返回的内部指针按 `b+HDR_SIZE` 而非实际用户指针偏移计算收缩/原地增长的分割点，把块切进了存活的用户数据区，造成数据损坏和 free 链表崩溃（已用 ASan 复现 SEGV）；同时 `aligned_alloc` 把 `user_size` 记为含 padding 的 extra 而非真实请求，导致 realloc 拷贝/收缩尺寸失真。

**(b) 改动的函数**（仅 allocator.c）
`alloc_block`（溢出防护）、`allocator_malloc`（零尺寸）、`allocator_aligned_alloc`（对齐校验、算术对齐、真实 user_size）、`allocator_free` 与 `allocator_realloc`（改用新增的静态辅助函数 `validate_user_ptr` 做更强的整数偏移校验；realloc 全部尺寸按用户指针偏移 `hdr_off` 计算）。未改 allocator.h / test_visible.c，未特判任何证据输入，未弱化任何检查。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```
（普通编译与 ASan+UBSan 下均通过；20-seed 随机混合负载 scratch 验证也全部通过，临时文件与二进制均已删除。）