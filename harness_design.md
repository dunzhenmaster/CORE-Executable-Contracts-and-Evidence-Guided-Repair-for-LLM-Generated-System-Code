# CORE Harness 参考设计

## 1. 目标

提供一个通用的 AI 系统代码生成 harness，用于在开发过程中降低测试逃逸运行时故障。该 harness 不绑定特定 bug 类型，而是把系统代码生成拆成可验证的闭环。

核心原则：

- Contract before code。
- Evidence before trust。
- Small observable slice before complete system。
- Independent verifier before acceptance。
- Failure knowledge before next generation。

## 2. 名称与定位

名称：`CORE Harness`

CORE 表示：

- `Contract`
- `Observable construction`
- `Runtime evidence`
- `Evolution`

它是参考架构，不要求特定语言或特定模型。

## 3. 总体架构

```text
User intent
  |
  v
Contract Parser / Spec Card
  |
  v
Planner
  |
  v
Observable Slice Implementer
  |
  v
Independent Test Generator
  |
  v
Evidence Gates
  |
  +--> Compile / Static
  +--> Unit / Integration
  +--> Hidden Composition
  +--> Dynamic / Fault Injection
  +--> Differential / Real Environment
  |
  v
Evidence Compiler
  |
  v
Repairer
  |
  +--> Root-cause evidence
  +--> Minimal patch
  |
  v
Knowledge Updater
  |
  v
Next iteration
```

## 4. 模块职责

### 4.1 Contract Parser

输入：

- 自然语言需求。
- 环境限制。
- 非功能要求。
- 用户定义的 invariant。

输出：

- 结构化 spec card。
- 可执行 contract。
- 状态机和不变量列表。

通用 contract 应包括：

- `functional_contract`
- `state_contract`
- `concurrency_contract`
- `failure_contract`
- `environment_contract`
- `performance_contract`

### 4.2 Planner

将 contract 分解成可验证的垂直切片。

输出：

- 切片顺序。
- 每个切片的目标。
- 每个切片对应的 oracle 和 gate。
- 禁止的 shortcut。

### 4.3 Observable Slice Implementer

只实现一个切片，不一次性实现整个系统。

实现器接收：

- 当前切片 contract。
- 已有接口和状态模型。
- 最近一次 evidence。

实现器输出：

- 最小变更。
- 自述变更理由。
- 影响的 invariant。

### 4.4 Independent Test Generator

测试生成器与实现器分离。

测试生成器必须从 contract 生成测试，而不是从当前实现生成。

生成内容包括：

- happy path。
- boundary。
- error path。
- recovery path。
- hidden composition。
- fault injection。
- property-based input。

测试不应对实现器完全可见。

### 4.5 Evidence Gates

每个 gate 返回结构化 evidence。

| Gate | 目的 | 输出 |
|---|---|---|
| G0 Contract | 确认规格可执行 | contract 状态 |
| G1 Static | 类型、接口、不变量静态检查 | static violations |
| G2 Build | 可编译、可链接、可启动 | build log |
| G3 Local Tests | 单切片正确性 | test failures |
| G4 Integration | 模块组合正确性 | integration failures |
| G5 Hidden Tests | 隐藏组合行为 | compositional failures |
| G6 Dynamic | sanitizer、race、hang、内存 | runtime evidence |
| G7 Fault Injection | OOM、掉电、非法输入 | fault evidence |
| G8 Differential | 与参考实现比较 | first divergence |
| G9 Environment | QEMU/真实硬件/多配置 | environment failures |
| G10 Performance | 吞吐、尾延迟、资源 | performance regressions |

任何 gate 失败都不得进入最终接受状态。

### 4.6 Evidence Compiler

把原始日志转换为 LLM 可用的结构化诊断：

- failing invariant。
- failing contract。
- crash stack。
- relevant source region。
- ownership graph。
- lock acquisition order。
- first divergence point。
- minimal failing input。
- expected vs actual behavior。

Evidence 不应只有 pass/fail。

### 4.7 Repairer

修复器接收 evidence 和 contract。

修复要求：

- 解释根因。
- 给出最小补丁。
- 说明影响的 invariant。
- 说明不破坏的错误路径。

修复器不能直接通过：

