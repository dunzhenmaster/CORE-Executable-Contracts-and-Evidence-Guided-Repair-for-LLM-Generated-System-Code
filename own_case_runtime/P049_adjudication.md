# P049 双编码与裁决

日期：2026-10-31。案例：T13 runtime VM，run1（deepseek-flash baseline）。
输入：`P049_dossier.md`（同一档案）、`codebook.md`、R1–R16 表；两个编码者互不可见，
均被禁止读取 `cases.csv` 与既有 P044–P048 编码。

## 1. 两编码结果

| 字段 | 编码 A（deepseek-flash） | 编码 B（deepseek/deepseek-v4-pro） | 裁决 |
|---|---|---|---|
| system_domain | runtime | runtime | runtime |
| generation_mode | single_turn | iterative_agent | **iterative_agent** |
| tests_passed | visible_test | visible_test | visible_test |
| runtime_manifestation | wrong_output | wrong_output | wrong_output |
| trigger_condition | malformed_input | malformed_input | malformed_input |
| technical_mechanism | state_machine_error | state_machine_error | state_machine_error |
| generation_root_cause | underspecified_requirement | underspecified_requirement | underspecified_requirement |
| test_escape_reason | visible_tests_too_narrow | visible_tests_too_narrow | visible_tests_too_narrow |
| detection_method | hidden_test | hidden_test | hidden_test |
| repair_type | no_fix | no_fix | no_fix |
| confidence | high | high | high |
| terf_fit | yes | yes | yes |

**一致率：11/12 分类字段**（唯一分歧 `generation_mode`）。两份 first_divergence 都把
根因定位到 handler 内提前 return、绕过循环尾 `steps++`；B 给出了更精确的行号，并独立
重建复现了 hidden 4 失败、探针 2 失败、visible PASS、ASan 无诊断。

## 2. 分歧裁决

`generation_mode`：A 判 `single_turn`，理由是“薄 prompt 一次生成”；B 判
`iterative_agent`，理由是基线臂的协议（agent 拿到可见测试、可编译运行并迭代到通过）。
D 的 T8–T12 五个域使用同一基线协议，P044–P048 全部记为 `iterative_agent`；T13 的
5/5 可见通过也来自该协议。A 的 `single_turn` 是从档案措辞推断，缺少协议信息。裁决
**iterative_agent**，并在 `P049_dossier.md` 中补记该协议事实，避免后续编码再歧义。

## 3. 最终编码

```text
system_domain            runtime
generation_mode          iterative_agent
tests_passed             visible_test
runtime_manifestation    wrong_output
trigger_condition        malformed_input
technical_mechanism      state_machine_error
generation_root_cause    underspecified_requirement
test_escape_reason       visible_tests_too_narrow
detection_method         hidden_test
repair_type              no_fix
confidence               high
terf_fit                 yes
```

- first divergence：`runs/run1/vm.c:112-128`，`ld`/`st` 的越界分支在
  `vm_fill(res, VM_EFAULT, pc, steps, regs)` 后立即 return，未执行 `vm.c:172` 的
  `steps++`；`vm.c:154-157`（jmp 越界）与 `vm.c:167-169`（坏 opcode）同型。
- 最小复现：`vm_run({7,0,0,0xFF}, 4, NULL, 0, 4, &r)` 返回 `-VM_EFAULT`，
  `r.code=4, r.pc=0, r.steps=0`；契约 §12 要求 `steps=1`。已由主控编译 run1 实测。
- 证据边界：错误码、pc、寄存器快照、trap 前副作用、成功路径（含 halt）都正确；
  只有 trap 的 steps 记账错误。因此是 `wrong_output`，不是 `incorrect_ownership`、
  也不是 `missing_error_handling`（R1/R9）。

## 4. 同批其他产物

run2/run3 与 run1 的 4 个 hidden 失败完全同型，不重复编码。run4 是相邻形态
（成功 halt 的 pc 指向 halt 本身，应为 +4；hidden 2 失败、探针 halt_pc），保留为
“同一记账层、失败点在成功 halt”的第二形态，暂不单独编码。run5 干净（hidden 6/6、
探针 28/28、ASan clean），不计 case。
