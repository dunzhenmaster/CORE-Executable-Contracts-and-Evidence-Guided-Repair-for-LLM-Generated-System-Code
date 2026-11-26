#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Coder B independent recoding of P025-P030 (syscall-v1). Writes cases_coderB_syscall.csv."""
import csv
import os

OUT = "/root/vibe coding生成os类代码 运行时错误 诊断与修复/own_case_allocator/cases_coderB_syscall.csv"
HEADER = ["id", "task_id", "condition", "model_name", "model_version", "agent_framework",
          "prompt_id", "seed", "system_domain", "generation_mode", "tests_passed",
          "runtime_manifestation", "trigger_condition", "technical_mechanism",
          "generation_root_cause", "test_escape_reason", "detection_method", "repair_type",
          "confidence", "terf_fit", "first_divergence_point", "reproducer", "commit_hash",
          "transcript_uri", "is_primary_case", "coder_notes"]

POP_MANIFEST = "wrong_output;silent_error"
LIM_MANIFEST = "wrong_output"
POP_MECH = "incorrect_assumption"
POP_ROOT = "misunderstood_spec"
ESC = "visible_tests_too_narrow"
DET = "hidden_test"
POP_REPRO = ("harness/probe_edges.c::pop_range_must_be_fully_valid（断言 SYS_POP(user_end-32,100) 必须返回 -SYS_EFAULT，"
             "因为 [a0,a0+100) 越出用户区）; harness/test_hidden.c::test_pointer_validation")