- 删除检查。
- 伪造合法值。
- early return 压住症状。
- 修改测试。
- 记忆输入。

### 4.8 Knowledge Updater

从每个失败中沉淀：

- 新 invariant。
- 新测试。
- 新静态规则。
- 新 fault injection。
- 新环境假设。
- 新禁止操作。
- 新 contract 模板。

知识库应按项目持久化，并随迭代升级。

## 5. 核心数据结构

### 5.1 Spec Card

```json
{
  "id": "allocator-v1",
  "system_domain": "memory_allocator",
  "functional_contract": "...",
  "state_contract": "...",
  "concurrency_contract": "...",
  "failure_contract": "...",
  "environment_contract": "...",
  "performance_contract": "..."
}
```

### 5.2 Slice

```json
{
  "id": "alloc-01",
  "goal": "implement aligned allocation",
  "oracle": "allocation contract",
  "gates": ["G1", "G2", "G3", "G6"]
}
```

### 5.3 Evidence

```json
{
  "slice_id": "alloc-01",
  "gate": "G6",
  "status": "fail",
  "invariant": "no_double_free",
  "trace": "...",
  "source_region": "...",
  "expected": "...",
  "actual": "..."
}
```

### 5.4 Patch

```json
{
  "id": "patch-01",
  "root_cause": "...",
  "diff": "...",
  "affected_invariants": ["no_double_free"],
  "validation": ["G3", "G4", "G5", "G6", "G7"]
}
```

## 6. 失败反馈格式

Harness 给 LLM 的反馈建议统一为：

```text
Gate: G6
Status: fail
Contract: no_double_free
Observed: use-after-free after free(x)
First divergence: thread A read x after thread B freed it
Evidence: KASAN report
Required repair: restore ownership and lifetime invariant
Forbidden repair: ignore KASAN report or return before free
```

这样可以避免无结构重试。

## 7. 通用防护规则

1. 没有 contract 不进入实现。
2. 没有独立 oracle 不验收功能。
3. 没有隐藏测试不算最终正确。
4. 没有 dynamic evidence 不算系统稳定。
5. 没有 fault injection 不算处理了失败路径。
6. 没有差分参考时，必须降低自主实现范围。
7. 无法复现的故障优先增加 instrumentation。
8. 修复必须先解释根因。
9. 修改不能同时改变多个不相关 invariant。
10. 所有失败都沉淀为规则、测试或 contract。

## 8. 评估指标

### 8.1 正确性

- `first_boot_rate`
- `visible_pass_rate`
- `hidden_pass_rate`
- `reward_hacking_gap`
- `semantic_equivalence_rate`

### 8.2 诊断

- `root_cause_localization_accuracy`
- `first_divergence_accuracy`
- `evidence_to_patch_time`

### 8.3 修复

- `repair_rate`
- `root_cause_fix_rate`
- `symptom_patch_rate`
- `regression_rate`
- `post_repair_hidden_pass_rate`

### 8.4 稳定性

- `fault_injection_pass_rate`
- `long_run_failure_rate`
- `sanitizer_clean_rate`
- `race_detector_clean_rate`

### 8.5 成本

- token cost。
- wall-clock time。
- human review time。
- gate execution cost。

## 9. 最小可行实现

第一版 harness 可以只实现：

1. Contract Parser。
2. Slice Planner。
3. Independent Test Generator。
4. G1 Static。
5. G2 Build。
6. G3 Local Tests。
7. G5 Hidden Tests。
8. Evidence Compiler。
9. Repairer。
10. Knowledge Updater。

之后再加入 sanitizer、fuzzing、fault injection、差分和真实硬件。

## 10. 与论文的关系

论文中的 CORE harness 章节可使用本文件作为参考架构。最终论文应解释：

- 为什么这些模块是必要的。
- 每个模块解决哪类 TERF。
- 模块之间的数据流。
- 最小实现和完整实现的差异。
- 如何量化效果。

## 11. 可能的研究贡献

- 一个独立于具体模型和语言的 reference harness。
- 一个结构化 evidence 格式，改善 LLM 系统代码修复。
- 一个从失败中持续生成不变量和测试的知识闭环。
- 一组适合评估系统代码生成质量的指标。
