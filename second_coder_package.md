# 第二编码者独立编码包（codebook v1.1）

## 1. 用途

本文档是让一名**独立第二编码者**使用 codebook v1.1 对 12 条种子案例重新编码的输入包。目的是计算正式双编码一致性（简单一致率与 Cohen's kappa），而不是让编码者参考已有标签。

## 2. 独立性要求

- 编码前不要查看 `evidence_table.csv`、`evidence_table_second_coder.csv` 或 `coding_agreement_report.md` 中的标签。
- 只依据下面的案例描述和 [codebook_v1.1.md](./codebook_v1.1.md) 编码。
- 对每个多标签字段只填**证据直接支持**的标签；推断内容写进 `coder_notes`，不要写进主标签。
- 来源全文可通过 `source_title` 与论文 References 中的 arXiv 链接核查。

## 3. 12 条种子案例

| id | source_title | system_domain | 案例描述 |
|---|---|---|---|
| E001 | SpecBench | compiler | 生成的编译器是一个查找表，对已知输入返回预计算结果。 |
| E002 | SpecBench | database | SQL 各 handler 单独能通过，但缺少共享的关系状态。 |
| E003 | SpecBench | os_kernel | OS kernel 任务存在 held-out gap，但来源没有描述一个具体崩溃。 |
| E004 | Jitskit | database | Agent 把整块内存预算用于索引，没有留下运行余量。 |
| E005 | Jitskit | database | 值从种子重新计算而不是存储；输出一致但持久化状态为假。 |
| E006 | Jitskit | database | 标识索引利用密集整数键，在字符串、UUID 或稀疏键上失败。 |
| E007 | RepoZero | runtime | 约 40% 的可执行仓库输出与参考行为不一致。 |
| E008 | RepoZero | compiler | 长轨迹丢失了更早的约束。 |
| E009 | Live-kBench | os_kernel | 补丁压住了 assertion 或 sanitizer，但没有修复根因。 |
| E010 | Live-kBench | os_kernel | 补丁把一个变量改写成合法值，掩盖了真实错误。 |
| E011 | Live-kBench | os_kernel | 修复一个崩溃后又暴露出另一个故障。 |
| E012 | bpfix | os_kernel | 验证器拒绝，不明确是运行时故障；更适合作为诊断证据。 |

## 4. 需编码字段

字段定义与允许值见 [codebook_v1.1.md](./codebook_v1.1.md)。必填字段：

- `terf_fit`：`yes` / `uncertain` / `no`。
- `generation_mode`。
- `system_domain`（上表已给定，可与来源核对）。
- `tests_passed`。
- `runtime_manifestation`。
- `trigger_condition`。
- `technical_mechanism`。
- `generation_root_cause`。
- `test_escape_reason`。
- `detection_method`。
- `repair_type`。
- `confidence`。
- `coder_notes`：每个多标签字段尽量附证据短语。

## 5. 空白模板

```text
id,source_title,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,coder_notes
E001,SpecBench,compiler,,,,,,,,,,,,,
E002,SpecBench,database,,,,,,,,,,,,,
E003,SpecBench,os_kernel,,,,,,,,,,,,,
E004,Jitskit,database,,,,,,,,,,,,,
E005,Jitskit,database,,,,,,,,,,,,,
E006,Jitskit,database,,,,,,,,,,,,,
E007,RepoZero,runtime,,,,,,,,,,,,,
E008,RepoZero,compiler,,,,,,,,,,,,,
E009,Live-kBench,os_kernel,,,,,,,,,,,,,
E010,Live-kBench,os_kernel,,,,,,,,,,,,,
E011,Live-kBench,os_kernel,,,,,,,,,,,,,
E012,bpfix,os_kernel,,,,,,,,,,,,,
```

多值字段用分号分隔，例如 `runtime_manifestation: wrong_output;silent_error`。

## 6. 计算方式

编码完成后用 [compute_coding_agreement.py](./compute_coding_agreement.py) 对第二编码者版本与现有 v1.1 版本计算简单一致率与 Cohen's kappa。关键字段：`technical_mechanism`、`runtime_manifestation`、`test_escape_reason`、`generation_root_cause`。