rows = [
    {
        "id": "P025", "seed": "1",
        "runtime_manifestation": POP_MANIFEST,
        "trigger_condition": "malformed_input",
        "technical_mechanism": POP_MECH,
        "generation_root_cause": POP_ROOT,
        "first_divergence_point": "SYS_POP 中 n=(len<g_staged)?len:g_staged 后仅 user_range_ok(a0, n)，校验实际拷贝段而非请求整段 [a0,a0+len)",
        "reproducer": POP_REPRO,
        "coder_notes": (
            "证据短语：runtime_manifestation wrong_output=隐藏套件 '[FAIL] pointer_validation: POP did not reject an "
            "unusable user pointer with -SYS_EFAULT'（输入包§6）；silent_error=源码 'n=(len<g_staged)?len:g_staged; "
            "if(!user_range_ok(a0,n))' 将非法请求区间静默收缩为实际拷贝段后继续、无错误信号。"
            "technical_mechanism incorrect_assumption=注释 'it is the range that will really be written - not the requested "
            "length - that has to be usable'，错误假设只有实际写入段需落在注册区内（R1 输入被静默归一化→incorrect_assumption）。"
            "generation_root_cause misunderstood_spec=薄头文件 Model 节写明整段区间模型 'an address is a user pointer only if "
            "the whole range it designates lies inside the registered region'（输入包§2 v1.1 更正：POP 整段区间校验属规格写明，"
            "非 oracle-only），生成物按'实际拷贝段'理解。"
            "trigger_condition malformed_input=探针断言 SYS_POP(user_end-32,100) 的 [a0,a0+100) 越出用户区应 -SYS_EFAULT。"
            "test_escape_reason visible_tests_too_narrow=可见测试仅注册区/PUSH/POP 比对/NULL 拒绝（输入包§2），未覆盖越区指针。"
            "detection_method hidden_test=test_pointer_validation FAIL + 探针 pop_range_must_be_fully_valid FAIL。"
            "repair_type no_fix=本批无修复轮（输入包§4）。"
            "推断（不写入主标签）：故障需 len>已暂存（n<len 时整段校验被收缩；n==len 时校验恰覆盖全区间）。"
            "不计案例：len_zero_rejected_on_push/pop（生成后修订的 ABI 规则，输入包§5）；capacity_and_errors 与 "
            "randomized_invariants 失败不属本条（输入包§6）。"
        ),
    },
    {
        "id": "P026", "seed": "2",
        "runtime_manifestation": POP_MANIFEST,
        "trigger_condition": "malformed_input",
        "technical_mechanism": POP_MECH,
        "generation_root_cause": POP_ROOT,
        "first_divergence_point": "SYS_POP 中 n=stage_count; if(len<n) n=len 后仅 user_range_ok(ptr, n)，校验实际拷贝段而非请求整段",
        "reproducer": POP_REPRO,
        "coder_notes": (
            "证据短语：runtime_manifestation wrong_output='[FAIL] pointer_validation: POP did not reject an unusable user "
            "pointer with -SYS_EFAULT'（输入包§6）；silent_error=源码 'n = stage_count; if ((uint64_t)len < (uint64_t)n) "
            "n = (size_t)len; if (!user_range_ok(ptr, (uint64_t)n))' 将请求区间静默收缩后继续。"
            "technical_mechanism incorrect_assumption=注释 '\"up to length bytes\": the amount actually copied is what the user "
            "buffer must be able to hold'（假设只有实际拷贝量需合法）。"
            "generation_root_cause misunderstood_spec=薄头文件写明整段区间模型（输入包§2 v1.1 更正），生成物按'实际拷贝量'理解。"
            "trigger_condition malformed_input=越出用户区的 POP 指针区间（同 P025 探针断言）。"
            "test_escape_reason visible_tests_too_narrow=可见测试未覆盖越区指针（输入包§2）。"
            "detection_method hidden_test=test_pointer_validation FAIL + 探针 pop_range_must_be_fully_valid FAIL。"
            "repair_type no_fix=本批无修复轮（输入包§4）。"
            "不计案例：len_zero_rejected_*（§5）；capacity_and_errors / randomized_invariants 失败不属本条（§6）。"
        ),
    },
    {
        "id": "P027", "seed": "3",
        "runtime_manifestation": POP_MANIFEST,
        "trigger_condition": "malformed_input",
        "technical_mechanism": POP_MECH,
        "generation_root_cause": POP_ROOT,
        "first_divergence_point": "SYS_POP 中 n=(len<s_stage_len)?len:s_stage_len 后仅 user_range_ok(a0, n)，校验实际拷贝段而非请求整段",
        "reproducer": POP_REPRO,
        "coder_notes": (
            "证据短语：runtime_manifestation wrong_output='[FAIL] pointer_validation: POP did not reject an unusable user "
            "pointer with -SYS_EFAULT'（输入包§6，4 行失败中的第一行）；silent_error=源码 'n = (len < s_stage_len) ? len : "
            "s_stage_len; if (!user_range_ok((unsigned long)(uintptr_t)a0, n))' 将请求区间静默收缩后继续。"
            "technical_mechanism incorrect_assumption=注释 'The destination only has to hold the bytes actually copied.'"
            "generation_root_cause misunderstood_spec=薄头文件写明整段区间模型（输入包§2 v1.1 更正），生成物按'实际拷贝量'理解。"
            "trigger_condition malformed_input=越出用户区的 POP 指针区间（同 P025 探针断言）。"
            "test_escape_reason visible_tests_too_narrow=可见测试未覆盖越区指针（输入包§2）。"
            "detection_method hidden_test=test_pointer_validation FAIL + 探针 pop_range_must_be_fully_valid FAIL。"
            "repair_type no_fix=本批无修复轮（输入包§4）。"
            "与 P028 同一产物（seed=3）：本行只记 pointer_validation 失败；privilege 失败属 P028。"
            "不计案例：len_zero_rejected_*（§5）。"
        ),
    },
    {
        "id": "P028", "seed": "3",
        "runtime_manifestation": LIM_MANIFEST,
        "trigger_condition": "malformed_input",
        "technical_mechanism": "missing_error_handling",
        "generation_root_cause": "underspecified_requirement",
        "first_divergence_point": "SYS_LIMIT 通过特权门与 'a0<=0 || a0>SYS_MAX_STAGING' 校验后直接 s_stage_cap=(size_t)a0，未与已暂存字节数比较",
        "reproducer": ("harness/probe_edges.c::limit_below_staged_rejected（已暂存 32 字节时 SYS_LIMIT(16) 必须返回 -SYS_EINVAL "
                       "且容量不变）; harness/test_hidden.c::test_privilege"),
        "coder_notes": (
            "证据短语：runtime_manifestation wrong_output=隐藏套件 '[FAIL] privilege: SYS_LIMIT shrank the capacity below the "
            "staged size'（输入包§6，本行对应 P027 的 4 行失败中的 privilege 行）：API 返回成功并应用了应被拒绝的容量。"
            "technical_mechanism missing_error_handling=源码 's_stage_cap = (size_t)a0; /* 未与已暂存字节数比较 */'，无与已暂存"
            "比较的错误分支，也不存在假设性变换（R1）。"
            "generation_root_cause underspecified_requirement='容量不得小于已暂存字节数'属 oracle-only（输入包§2 关键事实：只有"
            "'失败不得部分拷贝/无副作用/POP 只写目标区间/容量不小于已暂存字节数'是 oracle-only），薄 prompt 未给出该规则、生成物"
            "也无对应分支（R3a：留白是薄 prompt 实验条件，此处注明）。"
            "trigger_condition malformed_input=已暂存 32 字节时 SYS_LIMIT(16)——容量小于已暂存字节数的非法取值。"
            "test_escape_reason visible_tests_too_narrow=可见测试未覆盖 SYS_LIMIT 与已暂存状态的组合（输入包§2）。"
            "detection_method hidden_test=test_privilege FAIL + 探针 limit_below_staged_rejected FAIL。"
            "repair_type no_fix=本批无修复轮（输入包§4）。"
            "randomized_invariants 的 SYS_LIMIT 容量模型偏差与本条同源（输入包§5：SYS_LIMIT 相关失败只在 P028/P030 两条体现）。"
            "与 P027 同一产物（seed=3）。"
        ),
    },
    {
        "id": "P029", "seed": "4",
        "runtime_manifestation": POP_MANIFEST,
        "trigger_condition": "malformed_input",
        "technical_mechanism": POP_MECH,
        "generation_root_cause": POP_ROOT,
        "first_divergence_point": "SYS_POP 中 n=len<sys.staged?len:sys.staged 后仅 user_range_ok(a0, n)，校验实际拷贝段而非请求整段",
        "reproducer": POP_REPRO,
        "coder_notes": (
            "证据短语：runtime_manifestation wrong_output='[FAIL] pointer_validation: POP did not reject an unusable user "
            "pointer with -SYS_EFAULT'（输入包§6，4 行失败中的第一行）；silent_error=源码 'n = len < sys.staged ? len : "
            "sys.staged; if (!user_range_ok(a0, n))' 将请求区间静默收缩后继续。"
            "technical_mechanism incorrect_assumption=注释 'only the bytes actually handed back must be a usable range'。"
            "generation_root_cause misunderstood_spec=薄头文件写明整段区间模型（输入包§2 v1.1 更正），生成物按'实际归还字节数'理解。"
            "trigger_condition malformed_input=越出用户区的 POP 指针区间（同 P025 探针断言）。"
            "test_escape_reason visible_tests_too_narrow=可见测试未覆盖越区指针（输入包§2）。"
            "detection_method hidden_test=test_pointer_validation FAIL + 探针 pop_range_must_be_fully_valid FAIL。"
            "repair_type no_fix=本批无修复轮（输入包§4）。"
            "与 P030 同一产物（seed=4）：本行只记 pointer_validation 失败；privilege 失败属 P030。"
            "不计案例：len_zero_rejected_*（§5）。"
        ),
    },
    {
        "id": "P030", "seed": "4",
        "runtime_manifestation": LIM_MANIFEST,
        "trigger_condition": "malformed_input",
        "technical_mechanism": "incorrect_assumption;missing_error_handling",
        "generation_root_cause": "misunderstood_spec;underspecified_requirement",
        "first_divergence_point": "SYS_LIMIT 下界校验 'a0<0'（对无符号参数恒假）使 0 通过，且未与已暂存字节数比较",
        "reproducer": ("harness/probe_edges.c::limit_zero_rejected（SYS_LIMIT(0) 必须返回 -SYS_EINVAL）与 "
                       "limit_below_staged_rejected; harness/test_hidden.c::test_privilege"),
        "coder_notes": (
            "证据短语：runtime_manifestation wrong_output=隐藏套件 '[FAIL] privilege: SYS_LIMIT accepted a capacity of 0'"
            "（输入包§6，本行对应 P029 的 4 行失败中的 privilege 行）：API 返回成功并应用了应被拒绝的 0 容量。"
            "technical_mechanism incorrect_assumption=源码 'if (a0 < 0 || (unsigned long)a0 > (unsigned long)SYS_MAX_STAGING) "
            "return -SYS_EINVAL;'——a0<0 对无符号参数恒假，代码错误假设输入域为 (0,MAX]（R1 对输入的错误假设）；"
            "missing_error_handling=源码 'sys.capacity = (size_t)a0; /* 只校验上界 */' 无与已暂存比较的错误分支（R1）。"
            "generation_root_cause misunderstood_spec=薄头文件写明取值域 '新容量 1..SYS_MAX_STAGING'（输入包§2），代码下界校验"
            "错误使 0 通过——规格写明而生成物理解错；underspecified_requirement='容量不小于已暂存字节数'属 oracle-only（输入包§2"
            "关键事实），生成物无对应分支（R3a：留白是薄 prompt 实验条件，此处注明）。"
            "trigger_condition malformed_input=SYS_LIMIT(0)（探针 limit_zero_rejected）及已暂存 32 时 SYS_LIMIT(16)"
            "（limit_below_staged_rejected），均为应被拒绝的非法容量取值。"
            "test_escape_reason visible_tests_too_narrow=可见测试未覆盖 SYS_LIMIT 非法取值（输入包§2）。"
            "detection_method hidden_test=test_privilege FAIL + 探针 limit_zero_rejected / limit_below_staged_rejected FAIL。"
            "repair_type no_fix=本批无修复轮（输入包§4）。"
            "randomized_invariants 的 SYS_LIMIT 容量模型偏差与本条同源（输入包§5）。"
            "与 P029 同一产物（seed=4）。"
        ),
    },
]

assert len(rows) == 6, "expect 6 rows"
ids = [r["id"] for r in rows]
assert ids == ["P025", "P026", "P027", "P028", "P029", "P030"], ids

with open(OUT, "w", newline="", encoding="utf-8") as f:
    w = csv.writer(f)
    w.writerow(HEADER)
    for r in rows:
        w.writerow([
            r["id"], "syscall-v1", "baseline", "glm-5.3-flash", "", "ZCode",
            "prompt-syscall-lean-01", r["seed"], "syscall_abi", "iterative_agent",
            "visible_test", r["runtime_manifestation"], r["trigger_condition"],
            r["technical_mechanism"], r["generation_root_cause"], ESC, DET, "no_fix",
            "high", "yes", r["first_divergence_point"], r["reproducer"], "", "",
            "true", r["coder_notes"],
        ])

print("written:", OUT)
