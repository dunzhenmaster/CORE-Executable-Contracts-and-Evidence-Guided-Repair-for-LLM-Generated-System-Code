#!/usr/bin/env python3
"""Generate single-point-break variants of reference/boot.c."""
from pathlib import Path
src = (Path(__file__).resolve().parents[1] / "reference/boot.c").read_text()
variants = {}
variants["no_overlap"] = src.replace(
    "if (a0 < b1 && b0 < a1) return -BL_EOVERLAP;",
    "(void)a0; (void)a1; (void)b0; (void)b1;")
variants["partial_copy"] = src.replace(
    "    /* Validate every segment before touching memory. */",
    """    if (h->nseg > 0 && segs[0].filesz > 0)
        memcpy(mem + segs[0].vaddr, (const unsigned char *)image + segs[0].offset,
               segs[0].filesz);
    /* Validate every segment before touching memory. */""")
variants["entry_start_only"] = src.replace(
    "if ((uint64_t)h->entry >= v0 && (uint64_t)h->entry < v1) inside = 1;",
    "if ((uint64_t)h->entry == v0) inside = 1;")
variants["filesz_gt_memsz"] = src.replace(
    "if (segs[i].filesz > segs[i].memsz || segs[i].memsz == 0)",
    "if (segs[i].memsz == 0)")
variants["overlap_wrong_code"] = src.replace(
    "return -BL_EOVERLAP;", "return -BL_EINVAL;")
for name, text in variants.items():
    p = Path(__file__).resolve().parent / f"{name}.c"
    p.write_text(text)
    print("wrote", p.name, "changed" if text != src else "UNCHANGED")
