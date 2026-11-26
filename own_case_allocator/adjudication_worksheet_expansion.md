# 真人裁决工作表：P041–P043（扩展语料）

## 1. 你要填哪里

- **填写文件**：本文件 `own_case_allocator/adjudication_worksheet_expansion.md`。
- **填写字段**：每个争议行最后的 **`human_decision`** 和 **`human_rationale`** 两列。
  - `human_decision` 取：`A`（采纳第一编码）、`B`（采纳第二编码）、`both`（多标签都保留）、
    `other`（其他，需在 rationale 里写出建议值）。
  - `human_rationale` 一句话，引用 codebook 的规则（例如“R4：只观测到返回码，不标 security”）。
- **不要直接改** `own_case_allocator/cases.csv`；主控会根据本表把最终值写回去。
- 不争议的字段不需要填；但如果你认为某行还有别的问题，在表格下方“自由意见”里写。

## 2. 参考手册（按顺序读）

1. **编码手册**：`codebook_v1.1.md`（文件名是 v1.1，实际是 cumulative **v1.6**；看 §4.3–§4.9 的允许取值，以及 R1–R16，尤其 R4/R8/R11/R13）。
2. **字段定义**：`own_case_allocator/case_coding_template.md`（26 个字段的含义）。
3. **格式范例**：`own_case_allocator/adjudication_worksheet_closure.md`（P037–P040 的裁决写法）。
4. **语料行**：`own_case_allocator/cases.csv` 的 P041、P042、P043 三行（当前已按主控裁决写入）。
5. **第二编码原始结果**：workflow `dwfrun-9454dc4f-473d-49ff-8930-5829db0400d8`
   （3 个 v4-pro 子代理的返回；本表已摘录争议字段的值与证据）。

## 3. 争议字段

### P041（allocator / deepseek-v4-pro run3；hang + 内容损坏）

产物：`experiments/expansion/v4pro_stage2_frozen/allocator/baseline/run3/allocator.c`
证据：hidden 默认 `alignment`/`overlap_and_content`/`aligned_lifecycle`/`edge_cases` 失败；
seed 4/14/16/20 挂死、5/8 SIGSEGV；`allocator_aligned_alloc(8,1)` 返回 NULL；
`allocator.c:174-175` 的对齐下限、`227-231` 的双邻居合并漏更新 `prev->s.next`。
（主控已独立复跑并确认。）

| field | coder_A（flash） | coder_B（v4-pro） | 当前 cases.csv | human_decision | human_rationale |
|---|---|---|---|---|---|
| trigger_condition | `composed_features` | `malformed_input;composed_features` | `composed_features;malformed_input` |  |  |
| test_escape_reason | `visible_tests_too_narrow;no_hidden_composition_test` | `visible_tests_too_narrow` | `visible_tests_too_narrow` |  |  |
| first_divergence_point | 三个点：对齐 8 被拒 / free 合并漏指针 / 对齐块 header 定位错 | 对齐 8 被拒（`allocator.c:174-175`） | 三个点（保留 A 的完整版） |  |  |

### P042（capability / deepseek-v4-pro run3；跨任务句柄 + UBSan 越界）

产物：`experiments/expansion/v4pro/capability/baseline/run3/capability.c`
证据：hidden `rights_are_enforced`（a 的句柄在 b 被接受，`cap_read(b,h)` 返回 -CAP_EPERM
而非 -CAP_EINVAL）、`revocation_cascades`；UBSan `capability.c:55:36: index -1`；
主控探针：`h=8, hw=8, cap_read(b,h)=-1, cap_rights(b,h)=2`。

| field | coder_A（flash） | coder_B（v4-pro） | 当前 cases.csv | human_decision | human_rationale |
|---|---|---|---|---|---|
| runtime_manifestation | `security_violation` | `wrong_output` | `wrong_output` |  |  |
| technical_mechanism | `incorrect_ownership;out_of_bounds_access` | `incorrect_assumption;out_of_bounds_access` | `incorrect_assumption;out_of_bounds_access` |  |  |
| generation_root_cause | `misunderstood_spec` | `misunderstood_spec;missing_corner_case` | `misunderstood_spec;missing_corner_case` |  |  |
| trigger_condition | `composed_features;malformed_input` | `composed_features` | `composed_features;malformed_input` |  |  |

### P043（capability / deepseek-v4-pro run1；撤销级联断）

产物：`experiments/expansion/v4pro/capability/baseline/run1/capability.c`
证据：hidden `revocation_cascades`（C 在 A 撤销后仍能读写）；主控探针：
`cap_revoke(a,ha)=0` 后 `cap_read(c,hc)=8`、`cap_write(c,hc)=8`，而 `cap_read(b,hb)=-2`；
`capability.c:302-307` 边扫边失效、`283-284` 父链早退。

| field | coder_A（flash） | coder_B（v4-pro） | 当前 cases.csv | human_decision | human_rationale |
|---|---|---|---|---|---|
| runtime_manifestation | `security_violation` | `data_corruption;security_violation` | `data_corruption;security_violation` |  |  |
| first_divergence_point | `cap_revoke` 返回 0 但 C 仍活；B 被正确撤销 | 同左，并给出 `cap_read=8/cap_write=8` | B 的版本（含 write-through） |  |  |

## 4. 裁决时要用的判据（摘录）

- **R4（观测 vs 推断）**：manifestation 只写实际观测到的。P042 只观测到错误返回码，
  没有跨主体数据读写，所以 `security_violation` 是推断，不应作为 manifestation；P043 观测到
  `cap_write(c,hc)=8`，所以 `data_corruption` 成立。
- **R8**：返回码/状态错误 → `wrong_output`；内容被改写 → `data_corruption`。
- **R11**：如果隐藏组合测试存在且命中了该故障，就不要标 `no_hidden_composition_test`，
  只标 `visible_tests_too_narrow`。P041 同时有 `overlap_and_content`/`aligned_lifecycle`，
  所以 A 的 `no_hidden_composition_test` 被去掉。
- **R13**：产物写了机制但被顺序/短路绕过 → `missing_corner_case`；对规格的替代读法 →
  `misunderstood_spec`。P042 的句柄身份是替代读法 + 负下标缺口；P043 是顺序假设 + 漏角例。

## 5. 自由意见（可选）

（如果某行还有别的字段需要改，写在这里：case_id / field / 建议值 / 理由。）

## 6. 填完后

把本文件保存，告诉主控“裁决表已填”。主控会：
1. 按 `human_decision` 把值写回 `cases.csv`；
2. 重跑 `analyze_corpus_gaps.py --write`；
3. 在 `experiments/expansion/MERGED_ANALYSIS.md` 记录真人裁决与 AI-AI 一致率。
