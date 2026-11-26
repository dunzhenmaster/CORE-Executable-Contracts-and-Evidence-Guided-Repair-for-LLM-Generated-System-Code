#!/usr/bin/env python3
from pathlib import Path
src = (Path(__file__).resolve().parents[1] / "reference/as.c").read_text()
variants = {}
variants["beqz_absolute"] = src.replace(
    "            imm = off & 0xFF;",
    "            imm = (inst[i].op == 8) ? (target & 0xFF) : (off & 0xFF);")
variants["beqz_forward_unresolved"] = src.replace(
    "for (int j = 0; j < nlab; j++)\n                if (strcmp(labels[j].name, inst[i].label) == 0) { target = labels[j].pc; break; }",
    "for (int j = 0; j < nlab; j++)\n                if ((inst[i].op != 8 || labels[j].pc <= i) && strcmp(labels[j].name, inst[i].label) == 0) { target = labels[j].pc; break; }")
variants["duplicate_last_wins"] = src.replace(
    "            for (int i = 0; i < nlab; i++)\n                if (strcmp(labels[i].name, name) == 0) return set_err(err, lineno, AS_EDUPLABEL);\n", "")
variants["bad_reg_mask"] = src.replace(
    "    if (s[1] > '7') return AS_EBADREG;\n", "")
variants["out_len_on_error"] = src.replace(
    "    if ((size_t)nic * 4 > cap) return set_err(err, 0, AS_ENOSPC);",
    "    *out_len = (size_t)nic * 4;\n    if ((size_t)nic * 4 > cap) return set_err(err, 0, AS_ENOSPC);")
for name, text in variants.items():
    if text == src:
        raise SystemExit(f"{name} did not change the source")
    p = Path(__file__).resolve().parent / f"{name}.c"
    p.write_text(text)
    print("wrote", p.name)
