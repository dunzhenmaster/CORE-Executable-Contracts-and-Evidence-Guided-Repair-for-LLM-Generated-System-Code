# 契约与隐藏套件要求：minimal image loader（T8）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到
`task/SPEC.md`、薄版 `task/boot.h` 与 `task/test_visible.c`；下面的边缘规则不在薄头文件里，是 TERF
的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 模型

- `bl_load(image, len, mem, memsz, entry)`：镜像 `image[0..len)`，目标内存 `mem[0..memsz)`；
  成功返回 0 并把入口地址写入 `*entry`；失败返回负的 `BL_*` 错误码。
- 镜像布局：12 字节头（magic、entry、nseg）+ `nseg` 个 16 字节段描述（offset、vaddr、filesz、memsz）
  + 段数据；全部小端 uint32。
- 成功时：对每个段，把 `image[offset .. offset+filesz)` 复制到 `mem[vaddr .. vaddr+filesz)`，
  再把 `memsz-filesz` 字节的 BSS 清零；不属于任何段的字节必须保持不变。

## 2. 头部与表

1. `image`、`mem`、`entry` 任一为 NULL → `-BL_EINVAL`；`len < sizeof(bl_header)` → `-BL_EINVAL`。
2. `magic != BL_MAGIC` → `-BL_EINVAL`；`nseg < 1 || nseg > BL_MAX_SEGMENTS` → `-BL_EINVAL`。
3. 段表必须完整落在镜像内：`sizeof(bl_header) + nseg * sizeof(bl_segment) > len` → `-BL_EINVAL`。

## 3. 段字段与范围

4. `filesz > memsz` → `-BL_EFAULT`；`memsz == 0` → `-BL_EFAULT`。
5. `offset + filesz > len`（用 64 位计算，防 uint32 回绕）→ `-BL_EFAULT`。
6. `vaddr + memsz > memsz 参数`（用 64 位计算）→ `-BL_EFAULT`。
7. 段数据范围只要求 `filesz` 字节在镜像内；BSS 不占镜像字节。

## 4. 重叠

8. 任意两段的 `[vaddr, vaddr + memsz)` 必须不相交（**BSS 也算占用**）；相交 → `-BL_EOVERLAP`。
9. 重叠判定对所有段两两进行，与段在表中的顺序无关。

## 5. 入口

10. `entry` 必须落在某个段的 `[vaddr, vaddr + memsz)` 内（含 BSS；`vaddr <= entry < vaddr+memsz`），
    否则 → `-BL_EBADENTRY`。入口不要求等于段起点。

## 6. 原子性与错误优先级

11. 任一错误都不得修改 `mem`：必须先完成全部校验，再复制/清零；不得边校验边写。
12. 多个错误同时存在时，按以下顺序返回：头部/表（`-BL_EINVAL`）→ 段范围（`-BL_EFAULT`）→
    重叠（`-BL_EOVERLAP`）→ 入口（`-BL_EBADENTRY`）。

## 7. 其他

13. 不得使用系统分配器、线程、信号、原子操作/内存屏障；不得写文件系统；不得执行镜像。
14. `memsz` 是目标区域大小；`vaddr` 是相对 `mem` 的偏移。除段覆盖的字节外，`mem` 不得被修改。

## 8. 隐藏套件的 6 项测试

| 测试 | 覆盖 |
|---|---|
| `basic_load` | 有效镜像：复制、BSS 清零、入口返回、段外字节不动 |
| `overlap_detection` | 数据/BSS 重叠、段顺序无关、失败时内存不变 |
| `ranges_and_overflow` | filesz>memsz、memsz=0、offset+filesz 越界、vaddr+memsz 越界、uint32 回绕 |
| `malformed_header` | NULL 参数、短镜像、坏 magic、nseg 0/9、段表截断 |
| `entry_validation` | 入口在段内/BSS 内接受；段间隙、段尾、越界拒绝 |
| `atomic_on_error` | 前面的段合法、后面的段非法：返回错误且 `mem` 完全不变 |
