# T9 file_system：标定与约定审计

日期：2026-10-31。任务：tiny in-memory file system（`fs.h`），域 `file_system`。

## 1. 参考实现

- `reference/fs.c`（395 行）：image 内固定布局（16 inode、64 个 64B 数据块、8 个句柄槽），
  路径解析 → 逐组件查找；所有失败路径先校验后修改；块分配先数空闲再落盘。
- 标定：可见测试 PASS；隐藏 **7/7**；逐项探针 **199/199**；ASan/UBSan clean。

## 2. 单点破坏变体

7 个变体全部由 `variants/make_variants.py` 从参考实现做最小替换生成；全部通过可见测试
（TERF 形态），并各自被**目标隐藏测试**抓住。

| 变体 | 破坏的规则 | 可见 | 隐藏失败 | 探针失败 |
|---|---|---|---|---|
| `free_on_unlink` | unlink 时就释放 inode/块，不等最后一个 close | PASS | `unlink_while_open` | 5 |
| `reuse_unlinked_inode` | 复用仍被打开句柄引用的 unlinked inode（身份别名） | PASS | `unlink_while_open` | 3 |
| `no_gap_zero` | 写洞与 truncate 扩展不补零，暴露块内旧数据 | PASS | `data_semantics` | 1 |
| `leak_truncate` | truncate 收缩只丢块号、不还块 | PASS | `data_semantics`、`accounting_and_atomicity` | 9 |
| `partial_enospc` | ENOSPC 前已占块，失败调用留下记账变化 | PASS | `accounting_and_atomicity` | 1 |
| `unlink_dir_einval` | unlink 目录返回 EINVAL 而非 EISDIR | PASS | `path_and_error_codes` | 1 |
| `mount_ignores_handles` | mount 不拒绝仍打开句柄的 image | PASS | `handle_lifecycle`、`persistence_and_isolation` | 1 |

探针覆盖在本轮补过一处：初版探针没有 unlink-while-open 的身份检查，导致
`free_on_unlink` / `reuse_unlinked_inode` 两个变体探针 0 失败；补了 18 项检查后，
所有变体都能被探针独立定位（不再依赖隐藏套件的失败名字）。

## 3. 已标定的故障类别

- 身份在 unlink + 同名重建下的稳定性（旧句柄必须继续指向旧 inode）
- 块生命周期：最后一个 close 才释放；truncate 收缩释放整块
- 失败原子性：ENOSPC / 上限 / 类型错误不改状态
- 洞与扩展补零（读出旧块残留数据）
- 错误码映射（目录 vs 文件、根目录、容量 vs 语法）
- 会话语义：句柄不跨 mount；mount/unmount 的 EBUSY

## 4. 可观测性边界（选型第 10 条）

**可观测**：名字空间、内容、大小、空闲块、句柄生命周期、错误码、image 字节的持久化/隔离。

**不可观测（本任务刻意不建模）**：真实并发（`race`）、崩溃中的撕裂写（`power_failure`）、
时间相关的 `nondeterministic_behavior`、缓存一致性（`stale_cache`）。模型是单个确定性 image，
所有故障都能用固定调用序列复现；`run_batch.sh 20` 的 seed 扫描应与默认完全一致。

## 5. 生成前约定审计（选型第 11/13 条）

逐 API 枚举输入类别与返回值语义；下表是生成前钉死的口径，`harness/requirements.md` 与隐藏套件
逐条对应。**薄头文件只给错误码的含义与核心不变量；精确的 case→code 映射与优先级留在契约里**——
这是 T8 验证过的 TERF 来源，但每个映射都能从头文件的错误码说明与"文件/目录"概念边界推出。

| API | 输入类别 | 钉死的返回值 |
|---|---|---|
| `fs_format/mount` | NULL、len≠SIZE、坏 magic、有打开句柄 | EINVAL / EINVAL / EINVAL / (mount) EBUSY |
| `fs_unmount` | NULL、坏 magic、有打开句柄 | EINVAL / EINVAL / EBUSY |
| `fs_mkdir/create` | 路径语法错、中间缺失、中间是文件、最终已存在、目录项满、inode 满 | EINVAL / ENOENT / ENOTDIR / EEXIST / ENOSPC / ENOSPC |
| `fs_unlink` | 缺失、最终是目录、根、路径错 | ENOENT / EISDIR / EISDIR / EINVAL |
| `fs_rmdir` | 缺失、最终是文件、非空、根 | ENOENT / ENOTDIR / ENOTEMPTY / EINVAL |
| `fs_open` | 缺失、目录、句柄满、路径错 | ENOENT / EISDIR / EMFILE / EINVAL |
| `fs_close` | 负数、≥FS_MAX_OPEN、已关闭 | EBADF |
| `fs_read` | 坏句柄、NULL buf(len>0)、off≥size、len=0 | EBADF / EINVAL / 0 / 0 |
| `fs_write` | 坏句柄、NULL buf、off+len>max、块不足、len=0 | EBADF / EINVAL / EFBIG / ENOSPC / 0（off≤max） |
| `fs_truncate` | 坏句柄、size>max、块不足 | EBADF / EFBIG / ENOSPC |
| `fs_stat` | NULL st、坏路径 | EINVAL / 路径错误 |
| `fs_free_blocks` | NULL/坏 image | EINVAL |

