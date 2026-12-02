#!/usr/bin/env python3
"""GPU target smoke tests: PTX/HIP source emission, flag conflicts and the
no-driver failure path.

No GPU or vendor toolchain is required: these tests only check the generated
text and that the in-process launcher fails cleanly when the driver libraries
are absent. End-to-end kernel correctness needs hardware -- see docs/gpu-targets.md.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
SRC = "int f(int a, int b){ return (a + b) * 2; } int main(void){ return f(3,4); }"


def run(args, cwd=ROOT):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, timeout=120)


def main():
    print("\n=== GPU targets (source emission only) ===")
    if not os.path.exists(CF):
        print("  [SKIP] cfabric binary not built")
        return 0
    fails = 0

    # 1. PTX text
    r = run([CF, "--gpu=cuda", "-e", SRC])
    ok = (r.returncode == 0 and ".version 7.0" in r.stdout and
          ".entry cf_k_0" in r.stdout and "ret;" in r.stdout)
    print(f"  [{'PASS' if ok else 'FAIL'}] CUDA: emits PTX with .entry kernels")
    if not ok:
        print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
        fails += 1

    # 2. HIP text
    r = run([CF, "--gpu=hip", "-e", SRC])
    ok = (r.returncode == 0 and "__global__ void cf_k_0" in r.stdout and
          "cf_args[2040]" in r.stdout and "return;" in r.stdout)
    print(f"  [{'PASS' if ok else 'FAIL'}] HIP: emits __global__ kernels")
    if not ok:
        print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
        fails += 1

    # 3. --gpu-dump and -o write the source to a file
    with tempfile.TemporaryDirectory() as td:
        path = os.path.join(td, "kernel.ptx")
        r = run([CF, "--gpu=cuda", "--gpu-dump=" + path, "-e", SRC])
        ok = r.returncode == 0 and os.path.exists(path) and ".entry" in open(path).read()
        print(f"  [{'PASS' if ok else 'FAIL'}] --gpu-dump writes the source file")
        if not ok:
            print(f"         rc={r.returncode} err={r.stderr.strip()[:200]}")
            fails += 1

    # 4. Unsupported ops are diagnosed, never silently dropped
    r = run([CF, "--gpu=cuda", "-e", "double f(double x){ return x * 2.0; } "
            "int main(void){ return 0; }"])
    ok = r.returncode != 0 and "not supported yet" in r.stderr
    print(f"  [{'PASS' if ok else 'FAIL'}] unsupported ops produce a clear diagnostic")
    if not ok:
        print(f"         rc={r.returncode} err={r.stderr.strip()[:200]}")
        fails += 1

    # 5. Output-mode conflicts
    for extra, why in ((["--link"], "--link"), (["--parallel"], "--parallel"),
                       (["--exe"], "--exe")):
        r = run([CF, "--gpu=cuda", *extra, "-e", SRC])
        ok = r.returncode != 0
        print(f"  [{'PASS' if ok else 'FAIL'}] GPU target rejects {why}")
        if not ok:
            fails += 1

    # 6. Launcher fails cleanly without vendor drivers
    fixture = os.path.join(ROOT, "tests", "gpu_launch_probe.c")
    if os.path.exists(fixture):
        lib = "libcfabric.dylib" if sys.platform == "darwin" else "libcfabric.so"
        with tempfile.TemporaryDirectory() as td:
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 fixture, "-L" + ROOT, "-l" + (lib.split(".")[0][3:]),
                                 "-o", exe], cwd=ROOT, capture_output=True, text=True)
            if cc.returncode == 0:
                env = dict(os.environ)
                env["DYLD_LIBRARY_PATH"] = ROOT
                env["LD_LIBRARY_PATH"] = ROOT
                r = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True,
                                   env=env, timeout=60)
                ok = r.returncode == 0 and "cf_gpu_launch rc=-1" in r.stdout
                print(f"  [{'PASS' if ok else 'FAIL'}] missing driver yields rc=-1 with a diagnostic")
                if not ok:
                    print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] launcher probe could not be compiled")

    if fails:
        print(f"\n{fails} GPU target test(s) FAILED")
        return 1
    print("  all GPU target tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
