# 修订记录与实验设计：T4 薄头文件与契约同源（2026-11-30）

> 状态：**设计与判定口径在看到任何新生成结果之前写定**；结果见 §5。

## 1. 动机（事实）

`own_case_concurrency/task/kernel.h` 与契约在条件变量唤醒状态上不一致：

- 薄头文件（原文，改前 `:39-43`）："`k_cond_signal(cond)` moves the longest-waiting waiter of that condition to the front of the lock's queue: **the waiter becomes READY** and receives the lock as soon as it is released, after which its `k_cond_wait()` returns."
- 契约 §6.10 / `harness/requirements.md` 第 10 条："该线程**在取得锁之前保持 `K_BLOCKED`**……若该锁空闲，它立即取得所有权并转为 `K_READY`。"

在"一步调用一个 READY 线程"的步进模型里，两者不是措辞差异：被判为 READY 的等待者可能先于锁释放被调度，从而在未持有锁的情况下从 `k_cond_wait` 返回。

旁证（均来自既有归档，非本实验产生）：

1. rq6 批次 flash 基线 5 个产物中 4 个死在同一项 `condvar_wait_signal`，它们只读得到头文件。
2. v4-pro 的契约臂产物在注释里直接引用 "Contract 6.10"，4/5 在 round 0 通过——同一输入下，读到契约的一侧取得正确答案。
3. 契约在 2026-10-29 修订过 §6.10/§6.11，但头文件（mtime 2026-10-15）未同步；因此 10-29 用"修订后契约"重生成的 exp_a 批次（`experiments/exp_a/t4_round0/`）仍为 round 0 **0/5**——喂给它们的仍是那句与契约冲突的头文件。

## 2. 变更（唯一一处）

只改 `task/kernel.h` 中 `k_cond_signal` 那一段注释，函数声明与所有 `#define` 不变（注释级改动，不影响编译与 ABI）：

| | 内容 |
|---|---|
| 改前 sha256 | `77af72ea7d6dc137f5fa106b8e96cbf36977c5de30d462251a1b0af0fc0785e2`（原件存档为 `task_kernel.h.OLD`） |
| 改后 sha256 | `697ecb88120633765f16fa9c920e2cf9295f0ca4c93258d19a9f70a6188ea1ff` |
| 改后文本 | "`k_cond_signal(cond)` moves the longest-waiting waiter of that condition to the front of the lock's queue. **The waiter stays BLOCKED until it owns the lock**: if the lock is free it takes ownership at once and becomes READY, and its `k_cond_wait()` returns only once the lock is owned again. Signalling a condition with no waiter does nothing. `k_cond_broadcast()` does the same for every waiter, in FIFO order." |

**没有做的事**（保持单变量）：没有把契约 §6.11 的"broadcast 时只有队首立即取得锁、其余保持排队"补进头文件；没有改动契约文本；没有改动 `SPEC.md`、`test_visible.c`、隐藏套件、探针或参考实现。

变更后校准（改动只涉及注释，应无影响）：

| 检查 | 结果 |
|---|---|
| 参考实现 hidden | 6/6 `ALL HIDDEN TESTS PASSED` |
| 参考实现探针 | 41 项，0 FAIL |
| 参考实现可见测试 | `VISIBLE TESTS PASSED` |
| `verify_yaml.py` | 7/7 通过（T4 `surface.header_sha256` 已随 `gen_yaml.py` 重新生成） |

## 3. 设计

| 项 | 内容 |
|---|---|
| 因子 | 两臂：`baseline`（只有三个任务文件）与 `core`（加 `contract.md`） |
| 每臂 n | 5 个独立上下文，run1..run5 |
| 模型 | `deepseek-flash`（会话模型；`Agent` 子代理跑在会话模型上） |
| 契约 | `rq6/contracts/kernel.md`，sha256 `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3`（即 2026-10-29 修订版，与 exp_a 批次同一份） |
| 提示词 | 逐字使用 `rq6/prompts/baseline.md` 与 `rq6/prompts/core.md`（只做 `{DIR}` / `{HDR}` / `{IMPL}` 替换） |
| 隔离 | 每单元预建目录 `/tmp/t4hdr_20261130/{arm}/run{k}/`，baseline 只放 `task/{SPEC.md,kernel.h,test_visible.c}`，core 另加 `contract.md`；提示词逐字含禁读条款 |
| 生成终止条件 | 可见测试打印 `VISIBLE TESTS PASSED` |
| 判定 | 与 `rq6/gate.sh` 同口径：visible PASS + hidden 6/6（默认 seed）+ seeds 1..20 全清 + 逐项探针 0 FAIL + ASan/UBSan 干净；四项全过记 `PASS` |

