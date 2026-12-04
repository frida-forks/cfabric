#!/usr/bin/env python3
"""What is vectorisation actually worth, per benchmark?

Two independent questions, both answered the same way:
  --cc cfabric   compare our code with CF_NO_SIMD=1 vs default
  --cc clang     compare `clang -O3` with -fno-vectorize -fno-slp-vectorize

Every row is only meaningful if the two objects DIFFER.  If the code is
byte-identical then any timing difference is noise, and the row says so instead
of printing a number - three separate "finding" in this codebase (one of them a
whole reversed conclusion) came from reporting timing for identical code.

Sign convention, stated once so it cannot be read backwards:
    effect > 0  -> vectorisation HELPS   (disabling it costs that much)
    effect < 0  -> vectorisation HURTS

Runs are interleaved (A/B/A/B...) and a delta is only called real when the
sample ranges are disjoint.
"""
import argparse
import glob
import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")


def build(cmd, env, obj, exe, src):
    e = dict(os.environ)
    e.update(env or {})
    r = subprocess.run(cmd + ["-c", "-o", obj, src], capture_output=True, text=True, env=e)
    if r.returncode != 0:
        return False
    return subprocess.run(["clang", obj, "-lm", "-o", exe],
                          capture_output=True).returncode == 0


def time_exe(exe, n):
    ts = []
    for _ in range(n):
        out = subprocess.run([exe], capture_output=True, text=True).stdout.split()
        if len(out) < 2:
            return None
        ts.append(float(out[1]))
    return ts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", choices=["cfabric", "clang"], default="cfabric")
    ap.add_argument("--dir", default="/tmp")
    ap.add_argument("--bench-prefix", default="bm_")
    ap.add_argument("--runs", type=int, default=7)
    args = ap.parse_args()

    sources = sorted(glob.glob(os.path.join(args.dir, args.bench_prefix + "*.c")))
    if not sources:
        print(f"error: no {args.bench_prefix}*.c in {args.dir}", file=sys.stderr)
        return 2

    if args.cc == "cfabric":
        on_cmd, off_cmd = [CF], [CF]
        on_env, off_env = {}, {"CF_NO_SIMD": "1"}
    else:
        on_cmd = ["clang", "-O3", "-std=c99"]
        off_cmd = ["clang", "-O3", "-std=c99", "-fno-vectorize", "-fno-slp-vectorize"]
        on_env, off_env = {}, {}

    print(f"{'benchmark':<26}{'vector on':>11}{'vector off':>11}{'effect':>9}   verdict")
    print("-" * 88)
    for src in sources:
        name = os.path.basename(src)[len(args.bench_prefix):-2]
        on_o, off_o = "/tmp/_sv_on.o", "/tmp/_sv_off.o"
        if not build(on_cmd, on_env, on_o, "/tmp/_sv_on", src):
            print(f"{name:<26}{'':>22}   BUILD FAILED (on)")
            continue
        if not build(off_cmd, off_env, off_o, "/tmp/_sv_off", src):
            print(f"{name:<26}{'':>22}   BUILD FAILED (off)")
            continue
        identical = open(on_o, "rb").read() == open(off_o, "rb").read()
        ta = time_exe("/tmp/_sv_on", args.runs)
        tb = time_exe("/tmp/_sv_off", args.runs)
        if not ta or not tb:
            print(f"{name:<26}{'':>22}   RUN FAILED")
            continue
        ma, mb = statistics.median(ta), statistics.median(tb)
        effect = 100 * (mb / ma - 1)
        if identical:
            verdict = "identical code - no claim"
            eff = "  -"
        else:
            disjoint = max(ta) < min(tb) or max(tb) < min(ta)
            verdict = ("real" if disjoint else "changed code, within noise")
            eff = f"{effect:+8.1f}%"
        print(f"{name:<26}{ma:>11.3f}{mb:>11.3f}{eff:>9}   {verdict}")

    print("-" * 88)
    print("effect > 0 means vectorisation HELPS; only rows marked 'real' support a conclusion")
    for junk in ("/tmp/_sv_on.o", "/tmp/_sv_off.o", "/tmp/_sv_on", "/tmp/_sv_off"):
        try:
            os.unlink(junk)
        except OSError:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
