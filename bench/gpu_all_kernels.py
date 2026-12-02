#!/usr/bin/env python3
"""Try every function in tests/programs on the GPU: emit, offline compile,
and compare CPU vs GPU results with zero/simple arguments where possible."""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")


def run(args, env=None, timeout=300):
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
        gp = os.path.join(td, "gpu_probe")
        cp = os.path.join(td, "cpu_probe")
        for out, src in ((gp, "gpu_generic_probe.c"), (cp, "cpu_generic_probe.c")):
            c = run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                     os.path.join(ROOT, "tests", src), "-L" + ROOT, "-lcfabric", "-o", out])
            if c.returncode:
                print("FAIL: probe build", c.stderr[:200]); return 1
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
                    print(f"{label:34} {'ok':6} {'FAIL':6} {'-':>10} {'-':>10} no")
                    bad += 1
                    continue
                c = run([cp, path, name], env, 60)
                g = run([gp, msl], env, 60)
                cv = c.stdout.split()[-1] if c.stdout.strip() else "-"
                gv = g.stdout.split()[1] if len(g.stdout.split()) > 1 else "-"
                ok = cv == gv and cv != "-" and cv != "ERR" and cv != "NOFN"
                print(f"{label:34} {'ok':6} {'ok':6} {cv:>10} {gv:>10} {'yes' if ok else 'no'}")
                if not ok:
                    bad += 1
        print(f"\n{total - bad}/{total} kernels fully verified")
        return 0


if __name__ == "__main__":
    sys.exit(main())
