#!/usr/bin/env python3
"""Compile- and execution-time comparison for a small GPU-capable kernel.

Prints native JIT compile time vs MSL emission time, and CPU vs Metal kernel
execution time. Skip cleanly when the Metal toolchain is unavailable.
The kernel is scalar/array integer work in the emitter's supported subset;
the GPU backend launches a single thread, so this is a baseline, not a
data-parallel speedup.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
KERNEL = """static int a[1024];
int k(void) {
    for (int i = 0; i < 1024; i++) a[i] = a[i] * 3 + 1;
    return a[1023];
}
"""
GPU_KERNEL = """#include <stdlib.h>
static int a[1024];
int k(void) {
    int i = (int)__cf_tid();
    if (i < 1024) a[i] = a[i] * 3 + 1;
    return a[1023];
}
"""
THREADS = 1024


def run(args, env=None):
    e = dict(os.environ)
    if env:
        e.update(env)
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, env=e, timeout=300)


def main():
    if not os.path.exists(CF) or not shutil.which("xcrun"):
        print("SKIP: cfabric or xcrun unavailable")
        return 0
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "kernel.c")
        gpu_src = os.path.join(td, "gpu_kernel.c")
        msl = os.path.join(td, "kernel.metal")
        with open(src, "w") as f:
            f.write(KERNEL)
        with open(gpu_src, "w") as f:
            f.write(GPU_KERNEL)

        t0 = time.perf_counter()
        r = run([CF, "--emit-only", src])
        cpu_compile_wall = (time.perf_counter() - t0) * 1e6
        t0 = time.perf_counter()
        g = run([CF, "--gpu=metal", gpu_src, "-o", msl])
        gpu_emit_wall = (time.perf_counter() - t0) * 1e6
        if r.returncode or g.returncode:
            print("FAIL: kernel did not compile for both targets")
            print(g.stderr[:300])
            return 1

        exe = os.path.join(td, "bench")
        c = run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                 os.path.join(ROOT, "bench", "gpu_vs_cpu.c"),
                 "-L" + ROOT, "-lcfabric", "-o", exe])
        if c.returncode:
            print("FAIL: benchmark harness did not build")
            print(c.stderr[:300])
            return 1
        out = run([exe, src, msl, str(THREADS)], {"DYLD_LIBRARY_PATH": ROOT, "LD_LIBRARY_PATH": ROOT})
        if out.returncode:
            print("FAIL: benchmark harness failed")
            print(out.stderr[:300])
            return 1

        print("=== CFabric CPU JIT vs Apple Metal (1024-element kernel) ===")
        print(f"native compile (cf_compile_ns):      {cpu_compile_wall:10.1f} us wall")
        print(f"MSL emission (CLI):                  {gpu_emit_wall:10.1f} us wall")
        print(out.stdout.strip())
        print(f"GPU threads: {THREADS} (one per array element via __cf_tid())")
        return 0


if __name__ == "__main__":
    sys.exit(main())
