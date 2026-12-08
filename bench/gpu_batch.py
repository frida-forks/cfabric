#!/usr/bin/env python3
"""Measure copy-based, resident, and batched invocations (Metal or HIP)."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")


def main():
    target = "hip" if "--target" in sys.argv and "hip" in sys.argv else "metal"
    if not os.path.exists(CF):
        print("SKIP: cfabric unavailable")
        return 0
    if target == "metal" and not shutil.which("xcrun"):
        print("SKIP: xcrun unavailable")
        return 0
    if target == "hip" and not os.path.exists("/dev/kfd"):
        print("SKIP: /dev/kfd unavailable")
        return 0
    with tempfile.TemporaryDirectory() as td:
        suffix = "hip" if target == "hip" else "metal"
        src = os.path.join(td, "k." + suffix)
        exe = os.path.join(td, "bench")
        r = subprocess.run([CF, "--gpu=" + target,
                            os.path.join(ROOT, "examples", "c", "gpu", "vector_update.c"),
                            "-o", src], cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            print(f"FAIL: {target} emission failed", r.stderr[:200]); return 1
        c = subprocess.run(["cc", "-std=c99", "-D_POSIX_C_SOURCE=200809L",
                            "-I" + os.path.join(ROOT, "include"),
                            os.path.join(ROOT, "bench", "gpu_batch.c"),
                            "-L" + ROOT, "-lcfabric", "-o", exe],
                           cwd=ROOT, capture_output=True, text=True)
        if c.returncode:
            print("FAIL: batch harness did not build", c.stderr[:200]); return 1
        env = dict(os.environ)
        env["DYLD_LIBRARY_PATH"] = ROOT
        env["LD_LIBRARY_PATH"] = ROOT
        if target == "hip":
            env["CF_GPU_TARGET"] = "hip"
        out = subprocess.run([exe, src], cwd=ROOT, capture_output=True, text=True,
                             env=env, timeout=300)
        if out.returncode:
            print("FAIL: batch harness failed", out.stderr[:200], out.stdout[:200]); return 1
        label = "HIP" if target == "hip" else "Metal"
        print(f"=== {label} invocation strategies (64 calls, 1024 threads) ===")
        print(out.stdout.strip())
        return 0


if __name__ == "__main__":
    sys.exit(main())
