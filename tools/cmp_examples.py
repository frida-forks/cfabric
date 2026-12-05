#!/usr/bin/env python3
"""Per-example A/B gate: does this compiler change actually alter codegen?

Compiles every benchmark in bench/benchmark_vs_clang.py with two compiler
binaries, compares the object files byte for byte, and reports wall clock *only
for the examples whose machine code differs*.  A timing delta on byte-identical
code is measurement noise, not a win.

That rule exists because it was broken: three "N% faster" claims in this repo's
history were noise (CHANGELOG, 2026-12-04 audit).  With 13 of 15 benchmarks
compiling to identical objects, the harness still reported up to +14.6% / -13.7%
differences, and a same-binary repeat spreads 4.7%.  Nothing here should be
quoted as a speedup unless the row says "changed".

    python3 tools/cmp_examples.py A B [--reps N] [--dir DIR] [--tol PCT]
    python3 tools/cmp_examples.py --list / --gen

A and B are compiler binaries (e.g. ./cfabric and /tmp/cfabric_before).
Exit status 1 when an example whose code changed is slower than --tol percent.
"""
import argparse
import filecmp
import importlib.util
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CACHE = os.path.join(tempfile.gettempdir(), "cf_examples")


def load_bench():
    path = os.path.join(ROOT, "bench", "benchmark_vs_clang.py")
    spec = importlib.util.spec_from_file_location("bench_vs_clang", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def generate(dirpath):
    """Write each benchmark's full C source into `dirpath`; return the paths."""
    bench = load_bench()
    os.makedirs(dirpath, exist_ok=True)
    paths = []
    for name, (w_iters, t_iters, kernel) in bench.BENCHMARKS.items():
        slug = re.sub(r"[^A-Za-z0-9]+", "_", name).strip("_")
        path = os.path.join(dirpath, "bm_%s.c" % slug)
        with open(path, "w") as f:
            f.write(bench.build_source(w_iters, t_iters, kernel))
        paths.append(path)
    return sorted(paths)


def compile_obj(binary, src, out):
    r = subprocess.run([binary, "-c", "-o", out, src], cwd=ROOT,
                       capture_output=True, text=True)
    return r.returncode == 0


def count_text_insns(out):
    """Count real instructions in disassembler output, skipping inline data.

    cfabric places `OP_SWITCH_TBL` jump tables inside __text; otool decodes those
    words as `udf`, and literal pools as `.long`.  Neither executes, so counting
    them inflates our instruction totals (~5% on a switch-heavy program such as
    Bytecode VM) while clang's jump tables live in a data section and are never
    counted.  Nothing in src/ emits a genuine `udf`, so excluding it is safe.
    Padding `nop`s are still counted: they do occupy issue slots.
    """
    n = 0
    for line in out.splitlines():
        if not re.match(r"^[0-9a-f]{8,16}\t", line):
            continue
        rest = line.split("\t", 1)[1].strip()
        if not rest:
            continue
        mnemonic = rest.split()[0]
        if mnemonic.startswith(".") or mnemonic == "udf":
            continue
        n += 1
    return n


def instr_count(path):
    """Instructions in an object, or None when no disassembler is available."""
    for cmd in (["otool", "-tv", path], ["llvm-objdump", "-d", path],
                ["objdump", "-d", path]):
        if not shutil.which(cmd[0]):
            continue
        out = subprocess.run(cmd, capture_output=True, text=True).stdout
        n = count_text_insns(out)
        if n:
            return n
    return None


def run_once(binary, src):
    r = subprocess.run([binary, src], cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        return None
    parts = r.stdout.split()
    try:
        return float(parts[1])
    except (IndexError, ValueError):
        return None


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("binaries", nargs="*", metavar="BIN")
    ap.add_argument("--reps", type=int, default=3, help="timing rounds (default 3)")
    ap.add_argument("--dir", default=CACHE, help="benchmark source cache")
    ap.add_argument("--tol", type=float, default=2.0,
                    help="fail if a changed example is slower than this (default 2%%)")
    ap.add_argument("--gen", action="store_true", help="regenerate the cached sources")
    ap.add_argument("--list", action="store_true", help="list benchmarks and exit")
    args = ap.parse_args()

    if args.list:
        for p in generate(args.dir):
            print(os.path.basename(p))
        return 0
    if len(args.binaries) != 2:
        ap.error("need two compiler binaries: A (before) and B (after)")

    cached = []
    if os.path.isdir(args.dir):
        cached = sorted(os.path.join(args.dir, n) for n in os.listdir(args.dir)
                        if n.startswith("bm_") and n.endswith(".c"))
    sources = cached if (cached and not args.gen) else generate(args.dir)

    a_bin, b_bin = args.binaries
    print("A = %s\nB = %s\n" % (a_bin, b_bin))
    print("%-30s %-13s %-12s %-16s %s" %
          ("example", "object A/B", "insns A/B", "ms A/B", "codegen"))

    changed, slower = [], []
    tmp = tempfile.mkdtemp(prefix="cmpobj_")
    for src in sources:
        name = os.path.basename(src)[3:-2]
        oa = os.path.join(tmp, "a.o")
        ob = os.path.join(tmp, "b.o")
        if not compile_obj(a_bin, src, oa) or not compile_obj(b_bin, src, ob):
            print("%-30s COMPILE ERROR" % name)
            continue
        sa, sb = os.path.getsize(oa), os.path.getsize(ob)
        ia, ib = instr_count(oa), instr_count(ob)
        ic = "%s/%s" % (ia, ib) if ia and ib else "?"
        same = sa == sb and filecmp.cmp(oa, ob, shallow=False)

        if same:
            print("%-30s %-13s %-12s %-16s identical (no timing claim)" %
                  (name, "%d/%d" % (sa, sb), ic, "-"))
            continue

        changed.append(name)
        ta, tb = [], []
        for _ in range(args.reps):
            ta.append(run_once(a_bin, src))
            tb.append(run_once(b_bin, src))
            tb.append(run_once(b_bin, src))
            ta.append(run_once(a_bin, src))
        if None in ta or None in tb:
            print("%-30s %-13s %-12s %-16s changed (run failed)" %
                  (name, "%d/%d" % (sa, sb), ic, "-"))
            continue
        ma, mb = statistics.median(ta), statistics.median(tb)
        delta = (mb - ma) / ma * 100.0 if ma else 0.0
        span = "%.2f-%.2f/%.2f-%.2f" % (min(ta), max(ta), min(tb), max(tb))
        # A median delta is only meaningful when the two samples do not overlap:
        # on this machine identical code still spreads several percent, so
        # overlapping ranges mean noise whatever the medians say.
        disjoint = max(tb) < min(ta) or max(ta) < min(tb)
        if not disjoint:
            flag = "changed, within noise (%+.1f%%)" % delta
        elif delta > args.tol:
            flag = "changed %+.1f%%  <-- SLOWER" % delta
            slower.append((name, delta))
        elif delta < -args.tol:
            flag = "changed %+.1f%%  <-- faster" % delta
        else:
            flag = "changed %+.1f%%" % delta
        print("%-30s %-13s %-12s %-16s %s" % (name, "%d/%d" % (sa, sb), ic, span, flag))

    print("\n%d/%d examples changed code; %d identical, timing ignored for those."
          % (len(changed), len(sources), len(sources) - len(changed)))
    if slower:
        print("REGRESSIONS: " + ", ".join("%s %+.1f%%" % (n, d) for n, d in slower))
        return 1
    if changed:
        print("No changed example slower than %.1f%%." % args.tol)
    return 0


if __name__ == "__main__":
    sys.exit(main())
