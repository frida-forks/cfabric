#!/usr/bin/env python3
"""Compare CPU serial, CPU --parallel and GPU execution for examples/gpu kernels."""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
CPUS = 8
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
    sources = sorted(p for p in glob.glob(os.path.join(ROOT, "examples", "gpu", "*.c"))
                     if os.path.basename(p) != "gpu_ppm.c")
    with tempfile.TemporaryDirectory() as td:
        exe = os.path.join(td, "bench")
        c = run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                 os.path.join(ROOT, "bench", "cpu_gpu_parallel.c"),
                 "-L" + ROOT, "-lcfabric", "-o", exe])
        if c.returncode:
            print("FAIL: harness did not build", c.stderr[:300]); return 1
        print(f"{'example':22} {'CPU serial':>12} {'CPU par(%d)' % CPUS:>12} "
              f"{'GPU(1024)':>12} {'serial sum':>11} {'par sum':>9}")
        bad = 0
        for src in sources:
            name = os.path.basename(src)
            msl = os.path.join(td, name + ".metal")
            e = run([CF, "--gpu=metal", src, "-o", msl])
            if e.returncode:
                print(f"{name:22} emit failed: {e.stderr[:80]}"); bad += 1; continue
            big = name == "mandelbrot.c"
            gbytes = 256 * 256 * 3 if big else 4096
            gthreads = 256 * 256 if big else THREADS
            env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
            out = run([exe, src, msl, str(CPUS), str(gbytes), str(gthreads)], env)
            if out.returncode:
                print(f"{name:22} bench failed: {out.stderr[:80]}"); bad += 1; continue
            f = dict(re.findall(r"(\w+)=(-?\d+)", out.stdout))
            print(f"{name:22} {float(f['cpu_serial_ns']):12.0f} "
                  f"{float(f['cpu_parallel_ns']):12.0f} {float(f['gpu_ns']):12.0f} "
                  f"{int(f['serial']):11d} {int(f['parallel']):9d}")
            if f["serial"] != f["parallel"]:
                print(f"  WARNING: CPU parallel result differs for {name}")
                bad += 1
        print("All times in ns per kernel call; GPU uses resident buffers (no copies).")
        return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