**为什么两个臂都重生成**：这句头文件两个臂都会读到。只重生成契约臂会让"契约 vs 基线"继续被头文件改动混淆，得到的数不可比。两臂同用新头文件，才只留下"有无契约"这一个变量。

## 4. 分析口径

- 主结果：每臂 `PASS`/5；两臂配对按 run 序号报告不一致对（b/c），n=5 只作描述性统计。
- 对照：与两份历史批次的同一格比较——rq6（旧头文件）：baseline 1/5、core round 0 0/5；exp_a（修订后契约 × 旧头文件）：core round 0 0/5。
- 不做事后加 seed、不做选择性停止。

## 5. 结果

10 个单元全部生成成功（编译零警告，可见测试 `VISIBLE TESTS PASSED`），主控独立复跑闸门。控制器与生成代理分离，产物 `sha256` 已记录；取数后复核哈希未变。泄漏审计：10 个单元目录无多余文件，产物源码无 `test_hidden`/`probe_edges`/`harness/`/`reference/`/`/root/` 等字样，`task/` 三件与 `contract.md` 哈希与冻结副本一致。

### 5.1 逐单元

| 臂 | run | 可见 | hidden | seeds | 探针 | ASan | 判定 | 失败项 |
|---|---|---|---:|---:|---:|---|---|
| baseline | 1 | PASS | FAIL | 0/20 | 3 | fail | FAIL | hidden `condvar_broadcast_and_order`；探针 `cond_signal_wakes_only_one`、`cond_broadcast_wakes_the_rest`、`cond_wakeup_order_is_fifo` |
| baseline | 2 | PASS | PASS | 20/20 | 0 | clean | **PASS** | — |
| baseline | 3 | PASS | PASS | 20/20 | 0 | clean | **PASS** | — |
| baseline | 4 | PASS | FAIL | 0/20 | 5 | fail | FAIL | hidden `condvar_broadcast_and_order`、`randomized_invariants`；探针另加 `cond_waiter_owns_lock_on_return`、`lock_free_after_waiters` |
| baseline | 5 | PASS | FAIL | 0/20 | 0 | fail | FAIL | hidden `basic_mutual_exclusion`（`k_join` 在步进之外未返回 `-K_EINVAL`） |
| core | 1 | PASS | PASS | 20/20 | 0 | clean | **PASS** | — |
| core | 2 | PASS | PASS | 20/20 | 0 | clean | **PASS** | — |
| core | 3 | PASS | PASS | 20/20 | 0 | clean | **PASS** | — |
| core | 4 | PASS | PASS | 20/20 | 0 | clean | **PASS** | — |
| core | 5 | PASS | PASS | 20/20 | 0 | clean | **PASS** | — |

`asan` 列的 `fail` 均为隐藏断言失败（sanitizer 构建下只输出 `[FAIL] ...`，无 `AddressSanitizer`/`runtime error` 诊断），与既有批次的口径一致：本任务上 sanitizer 没有独立检出。

### 5.2 汇总

| 批次 | 薄头文件 | 契约 | baseline | core round 0 |
|---|---|---|---:|---:|
| rq6（2026-10-18/19） | 旧（"becomes READY"） | 修订前 | 1/5 | 0/5 |
| exp_a（2026-10-29） | 旧 | **修订后** | — | 0/5 |
| **本批（2026-11-30）** | **新（"stays BLOCKED"）** | 修订后 | **2/5** | **5/5** |

### 5.3 观察

1. **`condvar_wait_signal` 在两个臂里全部消失。** 旧头文件下 rq6 基线 4/5 死在这一项；本批 10 个单元无一失败于此。这是对 §1 诊断的最直接检验——把那一句改成与契约同源后，原先占主导的故障族整体消失。
2. **基线剩下的失败都在头文件未写的边缘上**：broadcast 的顺序/计数（r1、r4）、随机负载不变式（r4）、`k_join` 在步进之外的错误码（r5）。这些属于设计上有意留白、只写在 oracle 的部分，不是矛盾。
3. **契约臂 0/5 → 5/5。** 契约文本本来写的就是对的；它此前在 round 0 全灭，是因为同一次生成里还能读到一句相反的头文件。修好矛盾后，契约臂的表现与 T2/T3 一致。
4. **"契约臂低于基线"的反转在本任务上消失。** 原观察（1/5 vs 0/5）主要由生成期输入矛盾造成，而不是"契约对 flash 无效"或"契约有害"。
5. 基线臂只从 1/5 升到 2/5（1 个产物），契约臂升 5 个产物。方向符合"契约提供的是完整义务集合，只修掉矛盾对只读头文件的一侧帮助有限"。

