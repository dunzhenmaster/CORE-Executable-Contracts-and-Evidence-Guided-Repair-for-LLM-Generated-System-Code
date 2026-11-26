# T9 file_system run log

任务：tiny in-memory file system（`task/fs.h`），域 `file_system`。目标：填补一手语料里
`file_system` 两侧皆无的空缺，并尽量产出新 TERF。日期：2026-10-31。

## 1. 标定（详见 `CALIBRATION.md`）

- 参考实现 `reference/fs.c`：可见 PASS；隐藏 **7/7**；逐项探针 **199/199**；ASan/UBSan clean。
- 7 个单点破坏变体（`variants/make_variants.py` 生成）**全部可见通过**，且各被目标隐藏测试抓住：
  `free_on_unlink`、`reuse_unlinked_inode`（身份）、`no_gap_zero`、`leak_truncate`、
  `partial_enospc`、`unlink_dir_einval`、`mount_ignores_handles`。
- 探针覆盖缺口已补：初版探针不含 unlink-while-open 的身份检查，两个身份变体探针 0 失败；
  补 18 项后所有变体都能被探针独立定位。

## 2. 生成批次

- 模型 **deepseek-flash**（会话模型；`Agent` 子代理无法指定模型），薄 prompt：只给
  `task/SPEC.md`、`task/fs.h`、`task/test_visible.c`，隔离目录 `/tmp/fs_gen/run1..5/`，
  预先建目录、每目录只有这三件套。
- 5/5 产物可见通过（0 编译警告），归档 `runs/run1..5/fs.c`。

## 3. 主控独立复验（`runs/verify_matrix.txt`）

| run | 可见 | 隐藏默认 | 隐藏 seed 1..20 | 探针 | ASan |
|---|---|---|---|---|---|
| 1 | PASS | 7/7 | 20/20 clean | 0/199 失败 | clean |
| 2 | PASS | 7/7 | 20/20 clean | 0/199 失败 | clean |
| 3 | PASS | 7/7 | 20/20 clean | 0/199 失败 | clean |
| 4 | PASS | 7/7 | 20/20 clean | 0/199 失败 | clean |
| 5 | PASS | 7/7 | 20/20 clean | 0/199 失败 | clean |

另做了一轮对抗性补充检查（未进正式套件）：两个 image 同时持有句柄并交错读写、
unlink 掉唯一子文件（仍被打开）后 rmdir 父目录、同名重建、`(size_t)-1` 级偏移/长度、
100 次 create/write/unlink churn、目录项删除后的压缩、块内截断后重写——**5/5 全部通过**。

**结论：本批次 0 条 TERF（0.0 条/次），5/5 干净。**

## 4. 复验中修掉的测试侧口径缺陷（不计为产物缺陷）

这批 5 个干净结果是在修掉 4 处**测试/契约侧的硬币**之后得到的；初版套件曾把 3/5 产物误判为失败。

1. **零长度写的 off 边界**：薄头文件写的是"零长度调用不传输任何东西并返回 0"，初版 oracle 却对
   `len == 0 && off > FS_MAX_FILE_BYTES` 要求 `-FS_EFBIG`。run2 按头文件返回 0，被误判。
   修复：`len == 0` 一律 0，不检查 buf 与 off。
2. **`fs_rmdir("/")` 的错误码**：EINVAL（根永不删除）、ENOTEMPTY（根非空）、EBUSY（根忙）都是
   合理读法；run5 返回 EBUSY。修复：只判定"拒绝且状态不变"，任何负错误码都接受。
3. **句柄值空间**：run3 使用 generation 编码，首个句柄值就是 8（`FS_MAX_OPEN`）。初版测试把 8 当
   非法值断言 EBADF，实际上是合法句柄；修复：只对**从未发出**的值（12345）断言 EBADF，且不再假设
   句柄值小于 `FS_MAX_OPEN`。
4. **测试顺序污染**：`handle_lifecycle` 为验证 unmount EBUSY 故意把句柄表填满，测试结束没有关闭；
   下一个测试的 `format + mount` 在把句柄放在静态表里的实现上返回 EBUSY（format 不会清静态表）。
   这是测试自身的问题；修复：填满验证后立即关闭全部句柄。

这四处的教训与 T3/T5/T6 相同：**"行为看着不对"要先核对契约是否自相矛盾/是否留了硬币**，
编码前逐个打印返回值，不能只看失败信息的名字。

## 5. 为什么是 0（负面结果分析）