**审计中修掉的歧义（生成前）**：

1. 目录 `stat.size`：钉死为 0（否则"目录大小"是硬币）。
2. `rmdir("/")` 与 `unlink("/")`：根是目录，`unlink` 按类型返回 EISDIR；`rmdir` 只要求"拒绝且状态不变"。
   （初版钉死 EINVAL，生成后发现 EINVAL / ENOTEMPTY / EBUSY 都是合理读法，改为任何负错误码都接受，
   不作为故障判定。）
3. 深度上限：`FS_MAX_DEPTH` 含根，超过按**语法错误** EINVAL（不是 ENOSPC）。
4. 零长度写：`len == 0` 一律返回 0，不检查 `buf` 与 `off`，不改变大小（与头文件"零长度调用返回 0"
   一致；初版对 `off > FS_MAX_FILE_BYTES` 返回 EFBIG 是自相矛盾的硬币，已删除）。
5. 读越界：`off ≥ size` 返回 0，不报 EINVAL/ENOENT。
6. `EFBIG` 先于 `ENOSPC`；`EEXIST` 先于 `ENOSPC`；`EBADF` 先于参数检查。
7. 句柄值空间不设上界：生成式句柄可以 ≥ `FS_MAX_OPEN`（本轮 5 个产物里有 3 个如此）。测试只对
   **从未发出**的值（12345）断言 EBADF，且不把 `FS_MAX_OPEN` 当作非法值——那可能是合法句柄。
8. mount/unmount 的 EBUSY 对两个方向都钉死；句柄是会话状态。
9. 测试顺序：`handle_lifecycle` 会把句柄表填满来验证 EBUSY，结束前必须把句柄全部关闭，
   否则下一个测试的 `format + mount` 会在静态句柄表的实现上误报 EBUSY（这是测试自身的污染，
   不是产物缺陷；初版曾因此让 3/5 产物在后续测试里假失败）。

**故意留在契约里、不进薄头文件的规则**（TERF 来源，均能由头文件的"文件/目录/句柄"语义推出）：
精确的 case→code 映射；unlink 打开文件时 inode/块的保留；同名重建必须用不同 inode；
ENOSPC 的原子性；truncate 收缩的整块释放；image 拷贝后的持久化与两个 image 的隔离。

## 6. 生成批次

5 个独立基线生成（薄 prompt：SPEC + fs.h + test_visible.c），模型 deepseek-flash；
产物在 `runs/run1-5/`，逐产物复验 visible + hidden（默认 + seed 1..20）+ 探针 + ASan。

**结果：5/5 干净，0 条 TERF。** 复验矩阵 `runs/verify_matrix.txt`；负面结果分析、
测试侧口径缺陷与 T9b 设计建议见 `run_log.md`。

## T9b rename 扩展（2026-10-31）

- 参考实现：visible PASS、hidden 10/10、探针 225/225、ASan/UBSan clean。
- 新增 3 项隐藏测试：`rename_open_identity`、`rename_directories`、`rename_atomicity_capacity`；
  新增约 25 项 rename 探针。
- 5 个 rename 单点破坏变体全部通过可见测试，且各被目标隐藏测试抓住：

| 变体 | 破坏的规则 | 隐藏失败 | 探针失败 |
|---|---|---|---|
| `rename_frees_open_target` | 替换打开的目标时立即释放目标 inode | `rename_open_identity` | 2 |
| `rename_into_subtree` | 不检查目录移入自身子树 | `rename_directories` | 6 |
| `rename_replaces_nonempty` | 允许用源替换非空目标目录 | `rename_directories`、`rename_atomicity_capacity` | 2 |
| `rename_partial_enospc` | 目标父满时先删源再返回 ENOSPC | `rename_atomicity_capacity` | 2 |
| `rename_type_swap` | 不检查 file→dir 的类型错误 | `rename_directories`、`rename_atomicity_capacity` | 2 |

### 测试侧修正（T9b）

- `fresh()` 在 `fs_format` 前先 `memset(image, 0, FS_IMAGE_SIZE)`，避免失败测试遗留的打开句柄让
  下一个测试 mount 到 `EBUSY`（级联假失败）。隐藏套件的单个测试仍按独立进程/独立 image 运行。
