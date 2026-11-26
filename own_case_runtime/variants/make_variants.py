#!/usr/bin/env python3
from pathlib import Path
src = (Path(__file__).resolve().parents[1] / "reference/vm.c").read_text()
variants = {}
variants["branch_absolute"] = src.replace(
    "int64_t t = (int64_t)pc + 4 + (int64_t)imm8 * 4;",
    "int64_t t = (int64_t)imm8 * 4;")
variants["no_reg_check"] = src.replace(
    "            if (rd > 7) return trap(res, VM_EBADREG, pc, steps, regs);\n", "").replace(
    "            if (rd > 7 || rs > 7) return trap(res, VM_EBADREG, pc, steps, regs);\n", "")
variants["no_mem_check"] = src.replace(
    "            if ((size_t)code[pc + 3] >= mem_len) return trap(res, VM_EFAULT, pc, steps, regs);\n", "")
variants["no_step_limit"] = src.replace(
    "        if (steps >= max_steps) return trap(res, VM_ESTEP, pc, steps, regs);\n", "")
variants["halt_pc_wrong"] = src.replace(
    "            res->pc = next;", "            res->pc = pc;")
for name, text in variants.items():
    if text == src:
        raise SystemExit(f"{name} did not change the source")
    p = Path(__file__).resolve().parent / f"{name}.c"
    p.write_text(text)
    print("wrote", p.name)
