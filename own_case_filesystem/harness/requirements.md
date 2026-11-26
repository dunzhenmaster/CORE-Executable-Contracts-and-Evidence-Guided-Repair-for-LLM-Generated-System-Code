# 契约与隐藏套件要求：tiny in-memory file system（T9）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到
`task/SPEC.md`、薄版 `task/fs.h` 与 `task/test_visible.c`；下面的边缘规则不在薄头文件里，是 TERF
的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 模型

- 全部文件系统状态存放在调用者提供的、大小为 `FS_IMAGE_SIZE` 的 image 里；`fs_format` 创建空文件系统
  （只有根目录 `/`），`fs_mount` 让 image 可用。
- 路径是绝对路径：`/`、`/name`、`/dir/sub/name`；最多 `FS_MAX_DEPTH` 个组件（含根，即最多 3 个名字）。
- 组件长度 1..`FS_MAX_NAME`，字符限 `[A-Za-z0-9_-]`；没有 `.`、`..`、空组件或尾随 `/`。
- 文件大小 0..`FS_MAX_FILE_BYTES`；每覆盖一个 `FS_BLOCK_SIZE` 就占一个数据块。目录占一个 inode、
  不占数据块，`stat` 报 size 0。
- 没有 rename、硬链接、符号链接、权限、时间戳。

## 2. 初始化与挂载

1. `fs_image_size()` 返回 `FS_IMAGE_SIZE`。
2. `fs_format(NULL, ...)`、`fs_format(image, len != FS_IMAGE_SIZE)` → `-FS_EINVAL`；否则清空 image、
   建立根目录、所有块空闲，返回 0。
3. `fs_mount(NULL, ...)`、长度不符、magic 不对 → `-FS_EINVAL`。
4. `fs_mount` / `fs_unmount` 在存在任何打开句柄时 → `-FS_EBUSY`，状态不变。
5. 除 `fs_format` 外，所有调用在 image 未格式化（magic 不对）或 NULL 时 → `-FS_EINVAL`。

## 3. 路径与错误码

| 情况 | 返回 |
|---|---|
| `path == NULL`、空串、不以 `/` 开头 | `-FS_EINVAL` |
| 尾随 `/`（`"/"` 除外）、空组件（`"//"`、`"/a//b"`） | `-FS_EINVAL` |
| 组件为空、超过 `FS_MAX_NAME`、含 `[A-Za-z0-9_-]` 之外的字符（含 `.`） | `-FS_EINVAL` |
| 名字组件数超过 `FS_MAX_DEPTH-1`（3） | `-FS_EINVAL` |
| 中间组件不存在 | `-FS_ENOENT` |
| 中间组件是文件 | `-FS_ENOTDIR` |
| 最终组件不存在（open/unlink/rmdir/stat） | `-FS_ENOENT` |
| `mkdir`/`create` 的最终名已存在（包括 `"/"`） | `-FS_EEXIST` |
| `fs_open` 最终是目录 | `-FS_EISDIR` |
| `fs_unlink` 最终是目录 | `-FS_EISDIR` |
| `fs_rmdir` 最终是文件 | `-FS_ENOTDIR` |
| `fs_rmdir` 非空目录 | `-FS_ENOTEMPTY` |
| `fs_rmdir("/")` | 根目录不可删除；任何负错误码都可接受（只判定拒绝与状态不变） |
| `fs_unlink("/")` | `-FS_EISDIR` |
| 父目录目录项已满（6） | `-FS_ENOSPC` |
| 没有空闲 inode（16 个 inode，含根） | `-FS_ENOSPC` |
| 打开句柄表已满（8） | `-FS_EMFILE` |
| 无效或已关闭的句柄 | `-FS_EBADF` |
| 文件会超过 `FS_MAX_FILE_BYTES` | `-FS_EFBIG` |
| 数据块不足 | `-FS_ENOSPC` |
| `len > 0` 且 `buf == NULL` | `-FS_EINVAL` |

## 4. 句柄

6. `fs_open` 只接受文件；返回非负句柄。句柄值在 `fs_close` 之后失效，实现可以复用该整数，
   调用者不得再使用已关闭的句柄。
7. `fs_close` 对无效/已关闭句柄 → `-FS_EBADF`；`fs_read`/`fs_write`/`fs_truncate` 先检查句柄，
   再检查参数（NULL buf、范围）。
8. `fs_unlink` 一个被打开的文件：名字立即消失（`fs_stat`/`fs_open` → `-FS_ENOENT`），inode 和它的
   块保留到最后一个句柄 close；期间通过旧句柄读写的数据与大小独立于之后用同名 `fs_create` 出来的
   新文件（新文件必须使用不同的 inode）。最后一个 close 释放 inode 与块。
9. 没有被打开的文件 `fs_unlink` 时立即释放 inode 与块。
10. 目录不能被打开；`fs_rmdir` 只删除空目录。

## 5. 数据

11. `fs_read`：`len == 0` → 0（不检查 buf）；`len > 0` 且 `buf == NULL` → `-FS_EINVAL`；
    `off >= size` → 0；否则返回 `min(len, size - off)` 个字节，不报错。
12. `fs_write`：`len == 0` → 0（不检查 buf 与 off，不改变文件大小）；`buf == NULL` → `-FS_EINVAL`；
    `off + len > FS_MAX_FILE_BYTES` → `-FS_EFBIG`；块不足 → `-FS_ENOSPC`；否则写入全部 len 字节、
    必要时扩展文件，成功返回 len。
