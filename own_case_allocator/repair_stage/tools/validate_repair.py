#!/usr/bin/env python3
"""Re-validate repaired allocator artifacts against the hidden suite.

Usage: python3 validate_repair.py run2 run3 ...
For each run: visible test, hidden default seed, rng scan 1..200, ASan/UBSan pass.
"""
import subprocess, sys, os

BASE = "/root/vibe coding生成os类代码 运行时错误 诊断与修复/own_case_allocator"
DEST = "/tmp/allocator_repair"
TESTS = ["alignment", "overlap_and_content", "realloc_semantics",
         "free_and_coalesce", "oom_and_reuse", "aligned_lifecycle", "edge_cases"]


def run(cmd, timeout=120):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


for rn in sys.argv[1:]:
    d = os.path.join(DEST, rn)
    src = os.path.join(d, "allocator.c")

    # 1. visible test
    vis = "?"
    r = run(["gcc", "-O1", "-g", "-I", d, src, os.path.join(d, "test_visible.c"),
             "-o", f"/tmp/vr_{rn}"])
    if r.returncode != 0:
        vis = "COMPILE_FAIL"
        print(rn, "visible COMPILE_FAIL:", r.stderr.strip()[-300:])
    else:
        p = run([f"/tmp/vr_{rn}"])
        vis = "PASS" if "VISIBLE TESTS PASSED" in p.stdout else "FAIL"

    # 2. hidden suite: default + rng scan
    r = run(["gcc", "-O1", "-g", f"{BASE}/harness/test_hidden.c", src, "-o", f"/tmp/hr_{rn}"])
    if r.returncode != 0:
        print(f"== {rn} == visible={vis} hidden COMPILE_FAIL: {r.stderr.strip()[-300:]}")
        continue

    fail_cnt, crash_cnt, clean = {}, {}, 0
    for s in ["default"] + [str(i) for i in range(1, 201)]:
        args = ["stdbuf", "-o0", f"/tmp/hr_{rn}"] + ([] if s == "default" else [s])
        try:
            p = run(args, timeout=20)
        except subprocess.TimeoutExpired:
            crash_cnt["TIMEOUT"] = crash_cnt.get("TIMEOUT", 0) + 1
            continue
        if p.returncode in (-11, 139):
            done = sum(1 for l in p.stdout.splitlines() if l[:6] in ("[PASS]", "[FAIL]"))
            t = TESTS[done] if done < len(TESTS) else "unknown"
            crash_cnt[t] = crash_cnt.get(t, 0) + 1
            continue
        if p.returncode == 0 and "ALL HIDDEN TESTS PASSED" in p.stdout:
            clean += 1
            continue
        for l in p.stdout.splitlines():
            if l.startswith("[FAIL]"):
                t = l.split()[1].rstrip(":")
                fail_cnt[t] = fail_cnt.get(t, 0) + 1

    print(f"== {rn} == visible={vis} clean={clean}/201 fails={fail_cnt or '{}'} crashes={crash_cnt or '{}'}")

    # 3. sanitizer pass (default seed)
    r = run(["gcc", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             "-I", d, f"{BASE}/harness/test_hidden.c", src, "-o", f"/tmp/ar_{rn}"])
    if r.returncode != 0:
        print(f"   asan COMPILE_FAIL: {r.stderr.strip()[-200:]}")
    else:
        p = run([f"/tmp/ar_{rn}"], timeout=120)
        san = [l.strip()[:160] for l in (p.stderr + p.stdout).splitlines()
               if "runtime error" in l or "ERROR: AddressSanitizer" in l]
        print(f"   asan rc={p.returncode}" + ("" if not san else " SAN: " + san[0]))
