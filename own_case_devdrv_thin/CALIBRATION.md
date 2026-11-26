# 标定记录：薄契约版本（T5-thin，block cache + device registers）

## 1. 与 T5（厚契约）的唯一差别

头文件**只写"可观测的功能保证与环境事实"**，删掉了全部实现规则与"必须容忍"式提醒：

| 维度 | T5 厚契约写法 | T5-thin 写法 |
|---|---|---|
| 缓存 | "缓存只保存脏行；脏行整行被缓存；读不得填充缓存" | "驱动写过且未 flush 的字节 → 返回写入值；**其余字节 → 返回设备内存当前字节**" |
| 寄存器 | "驱动必须**拒绝**装不下 32 位的值" | "寄存器 32 位：`cd_reg_write` 写入 `value` 的**低 32 位**并返回 0" |
| 回调 | "回调可重入，驱动**必须容忍**" | "回调**可以**回调进驱动；flush 须按序恰好完成一次" |

设计依据：留白的实现规则必须是**已写明功能保证的推论**，否则就是硬币抛掷（选型标准第 9 条）。

## 2. 标定（与 T5 同构，套件/探针已改为逐字节口径）

| 实现 | 可见测试 | 隐藏套件 | 探针（15 项） |
|---|---|---|---|
| `reference/cachedev.c`（逐字节待写追踪） | PASS | PASS 6/6；rng 1..20 稳定；ASan/UBSan 干净 | 0 失败 |
| `variants/read_cache.c`（读到的字节被缓存） | PASS | FAIL `read_sees_device_dma`、`randomized_invariants` | `read_then_dma_sees_new_value` 失败 |
| `variants/whole_line_flush.c`（flush 写整行） | PASS | FAIL `partial_line_merge`、`randomized_invariants` | `partial_line_merges` 失败 |
| `variants/wide_reg.c`（寄存器存未截断值） | PASS | FAIL `register_width` | `register_holds_low_32_bits` 失败 |
| `variants/reentrancy.c`（从活表发回调） | PASS | FAIL `flush_callbacks_reentrancy` | 回调项失败 |

三个目标机制（`stale_cache`、`wrong_abi_width`、`interrupt_reentrancy`）**都有定向检出能力**，且四个变体都是 TERF 形态。新增判别用例：**先读 → 设备 DMA 改 → 再读必须看到新值**（抓"缓存读到的数据"）。

## 3. 生成批次结果：0 条 TERF

5 个 seed 全部 **可见 PASS + 隐藏 6/6（含 rng 1..10）+ 探针 0 失败**。五份实现的自我报告一致表明：它们从**功能保证**就推出了正确的实现规则（逐字节待写追踪、寄存器截断、回调快照）。详见 `run_log.md` 的结论一节。