13. 写入超过旧 EOF 时，`[旧 size, off)` 的间隙读为 0；`off > size` 的写入不会改变 `[0, size)` 的内容。
14. `fs_truncate`：`size > FS_MAX_FILE_BYTES` → `-FS_EFBIG`；扩展需要块，不足 → `-FS_ENOSPC`；
    扩展部分读为 0；缩短释放新大小不再覆盖的整块；size 不变时成功且不改内容。
15. 目录的 `stat.size` 为 0；文件 `stat.size` 为当前字节数。

## 6. 记账

16. `fs_free_blocks` 返回空闲数据块数；format 后等于 `FS_MAX_BLOCKS`。
17. 文件占 `ceil(size / FS_BLOCK_SIZE)` 个块；目录与元数据不占数据块。
18. unlink 打开中的文件不改变空闲块数；最后一个 close 才释放。
19. 任何失败的调用都不改变名字空间、大小、内容、空闲块数与句柄表（原子性）。

## 7. 错误优先级

20. 路径/参数错误先于资源错误；`EEXIST` 先于 `ENOSPC`；`EFBIG` 先于 `ENOSPC`；
    `EBADF` 先于参数检查；`buf == NULL`（len > 0）先于 `EFBIG`。
21. `unlink`/`rmdir`：路径解析错误 → `ENOENT` → 类型错误（`EISDIR`/`ENOTDIR`）→ `ENOTEMPTY`。

## 8. 持久化与隔离

22. 所有逻辑状态都在 image 字节里。一个没有打开句柄的 image 拷贝到另一个缓冲区后 `fs_mount`，
    目录树、文件内容、大小、空闲块数必须完全一致。
23. 两个独立的 image 互不干扰（不能把状态放在进程级静态变量里）。
24. 句柄是会话状态，不跨 mount；拷贝 image 后旧的句柄值无效。
25. 文件系统调用不得写 image 之外的内存。

## 9. rename（T9b 扩展）

26. `fs_rename(image, oldpath, newpath)`：两个路径都必须是绝对路径；old 与 new 的父目录都必须
    存在且是目录；old 必须存在；new 可以不存在，或存在且是文件/空目录。
27. 错误码：路径语法/根 → `-FS_EINVAL`；old 缺失或 new 父缺失 → `-FS_ENOENT`；非最终组件是文件
    → `-FS_ENOTDIR`；old 文件、new 目录 → `-FS_EISDIR`；old 目录、new 文件 → `-FS_ENOTDIR`；
    old 目录、new 非空目录 → `-FS_ENOTEMPTY`；new 父目录满、new 不存在、且 old 父 != new 父
    → `-FS_ENOSPC`。
28. 同路径（同父、同名）→ 0，no-op（不改变任何状态）。
29. 目录移入自身子树（new 路径严格位于 old 目录之下，包括 new 的父是 old 或其后代）→
    `-FS_EINVAL`，状态不变。old 目录 rename 到自身 → 0（规则 28）。
30. 替换已有文件：目标名字立即消失；若目标被打开，目标 inode 与它的块保留到最后一个 close；
    new 名字指向 source inode；source 的已有句柄不受影响。替换已有空目录：目标目录 inode 释放。
31. 成功：old 名字消失、new 名字存在；source inode 的类型/大小/内容/块不变；块计数只随被替换
    目标的释放变化。目录源移动时，其子树随之移动。
32. 原子性：任何错误不得改变命名空间、inode、块或句柄；所有校验必须在修改之前完成。
33. 错误优先级：路径/根（EINVAL）→ old 存在与父目录（ENOENT/ENOTDIR）→ new 父
    （ENOENT/ENOTDIR）→ 同路径 no-op → 子树（EINVAL）→ 类型/ENOTEMPTY（EISDIR/ENOTDIR/
    ENOTEMPTY）→ 容量（ENOSPC）。
34. 两个路径必须属于同一个 image；不允许跨 image/跨 mount 的重命名。

## 10. 隐藏套件的 10 项测试

| 测试 | 覆盖 |
|---|---|
| `basic_namespace` | format/mount、根目录、mkdir/create、读写、stat、unlink/rmdir、块计数 |
| `path_and_error_codes` | 路径语法、深度/长度限制、全部错误码映射、错误优先级 |
| `unlink_while_open` | 名字先消失、旧句柄独立存活、同名新文件不复用 inode、最后 close 释放 |
| `handle_lifecycle` | 8 个句柄上限、EMFILE、关闭后 EBADF、目录不能打开、mount/unmount 的 EBUSY |
| `data_semantics` | 空洞补零、EOF 部分读、稀疏写、truncate 扩展/收缩、EFBIG 与零长度边界 |
| `accounting_and_atomicity` | 精确块记账、ENOSPC 原子性、inode/目录项上限、失败不留痕 |
| `persistence_and_isolation` | 拷贝后 remount、canary（image 外不写）、两个 image 隔离、句柄不跨 mount |
| `rename_open_identity` | 替换打开的目标：旧句柄仍读旧内容；new 名字指向 source；最后 close 释放目标块 |
| `rename_directories` | 子树 EINVAL、非空目标 ENOTEMPTY、空目标替换、跨目录、类型错误、同路径 no-op、根/缺失 |
| `rename_atomicity_capacity` | 目标父满 ENOSPC 源不变；满目录内替换/同目录改名不受容量影响；失败原子性 |
