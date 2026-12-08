#!/usr/bin/env python3
"""Run examples/c/gpu/*.c on the CPU JIT and on Apple Metal, print timings.

Each example uses __CF_GPU__ to select a per-thread body on the device and the
equivalent serial loop on the CPU; main()/I/O exist only in the CPU build.
The shared harness (bench/gpu_vs_cpu.c) times k() and a 1024-thread kernel.
"""
import glob
import re
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
THREADS = 1024


def run(args, env=None):
    e = dict(os.environ)
    if env:
        e.update(env)
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, env=e, timeout=300)


def main():
    # gpu_ppm.c is a host harness, and mandelbrot uses a globals buffer much
    # larger than the fixed harness buffer (it is checked via PPM comparison).
    skip = {"gpu_ppm.c", "mandelbrot.c"}
    examples = sorted(p for p in glob.glob(os.path.join(ROOT, "examples", "c", "gpu", "*.c"))
                      if os.path.basename(p) not in skip)
    if not os.path.exists(CF) or not shutil.which("xcrun") or not examples:
        print("SKIP: cfabric, xcrun or examples/c/gpu unavailable")
        return 0

    with tempfile.TemporaryDirectory() as td:
        exe = os.path.join(td, "bench")
        c = run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                 os.path.join(ROOT, "bench", "gpu_vs_cpu.c"),
                 "-L" + ROOT, "-lcfabric", "-o", exe])
        if c.returncode:
            print("FAIL: benchmark harness did not build")
            print(c.stderr[:300])
            return 1

        print(f"{'example':22} {'CPU output':14} {'CPU ns/call':>12} {'GPU ns/launch':>14}")
        bad = 0
        for src in examples:
            name = os.path.basename(src)
            cpu = run([CF, src])
            msl = os.path.join(td, name + ".metal")
            emit = run([CF, "--gpu=metal", src, "-o", msl])
            ok = cpu.returncode == 0 and emit.returncode == 0
            if not ok:
                print(f"{name:22} ERROR: {emit.stderr.strip()[:80]}")
                bad += 1
                continue
            out = run([exe, src, msl, str(THREADS)],
                      {"DYLD_LIBRARY_PATH": ROOT, "LD_LIBRARY_PATH": ROOT})
            if out.returncode:
                print(f"{name:22} ERROR: {out.stderr.strip()[:80]}")
                bad += 1
                continue
            fields = dict(re.findall(r"(\w+)=(\d+)", out.stdout))
            print(f"{name:22} {cpu.stdout.strip().replace(chr(10), ','):14} "
                  f"{float(fields['cpu_call_ns']):12.0f} {float(fields['gpu_call_ns']):14.0f}")
        print(f"GPU threads: {THREADS}; GPU launch includes dispatch + wait, not MSL compile")
        return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
