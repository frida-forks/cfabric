#!/usr/bin/env python3
"""Try every function in tests/programs on the GPU: emit, offline compile,
and compare CPU vs GPU results. Kernels with pointer/struct arguments or
global state use a shared scenario probe so both sides see identical data."""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

# kernel -> (scenario id, extra integer arguments). See tests/unified_probe.c.
SCENARIOS = {
    "02_mux_and_ternary.c:collatz_steps": (0, ["27"]),
    "05_functions_recursion_tco.c:is_even": (0, ["10"]),
    "05_functions_recursion_tco.c:is_odd": (0, ["7"]),
    "05_functions_recursion_tco.c:gcd_tail": (0, ["48", "18"]),
    "05_functions_recursion_tco.c:sum_tail": (0, ["10", "0"]),
    "14_core_bricks_opt.c:fib": (0, ["15"]),
    "06_pointers_and_addr_taken.c:swap_i32": (1, []),
    "06_pointers_and_addr_taken.c:inc_param": (2, ["7"]),
    "07_structs_enums_typedef.c:dot3": (7, []),
    "08_floats_f32_f64_fma.c:dot_f64": (8, []),
    "08_floats_f32_f64_fma.c:dot_f32": (9, []),
    "13_c99_unions_goto_fnptr_macros.c:apply_op": (16, []),
    "13_c99_unions_goto_fnptr_macros.c:cmp_i32_asc": (3, []),
    "13_c99_unions_goto_fnptr_macros.c:next_id": (0, ["1"]),
    "14_core_bricks_opt.c:out_helper": (22, []),
    "15_simd_autovec.c:dot_i32": (17, []),
    "15_simd_autovec.c:dot_f64": (8, []),
    "15_simd_autovec.c:saxpy_f32": (19, ["2"]),
    "15_simd_autovec.c:saxpy_f64": (20, ["2"]),
    "15_simd_autovec.c:copy_overlap_test": (21, []),
    "20_unsized_local_arrays.c:sum": (10, []),
    "23_paren_lvalue_conformance.c:sum_array": (23, []),
    "23_paren_lvalue_conformance.c:get_pair": (11, []),
    "26_struct_ternary.c:use8": (4, []),
    "26_struct_ternary.c:use20": (5, []),
    "26_struct_ternary.c:pick8": (6, ["1"]),
    "27_mux_cmp_imm_alias.c:pick": (0, []),
}


def run(args, env=None, timeout=60):
    e = dict(os.environ)
    if env:
        e.update(env)
    try:
        return subprocess.run(args, cwd=ROOT, capture_output=True, text=True,
                              env=e, timeout=timeout)
    except subprocess.TimeoutExpired:
        class R:
            returncode = -99
            stdout = "TIMEOUT"
            stderr = ""
        return R()


def functions(path):
    out = []
    for line in open(path):
        m = re.match(r'^(?:static\s+)?[A-Za-z_][\w\s\*]*?\b([a-zA-Z_]\w*)\s*\([^;]*\)\s*\{', line)
        if m and m.group(1) != "main":
            out.append(m.group(1))
    return out


def main():
    if not os.path.exists(CF) or not shutil.which("xcrun"):
        print("SKIP: cfabric or xcrun unavailable")
        return 0
    with tempfile.TemporaryDirectory() as td:
        probes = {}
        for tag, src in (("gp", "gpu_generic_probe.c"),
                         ("cp", "cpu_generic_probe.c"),
                         ("up", "unified_probe.c")):
            out = os.path.join(td, tag)
            c = run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                     os.path.join(ROOT, "tests", src), "-L" + ROOT, "-lcfabric", "-o", out])
            if c.returncode:
                print("FAIL: probe build", src, c.stderr[:200]); return 1
            probes[tag] = out
        env = {"DYLD_LIBRARY_PATH": ROOT}
        print(f"{'program:kernel':34} {'emit':6} {'metal':6} {'CPU':>10} {'GPU':>10} {'ok':4}")
        bad = 0
        total = 0
        for path in sorted(glob.glob(os.path.join(ROOT, "tests", "programs", "*.c"))):
            for name in functions(path):
                total += 1
                label = os.path.basename(path) + ":" + name
                msl = os.path.join(td, "k.metal")
                e = run([CF, "--gpu=metal", "--gpu-kernel=" + name, path, "-o", msl])
                if e.returncode:
                    print(f"{label:34} {'FAIL':6} {'-':6} {'-':>10} {'-':>10} no")
                    bad += 1
                    continue
                m = run(["xcrun", "metal", "-c", msl, "-o", os.path.join(td, "k.air")])
                if m.returncode:
                    print(f"{label:34} {'ok':6} {'FAIL':6} {'-':10} {'-':10} no")
                    bad += 1
                    continue
                if label in SCENARIOS:
                    sc, extra = SCENARIOS[label]
                    c = run([probes["up"], path, "-", name, "cpu", str(sc)] + extra, env)
                    g = run([probes["up"], path, msl, name, "gpu", str(sc)] + extra, env)
                    cv = c.stdout.strip()
                    gv = g.stdout.strip()
                else:
                    c = run([probes["cp"], path, name], env)
                    g = run([probes["gp"], msl], env)
                    cv = c.stdout.split()[-1] if c.stdout.strip() else "-"
                    gv = g.stdout.split()[1] if len(g.stdout.split()) > 1 else "-"
                ok = (cv == gv and cv not in ("-", "ERR", "NOFN", "TIMEOUT"))
                print(f"{label:34} {'ok':6} {'ok':6} {cv:>10} {gv:>10} {'yes' if ok else 'no'}")
                if not ok:
                    bad += 1
        print(f"\n{total - bad}/{total} kernels fully verified")
        return 0


if __name__ == "__main__":
    sys.exit(main())
