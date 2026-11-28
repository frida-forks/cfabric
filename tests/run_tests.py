#!/usr/bin/env python3
"""Dual-ISA Differential Test Suite: CFabric (ARM64 & x86-64) vs clang -O2."""
import glob
import os
import platform
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROG_DIR = os.path.join(ROOT, "tests", "programs")


def run_cmd(cmd, cwd=ROOT):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=30)


def test_arch(arch_label, cfabric_cmd, clang_arch_flags):
    programs = sorted(glob.glob(os.path.join(PROG_DIR, "*.c")))
    assert programs, "No test programs found!"
    passed = 0
    failed = 0
    print(f"\n=== Differential Suite [{arch_label}] ({len(programs)} programs) ===")
    with tempfile.TemporaryDirectory() as td:
        for path in programs:
            name = os.path.basename(path)
            ref_bin = os.path.join(td, name + ".ref")
            cc_cmd = ["clang", "-O2", "-std=c99"] + clang_arch_flags + [path, "-lm", "-o", ref_bin]
            cc = run_cmd(cc_cmd)
            if cc.returncode != 0:
                print(f"  [SKIP] {name}: clang failed: {cc.stderr.strip()}")
                failed += 1
                continue

            ref_run = run_cmd((["arch", "-x86_64", ref_bin] if arch_label == "x86-64" and platform.machine() == "arm64" else [ref_bin]))
            cf_run = run_cmd(cfabric_cmd + [path])

            if cf_run.returncode == ref_run.returncode and cf_run.stdout == ref_run.stdout:
                print(f"  [PASS] {name}")
                passed += 1
            else:
                print(f"  [FAIL] {name}")
                print(f"    ref rc={ref_run.returncode} out={ref_run.stdout!r}")
                print(f"    cf  rc={cf_run.returncode} out={cf_run.stdout!r} err={cf_run.stderr!r}")
                failed += 1

    print(f"[{arch_label}] {passed}/{passed + failed} passed.")
    return failed == 0


def main():
    ok = True
    host_arch = platform.machine()
    cf_native = os.path.join(ROOT, "cfabric")

    if host_arch in ("arm64", "aarch64"):
        ok &= test_arch("ARM64", [cf_native], [])
        cf_x64 = os.path.join(ROOT, "cfabric-x64")
        if os.path.exists(cf_x64):
            ok &= test_arch("x86-64", ["arch", "-x86_64", cf_x64], ["-arch", "x86_64"])
    else:
        ok &= test_arch("x86-64", [cf_native], [])

    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