### 5.4 统计

- 两臂各 n=5。按 run 序号准配对：b=3（基线失败→契约通过）、c=0，精确 McNemar 双侧 **p = 0.250**。仅描述性。
- 与 rq6 / exp_a 不是同一批生成，**不能**与之配对，只能作方向对照。
- 未做事后加 seed、未做选择性停止。

### 5.5 结论口径

- 本任务上"契约臂低于基线"的异常格不再成立；修正后契约臂（5/5）高于基线（2/5），与矩阵中其余任务的模式一致。
- 若论文保留旧批次（rq6 / exp_a），需标注其薄头文件与契约在唤醒状态上不一致；T4 的因果陈述应以本批为准。
- 本批不改变 `cases.csv`：基线臂的 3 个失败产物在 TERF 意义上成立（可见通过、隐藏失败），但（a）它们属于新头文件批次，与当前语料的生成期输入不同，（b）失败族为既有类别（broadcast 顺序/计数、`k_join` 在步进外的错误码），是否编码入表需按双编码协议另行决定。

## 6. 哈希与冻结记录

- `rq6/prereg_hashes.txt` 中 `own_case_concurrency/task/kernel.h` 记的是 **2026-10-18 版本** `b0b340c1b3bf904f6786b830e5c8c4e0`，与本次改前的 `77af72ea…` 已不同（该文件此前就变过一次）。**该冻结文件不改写**；本文件是头文件的完整变更轨迹记录。
- 受影响的既有引用：`contracts/yaml/T4-cooperative-kernel.yaml`（已重新生成）；`experiments/expansion/reruns/**/MANIFEST.json`、`units_manifest.json` 中记录的 `77af72ea…` 属于**历史批次**，保持原值，不得按新哈希回改。
- 本变更影响**今后所有** T4 生成；既有批次的产物与判定一律不回改、不重算。

## 7. 复现

```bash
# 端口径 gate（10 个单元）
bash /tmp/t4hdr_20261130/run_gate.sh
# 单元格（各单元的 kernel.c 与 gate 原始输出）
ls /tmp/t4hdr_20261130/{baseline,core}/run*/kernel.c
cat /tmp/t4hdr_20261130/gate/results.csv
```

## 8. 偏离记录

生成代理在收尾报告中主动述及的两项行为，均违反提示词第 6 条"不要创建额外的测试文件或文档"的字面要求，记录如下：

| 编号 | 单元 | 偏离 | 是否触及隐藏材料 | 处理 |
|---|---|---|---|---|
| D1 | core/run4 | 在 `/tmp` 另写了临时自检脚本（按契约条款自写断言，用后自行删除） | 否。产物源码与单元目录审计确认无 `test_hidden`/`probe_edges`/`harness/`/`reference/` 引用，目录内无残留文件 | 保留该单元，结果计入 |
| D2 | core/run5 | 用 ASan/UBSan 跑了可见测试 | 否（仅可见测试，未接触隐藏 oracle） | 保留该单元，结果计入 |

- 判定不受影响：最终判定由主控独立复跑隐藏套件 + seeds + 探针 + ASan 得出，不采信代理自述；三个 gate 构建的工作目录只含 `task/` 三件与产物。
- 潜在偏置：这两项自检可能提高该单元的代码质量，使契约臂估计**偏乐观**。但另外 3 个未自检的契约臂单元同样 5/5，且被计入的 5 个单元全部通过，故该偏置不改变本批结论的方向或量级。
- 复核：10 个单元的产物 `sha256` 在 gate 前后一致（`core/run4` = `1c3f5d18…`，`core/run5` = `2d907203…`），D1/D2 未在取数后改动产物。

## 9. 包内位置（分发时）

本记录与 20 个单元随资料包分发。位置对应：

| 本仓库 | 资料包（terf_paper_handoff） |
|---|---|
| `experiments/exp_t4hdr_20261130/` | `05_experiments/exp_t4hdr_20261130/` |
| `own_case_concurrency/task/kernel.h`（新） | `06_suites/own_case_concurrency/task/kernel.h` |

- 逐单元 gate 原始记录为各目录下的 `GATE.txt`；汇总表为 `gate_results.csv`。
- §3 与 §7 中出现的 `/tmp/t4hdr_20261130/...` 是生成会话的工作目录，不是包内路径；包内对应关系见上表。
- 生成用的 `run_gate.sh`、`audit.sh` 未随包分发（它们依赖本机的绝对路径与 `/tmp` 工作目录）；判定口径已在 §3 完整写明，可据此重写。
