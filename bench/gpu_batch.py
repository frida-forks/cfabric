#!/usr/bin/env python3
"""Measure copy-based, resident, and batched Metal invocations."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")


def main():
    if not os.path.exists(CF) or not shutil.which("xcrun"):
        print("SKIP: cfabric or xcrun unavailable")
        return 0
    with tempfile.TemporaryDirectory() as td:
        msl = os.path.join(td, "k.metal")
        exe = os.path.join(td, "bench")
        r = subprocess.run([CF, "--gpu=metal", os.path.join(ROOT, "examples", "gpu", "vector_update.c"),
                            "-o", msl], cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            print("FAIL: MSL emission failed", r.stderr[:200]); return 1
        c = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                            os.path.join(ROOT, "bench", "gpu_batch.c"),
                            "-L" + ROOT, "-lcfabric", "-o", exe],
                           cwd=ROOT, capture_output=True, text=True)
        if c.returncode:
            print("FAIL: batch harness did not build", c.stderr[:200]); return 1
        env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
        out = subprocess.run([exe, msl], cwd=ROOT, capture_output=True, text=True,
                             env=env, timeout=300)
        if out.returncode:
            print("FAIL: batch harness failed", out.stderr[:200], out.stdout[:200]); return 1
        print("=== Metal invocation strategies (64 calls, 1024 threads) ===")
        print(out.stdout.strip())
        return 0


if __name__ == "__main__":
    sys.exit(main())
