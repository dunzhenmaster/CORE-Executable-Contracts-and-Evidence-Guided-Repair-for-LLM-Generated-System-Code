# T12 compiler run log

## 1. 标定（2026-10-31）

- 参考：visible PASS、hidden 6/6、探针 36/36、ASan/UBSan clean。
- 5 个变体全部通过可见测试，且各被目标隐藏测试抓住（见 `CALIBRATION.md`）。

## 2. 生成批次

- 5 个独立基线生成（deepseek-flash，薄 prompt；隔离目录 `/tmp/as_gen/runN/`）。
- 待主控复验后归档 `runs/runN/as.c`。

## 3. 编码

- 可复现 TERF 按 codebook v1.6 编码；不可复现的不编码。

## 4. 基线生成结果（2026-10-31，deepseek-flash，5 seed）

5/5 可见通过；5/5 隐藏失败，共同 fault 是**错误码映射**（不是容量未检查）：

| run | 可见 | hidden 失败 | 探针失败 | 主要现象 |
|---|---|---|---|---|
| 1 | PASS | 3 | 3 | 第 17 个标签返回 -AS_EBIG（应 ENOSPC）；第 65 条指令同样；`rx` 返回 EBADREG（应 EINVAL） |
| 2 | PASS | 3 | 3 | 同 run1 |
| 3 | PASS | 4 | 5 | 同 run1 + out=NULL 未拒绝 |
| 4 | PASS | 3 | 3 | 同 run1 |
| 5 | PASS | 3 | 3 | 同 run1 |

- 容量计数本身正确（16 标签/64 指令成功；第 17/65 才报错），但错误码选了 `-AS_EBIG` 而不是
  `-AS_ENOSPC`；非规范寄存器 `rx` 选 `-AS_EBADREG` 而不是 `-AS_EINVAL`；负数立即数选 `-AS_ERANGE`
  而不是 `-AS_EINVAL`（探针）。
- run3 另有 out=NULL 未拒绝；ASan/UBSan 无诊断；产物归档 `runs/run1-5/as.c`。

## 5. 编码

- P048（compiler-v1，run1）：表满/非法寄存器/负数立即数的错误码映射错误。两编码全部分类字段一致。
  语料 48；compiler 域 1 条。
