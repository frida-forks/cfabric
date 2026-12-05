#!/usr/bin/env python3
"""Where does clang -O3 vectorise and cfabric emit nothing?

This is the work list for IR-level vectorisation.  It compiles every example in
the benchmark corpus with both compilers, counts 128-bit instructions per
function, and reports the functions where clang has vector ops and cfabric has
none.  Nothing here changes state; it is the survey that decides where the
vectoriser work should go, and the thing to re-run after it lands.

    python3 tools/simd_survey.py [--dir /tmp] [--bench-prefix bm_]
"""
import argparse
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
SIMD_RE = re.compile(r"\.(2d|4s|16b|2s|4h)")
# A 128-bit load/store prints as `ldr q0, [x1]` with NO lane suffix, so the
# lane-suffix test alone silently misses every vector copy.  Match q-register
# operands as well.
QREG_RE = re.compile(r"\bq(?:[0-9]|[12][0-9]|3[01])\b")
SIMD_RE = re.compile(SIMD_RE.pattern + "|" + QREG_RE.pattern)
LABEL_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_$.]*):$")
INSN_RE = re.compile(r"^[0-9a-f]{16}\t")


def simd_per_function(obj):
    """Map label -> number of 128-bit instructions (otool -tv).

    Note: cfabric emits every core into one `lcf_code` blob with internal
    (non-symbol) labels, so for its objects this yields a single bucket holding
    the whole-file total.  clang keeps one symbol per function.  The per-function
    breakdown is therefore only meaningful on the clang side, which is the side
    that tells you *which source function* is worth targeting.
    """
    out = subprocess.run(["otool", "-tv", obj], capture_output=True, text=True).stdout
    cur, counts = None, {"<none>": 0}
    for line in out.splitlines():
        m = LABEL_RE.match(line.strip())
        if m:
            cur = m.group(1)
            counts.setdefault(cur, 0)
            continue
        if INSN_RE.match(line) and SIMD_RE.search(line):
            # Skip inline data: cfabric's OP_SWITCH_TBL jump tables live in
            # __text and decode as `udf`, literal pools as `.long`.  Neither
            # executes, so counting them would attribute data to a function.
            rest = line.split("\t", 1)[1].strip()
            if rest and not rest.split()[0].startswith(".") and rest.split()[0] != "udf":
                counts[cur or "<none>"] += 1
    counts.pop("<none>", None) if counts.get("<none>") == 0 else None
    return counts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default="/tmp", help="where the benchmark .c files live")
    ap.add_argument("--bench-prefix", default="bm_", help="filename prefix to match")
    ap.add_argument("--show", type=int, default=4, help="functions to list per row")
    args = ap.parse_args()

    if not os.path.exists(CF):
        print(f"error: {CF} not built", file=sys.stderr)
        return 2

    sources = sorted(glob.glob(os.path.join(args.dir, args.bench_prefix + "*.c")))
    if not sources:
        print(f"error: no {args.bench_prefix}*.c in {args.dir}", file=sys.stderr)
        return 2

    obj_cl = os.path.join(args.dir, "_simd_survey_clang.o")
    obj_cf = os.path.join(args.dir, "_simd_survey_cfabric.o")
    rows, total_missing = [], 0
    for src in sources:
        name = os.path.basename(src)[3:-2] if os.path.basename(src).startswith(args.bench_prefix) \
            else os.path.basename(src)[:-2]
        subprocess.run(["clang", "-O3", "-std=c99", "-c", src, "-o", obj_cl],
                       capture_output=True)
        subprocess.run([CF, "-c", "-o", obj_cf, src], capture_output=True)
        cl, cf = simd_per_function(obj_cl), simd_per_function(obj_cf)
        missing = {k: v for k, v in cl.items() if v > 0 and cf.get(k, 0) == 0}
        total_missing += sum(missing.values())
        rows.append((name, sum(cl.values()), sum(cf.values()), missing))

    print(f"{'benchmark':<28}{'clang SIMD':>11}{'cfabric':>9}   "
          f"functions where clang vectorises and we emit none")
    print("-" * 100)
    for name, tc, tf, missing in rows:
        listed = ", ".join(f"{k}({v})" for k, v in
                           sorted(missing.items(), key=lambda x: -x[1])[:args.show]) or "-"
        print(f"{name:<28}{tc:>11}{tf:>9}   {listed}")

    behind = [r for r in rows if r[3]]
    print("-" * 100)
    print(f"{len(behind)}/{len(rows)} benchmarks have functions clang vectorises and "
          f"cfabric does not ({total_missing} instructions of vector work missing)")
    for junk in (obj_cl, obj_cf):
        try:
            os.unlink(junk)
        except OSError:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