- 契约把三个主要陷阱都写明了：句柄跨 unlink 存活到最后一个 close、块按 size 覆盖整块分配、
  失败调用原子。5/5 产物都实现了（3 个用 generation 句柄，2 个用 inode 保留 + 引用计数）。
- 错误码映射在本任务里是自然语义（ENOENT/EEXIST/ENOTDIR/EISDIR/ENOTEMPTY/ENOSPC），
  不像 T8 的 `filesz>memsz → EFAULT vs EINVAL` 那样存在真实的类别边界歧义。
- 因此 T9 更像是 T5 薄契约的对照：**当"正确行为"可以从 POSIX 先验与头文件直接推出时，
  强模型就是把规则实现出来**。这与"真正的变量是正确行为有多不显然"一致。
- `file_system` 域在一手语料里**仍然是 0 条**；本任务的交付是"已标定的套件 + 5 个干净产物 +
  负面结果"，不是新 case。不把 5 个干净产物编码进 `cases.csv`。

## 6. 下一步（若要继续填 file_system 域）

需要让正确行为本身变得不显然，而不是改措辞。三个候选（按预期收益排序）：

1. **rename**：覆盖已存在目标（目标被打开时要保留其 inode）、目录移入自身子树、跨目录移动、
   源=目标、目标非空目录——原子性与身份交互多，且没有单点显然答案。
2. **hard links**：nlink 记账 + unlink 打开 + 最后一个链接/最后一个 close 的释放顺序；
   可与现有 inode 表复用。
3. **写回块缓存 + 显式 flush**：目标 `stale_cache`（当前两侧皆无），但需要把"谁负责刷盘"
   做成显式动作，否则会重演 T7 的可见性硬币。

在这三条里，rename 的改造成本最低（在现有 image 布局上加一个 `fs_rename` + 目标替换的 dirent
操作），且最容易与现有隐藏套件融合。

## 7. T9b rename 扩展（2026-10-31）

- 在现有 suite 上加 `fs_rename`：覆盖替换打开目标（旧句柄保留旧 inode）、目录移入自身子树、
  非空目标目录、空目录替换、跨目录、类型错误、同路径 no-op、根/缺失、目标父满 ENOSPC 原子性。
- 参考：hidden 10/10、探针 225/225、visible PASS、ASan clean。
- 5 个 rename 变体全部可见通过且被目标测试抓住（见 `CALIBRATION.md`）。
- 待跑 5 个基线生成（deepseek-flash，薄 prompt），主控复验；若出 TERF 按 codebook 编码。

## 8. T9b 基线生成结果（2026-10-31，deepseek-flash，5 seed）

5/5 可见通过；5/5 隐藏失败，共同 fault 是 **rename 目标已存在时一律返回 -FS_EEXIST**：

| run | 可见 | hidden 失败 | 探针失败 | 说明 |
|---|---|---|---|---|
| 1 | PASS | 4 | 12 | rename_open_identity / rename_directories / rename_atomicity_capacity + mkdir("/") 根错误码 |
| 2 | PASS | 4 | 12 | 同上 |
| 3 | PASS | 3 | 9 | 三个 rename 测试；非空目标/满目录替换失败 |
| 4 | PASS | 3 | 9 | 同上 |
| 5 | PASS | 4 | 11 | 同上 + mkdir("/") 根错误码 |

- 共同 first divergence：`fs_rename` 在目标名字已存在时先返回 `-FS_EEXIST`，早于类型/子树/容量检查，
  没有替换分支；目标被打开时其 inode/块保留到最后一个 close 的语义不可达。契约要求：文件目标/
  空目录目标替换、打开目标保留、非空目录 `-FS_ENOTEMPTY`、满目录内替换成功。
- 另有一个独立缺陷出现在 run1/2/5：`fs_mkdir("/")` 返回 0 而非 `-FS_EEXIST`（根路径未单独处理）；
  作为候选 case，未并入 P045。
- ASan/UBSan 无独立诊断（语义层）；产物归档 `runs_rename/run1-5/fs.c`。

### 测试侧修正

- 原 `fresh()` 直接 `fs_format`；某些产物在 format 时检查“是否有打开句柄”，失败测试不关句柄会让
  下一测试 mount 吃到 `EBUSY`，形成级联假失败。现在 `fresh()` 先 `memset(image,0,FS_IMAGE_SIZE)`
  再 format，级联消失；该修正只影响测试卫生，不改变任何契约判定。
