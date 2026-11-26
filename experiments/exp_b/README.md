# 实验 B 试点：普通模型驱动有状态测试 vs CORE 义务

日期：2026-10-29。目的：回答“CORE 的契约 + 多视角观测 + 全轨迹判定，相比传统状态测试，
带来什么增量收益”，并给实验 A 的“普通测试臂”提供可复用仪器。

## 1. 设计

被测集合：T6（capability manager）原始基线的 5 个产物 `own_case_capability/runs/run1-5`，
加参考实现。其中 run4 是 P039 的载体（destroy 的失效清扫在 `cap_free(e)` 把 `e->blob` 置 -1 后
继续用 `e->blob` 比较，只释放了调用者及其之前的条目；泄漏条目在 blob 槽被复用后复活）。

仪器：`stateful_fuzz.py`。ctypes 直接驱动真实 C 产物；逐步模型覆盖任务/能力/对象、权限、
区间、失效与撤销；每个操作算一次 API 调用；预算固定为 5000 次调用。模式只改变“退役句柄”的
观测词汇：

| 模式 | 对已销毁/已撤销句柄的处理 |
|---|---|
| `plain` | 直接丢弃，只用活句柄 |
| `strong-caller` | destroy 后立即检查调用者自己的句柄 |
| `strong-all` | destroy 后立即检查该 blob 上所有任务的句柄 |
| `strong-late` | 保留退役句柄，在之后任意时刻（含 blob 槽复用后）再用 |

模型校验（否则比较无效）：参考实现在 4 种模式 × 5 seed 下 0 violation；4 个无故障产物
（run1/2/3/5）在 4 种模式 × 5 seed 下也 0 violation。

运行：6 个产物 × 4 模式 × 5 seed = 120 次，每次预算 5000 调用。原始数据 `results_b.csv`。

## 2. 结果

### 2.1 P039 载体（run4）

| 模式 | 首次异常 | 首次调用（5 seed） | 检出 P039 安全语义 |
|---|---|---|---|
| plain | 容量失配（槽位泄漏） | 48, 61, 76, 109, 128 | 0/5 |
| strong-caller | 容量失配 | 48, 61, 76, 109, 128 | 0/5 |
| strong-all | 容量失配 | 48, 61, 76, 109, 128 | 0/5 |
| strong-late | 容量失配或复活 | 31, 65, 69, 112, 72 | **5/5，31–272 次调用（中位 69）** |

`stale_revival` 的判定：对一个已退役句柄调用 `cap_read`，返回 4（成功读 4 字节）而非
`-CAP_EINVAL`。

注意 `capacity_mismatch` 的定性：契约头只写“返回句柄或 -1”，没有承诺“可见有空位时必须成功”，
所以它**不是严格违约**，而是槽位泄漏的旁证。真正与契约文字冲突的是 `stale_revival`。

### 2.2 为什么 `strong-all` 也漏

run4 的 `cap_lookup` 在解析句柄后还会检查 `blobs[e->blob].used`。destroy 之后该 blob 槽
未复用，泄漏的能力条目虽然还在表里，但解析返回 NULL，所以“销毁后立即检查全部持有者”通过。
必须等一次无关的 `cap_blob_create` 复用该槽，条目才重新可达——这就是契约里
“even if the tables change (a blob slot may be reused by later creates)” 那句话的操作含义。
换句说，`strong-all` 编码的是“destroy 使句柄失效”，`strong-late` 编码的是“失效跨表复用持续”。

### 2.3 普通测试仍然看见了一个异常

plain/strong-caller/strong-all 在 48–128 次调用内报 `capacity_mismatch`：泄漏的能力槽
占满 8 个槽，之后合法的 `cap_blob_create` 失败。这是同一根因的**资源泄漏**表现，不是安全
语义，也不构成严格违约（见上）。所以 P039 并非“普通测试完全看不见”，而是“普通测试看见的是
错的那一面，且看见的东西在契约文字上还不能判为错”。

## 3. 解读（写论文时必须这么说）

1. 一个**知道该义务**的模型驱动测试器，在约 70 次 API 调用内就能检出 P039 的跨主体复活；
   单看检出率，CORE 并不存在“别人找不到”的优势。
2. CORE 的增量在三处，而不是原始检出：
   - 义务来自契约文本（“失效跨槽复用持续”），不需要为每个任务手写 oracle；
   - 证据是可回放的证书（句柄、序列、模型对比），不是测试器内部断言；
   - 判定绑定到版本（同一工件在 v1 合同下合法、在 v2 下非法），这是状态测试器不产出的。
3. 成本口径不同：本试点 ~70 次同进程 API 调用；CORE 的 T6 检查是 6 条隐藏测试 + 98 条探针
   + ASan + 20 seed，且每条候选要起进程。B 不能用来论证 CORE 更省，只能论证“义务的表达
   方式”和“证据形态”的差别。
4. 对论文的直接影响：不能写“现有状态测试找不到这类缺陷”。应写“现有状态测试可以发现，
   前提是人已经把该义务写进模型；CORE 的贡献是把契约转成义务并给出可判定证据”。

## 4. 效度威胁

- **Oracle 泄漏（最大威胁）**：测试器是知道 P039 之后写的，`strong-late` 的检查本身就是
  隐藏测试的策略。因此它测量的是“义务已知时的最低成本”，不是“无提示开发者会写出什么”。
  这也正是试点的目的：给 CORE 的增量定界，而不是模拟一个朴素开发者。
- 单一产物、单一缺陷；不能外推检出率。
- ctypes 单进程 vs CORE 的进程隔离；调用计数不含编译/启动开销。
- 模型覆盖了契约的 8 类义务，但 CORE 探针有 98 项检查，覆盖更广（权限升级、非 owner
  destroy、零长边界等）；本试点没有逐项对齐。

## 5. 复现

```bash
cd experiments/exp_b
# 构建（在 own_case_capability 下）
gcc -std=c11 -O1 -fPIC -shared -I task reference/capability.c -o ../experiments/exp_b/lib/reference_capability.so
# 单次
python3 stateful_fuzz.py lib/runs_run4_capability.so strong-late 1 5000
# 矩阵
python3 run_matrix.py 5000
```
