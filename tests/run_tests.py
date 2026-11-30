#!/usr/bin/env python3
"""Differential test suite: CFabric (ARM64, x86-64 and Wasm) vs clang -O2.

    python3 tests/run_tests.py          # native targets only
    python3 tests/run_tests.py --wasm   # also compile+run every program as wasm
"""
import glob
import os
import platform
import shutil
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
    skipped = 0
    print(f"\n=== Differential Suite [{arch_label}] ({len(programs)} programs) ===")
    with tempfile.TemporaryDirectory() as td:
        for path in programs:
            name = os.path.basename(path)
            ref_bin = os.path.join(td, name + ".ref")
            cc_cmd = ["clang", "-O2", "-std=c99"] + clang_arch_flags + [path, "-lm", "-o", ref_bin]
            cc = run_cmd(cc_cmd)
            if cc.returncode != 0:
                # The oracle rejected the source: not a CFabric result either way,
                # so it must not be counted as a failure (it used to be).
                print(f"  [SKIP] {name}: clang failed: {cc.stderr.strip()}")
                skipped += 1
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

    tail = f", {skipped} skipped" if skipped else ""
    print(f"[{arch_label}] {passed}/{passed + failed} passed{tail}.")
    return failed == 0


def test_wasm():
    """Compile every differential program to wasm and diff it against clang.

    The reference is the native clang binary (same source, same C semantics);
    CFabric's module runs in Node with bench/wasm_host.js providing printf,
    malloc, qsort and friends.
    """
    programs = sorted(glob.glob(os.path.join(PROG_DIR, "*.c")))
    assert programs, "No test programs found!"
    node = shutil.which("node")
    cf = os.path.join(ROOT, "cfabric")
    if not node:
        print("[WASM] SKIP: node not found")
        return True
    if not os.path.exists(cf):
        print("[WASM] SKIP: cfabric not built")
        return True
    validate = shutil.which("wasm-validate")
    runner = os.path.join(ROOT, "bench", "wasm_run_program.js")
    passed = failed = skipped = 0
    print(f"\n=== Differential Suite [Wasm] ({len(programs)} programs) ===")
    with tempfile.TemporaryDirectory() as td:
        for path in programs:
            name = os.path.basename(path)
            ref_bin = os.path.join(td, name + ".ref")
            cc = run_cmd(["clang", "-O2", "-std=c99", path, "-lm", "-o", ref_bin])
            if cc.returncode != 0:
                print(f"  [SKIP] {name}: clang failed: {cc.stderr.strip()}")
                skipped += 1
                continue
            ref = run_cmd([ref_bin])

            wasm = os.path.join(td, name + ".wasm")
            build = run_cmd([cf, "--wasm", "-o", wasm, path])
            if build.returncode != 0:
                print(f"  [FAIL] {name}: wasm build: {build.stderr.strip()[:200]}")
                failed += 1
                continue
            if validate:
                v = run_cmd([validate, wasm])
                if v.returncode != 0:
                    print(f"  [FAIL] {name}: wasm-validate: {v.stderr.strip()[:200]}")
                    failed += 1
                    continue
            got = run_cmd([node, runner, wasm])
            if got.returncode == ref.returncode and got.stdout == ref.stdout:
                print(f"  [PASS] {name}")
                passed += 1
            else:
                print(f"  [FAIL] {name}")
                print(f"    ref rc={ref.returncode} out={ref.stdout!r}")
                print(f"    wasm rc={got.returncode} out={got.stdout!r} err={got.stderr!r}")
                failed += 1
    tail = f", {skipped} skipped" if skipped else ""
    print(f"[Wasm] {passed}/{passed + failed} passed{tail}.")
    return failed == 0


def main():
    ok = True
    host_arch = platform.machine()
    cf_native = os.path.join(ROOT, "cfabric")

    # Without an oracle there is no differential test to run.  Calling clang
    # unguarded raised FileNotFoundError and aborted the whole suite; a missing
    # toolchain is a skip, not a crash.
    if not shutil.which("clang"):
        print("[SKIP] clang not found on PATH; the differential suite needs it "
              "as the oracle.")
        sys.exit(0)

    if host_arch in ("arm64", "aarch64"):
        ok &= test_arch("ARM64", [cf_native], [])
        cf_x64 = os.path.join(ROOT, "cfabric-x64")
        if os.path.exists(cf_x64):
            ok &= test_arch("x86-64", ["arch", "-x86_64", cf_x64], ["-arch", "x86_64"])
    else:
        ok &= test_arch("x86-64", [cf_native], [])

    if "--wasm" in sys.argv[1:]:
        ok &= test_wasm()

    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
