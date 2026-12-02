#!/usr/bin/env python3
"""π digits in fixed time windows: CPU, CPU parallel, GPU, GPU parallel.

Emits both MSL variants once, then invokes bench/pi_digits for each
(duration, mode) pair. Set PI_DURATIONS="0.1" for a quick smoke test.
"""
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
KERNEL = os.path.join(ROOT, "bench", "pi_kernel.c")
DURATIONS = os.environ.get("PI_DURATIONS", "1,10,60").split(",")
# mode, cpu threads
MODES = [("cpu", 0), ("cpu-par", 8), ("gpu", 0), ("gpu-par", 8)]
GPU_THREADS = 256


def run(args, env=None, timeout=600):
    e = dict(os.environ)
    if env:
        e.update(env)
    try:
        return subprocess.run(args, cwd=ROOT, capture_output=True, text=True,
                              env=e, timeout=timeout)
    except subprocess.TimeoutExpired:
        return None


def main():
    if not os.path.exists(CF) or not shutil.which("xcrun"):
        print("SKIP: cfabric or xcrun unavailable")
        return 0
    with tempfile.TemporaryDirectory() as td:
        smsl, pmsl = os.path.join(td, "serial.metal"), os.path.join(td, "parallel.metal")
        for out, extra in ((smsl, ["-DPI_SERIAL=1"]), (pmsl, [])):
            e = run([CF, "--gpu=metal", "--gpu-kernel=k"] + extra +
                    [KERNEL, "-o", out])
            if e.returncode:
                print("FAIL: MSL emission", e.stderr[:200]); return 1
        exe = os.path.join(td, "pi_digits")
        c = run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                 os.path.join(ROOT, "bench", "pi_digits.c"),
                 "-L" + ROOT, "-lcfabric", "-lpthread", "-o", exe])
        if c.returncode:
            print("FAIL: harness build", c.stderr[:300]); return 1
        env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
        print("=== π digits: CPU vs CPU-parallel(8) vs GPU(1) vs GPU-parallel(256) ===")
        print(f"{'seconds':>8} {'mode':12} {'hex digits':>11} {'dec equiv':>11} "
              f"{'hex/s':>12}  decimal prefix")
        prefix = ""
        for secs in DURATIONS:
            for mode, cpus in MODES:
                out = run([exe, KERNEL, smsl, pmsl, mode, secs,
                           str(cpus), str(GPU_THREADS)], env=env)
                if out is None or out.returncode:
                    print(f"{secs:>8} {mode:12} FAILED "
                          f"{(out.stderr[:120] if out else 'timeout')}")
                    continue
                f = dict(re.findall(r"(\w+)=(\S+)", out.stdout))
                digits = int(f.get("digits", "0"))
                rate = float(f.get("hex_per_s", "0"))
                prefix = f.get("prefix", prefix)
                print(f"{secs:>8} {mode:12} {digits:11d} "
                      f"{int(digits * math.log10(16.0)):11d} {rate:12.1f}  "
                      f"{prefix[:48]}")
        print("\nDigits are hexadecimal BBP digits produced in the window; "
              "'dec equiv' is digits * log10(16).")
        return 0


if __name__ == "__main__":
    sys.exit(main())
