#!/usr/bin/env python3
"""Layer 1 of the node audit: per-opcode producer/emitter/usage coverage.

    python3 tools/node_audit.py [--dir /tmp] [--bench-prefix bm_] [--json out.json]

1. PRODUCED?  Mentions of the opcode in src/ outside bitstream_* files.
2. EMITTED?   Mentions in each backend's bitstream file (existence check, not
   correctness: an op can be handled but wrong, or absent because it is lowered
   away earlier, e.g. COPY after coalescing).
3. EXERCISED?  Presence in --netlist dumps of the benchmark corpus (from
   `cmp_examples.py --gen`) and of tests/programs.  Refuses to run without a
   corpus rather than report zeros.

Output: the full inventory plus three derived lists - never-produced ops (dead
inventory candidates), produced-but-unhandled on some arch (portability gaps),
and handled/produced but never exercised (Layer-2 fuzzing targets).
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
IR_H = os.path.join(ROOT, "src", "cfabric_ir.h")

BACKENDS = {
    "arm64": "src/arch/bitstream_arm64.c",
    "x64": "src/arch/bitstream_x64.c",
    "rv64": "src/arch/bitstream_rv64.c",
    "xtensa": "src/arch/bitstream_xtensa.c",
    "wasm": "src/arch/bitstream_wasm.c",
}


def read_ops():
    """[(name, comment)] for every opcode between `enum NetOp {` and OP_COUNT.

    Most enum lines carry `/* */` trailing comments, so strip those first and
    then match the bare opcode - matching against the raw line silently dropped
    two thirds of the table.
    """
    lines = open(IR_H).read().splitlines()
    start = next(i for i, l in enumerate(lines) if "enum NetOp" in l)
    ops = []
    for line in lines[start:]:
        clean = re.sub(r"/\*.*?\*/", "", line)
        m = re.match(r"\s*(OP_[A-Z_0-9]+)\s*,?\s*$", clean)
        if m:
            c = re.search(r"/\*\s*(.*?)\s*\*/", line)
            ops.append((m.group(1), c.group(1) if c else ""))
        if "OP_COUNT" in line:
            break
    return ops


def count_in_file(path, names):
    """Occurrences of each opcode name in a source file, comments stripped."""
    try:
        text = open(path, encoding="utf-8", errors="ignore").read()
    except OSError:
        return {n: 0 for n in names}
    text = re.sub(r"//[^\n]*", "", text)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return {n: len(re.findall(r"\b%s\b" % n, text)) for n in names}


def netlist_ops(binary, src):
    """'OP_'-prefixed opcode names in `cfabric --netlist --emit-only src`.

    The netlist prints bare names (ADD), the enum carries the OP_ prefix
    (OP_ADD); the prefix is added here so callers can match the enum directly.
    """
    r = subprocess.run([binary, "--netlist", "--emit-only", src],
                       capture_output=True, text=True, cwd=ROOT)
    found = set()
    for line in (r.stderr or "").splitlines():
        m = re.match(r"^\s*w\d+\s+([A-Z_0-9]+)\b", line)
        if m:
            found.add("OP_" + m.group(1))
    return found


def main():
    ap = argparse.ArgumentParser(description="per-op producer/emitter/usage coverage")
    ap.add_argument("--dir", default="/tmp")
    ap.add_argument("--bench-prefix", default="bm_")
    ap.add_argument("--json", default="", help="write the full table here")
    args = ap.parse_args()

    ops = read_ops()
    names = [n for n, _ in ops]

    src_files = sorted(glob.glob(os.path.join(ROOT, "src", "*.c")))
    skip = {os.path.basename(v) for v in BACKENDS.values()}
    prod = {n: 0 for n in names}
    for f in src_files:
        if os.path.basename(f) in skip:
            continue
        for n, c in count_in_file(f, names).items():
            prod[n] += c

    emit = {b: count_in_file(os.path.join(ROOT, p), names)
            for b, p in BACKENDS.items()}

    sources = sorted(glob.glob(os.path.join(args.dir, args.bench_prefix + "*.c")))
    if not sources:
        print(f"error: no {args.bench_prefix}*.c in {args.dir}; "
              f"run `python3 tools/cmp_examples.py --gen` first", file=sys.stderr)
        return 2
    if not os.path.exists(CF):
        print("error: cfabric not built", file=sys.stderr)
        return 2

    bench, tests = {}, {}
    for src in sources:
        for op in netlist_ops(CF, src):
            if op in names:
                bench[op] = bench.get(op, 0) + 1
    test_sources = sorted(glob.glob(os.path.join(ROOT, "tests", "programs", "*.c")))
    for src in test_sources:
        for op in netlist_ops(CF, src):
            if op in names:
                tests[op] = tests.get(op, 0) + 1

    rows = []
    for name, comment in ops:
        rows.append({
            "op": name,
            "comment": comment,
            "produced": prod[name],
            "emitted": {b: emit[b][name] for b in BACKENDS},
            "bench_files": bench.get(name, 0),
            "test_programs": tests.get(name, 0),
        })

    hdr = f"{'opcode':<22}{'prod':>6}  " + "  ".join(f"{b:>6}" for b in BACKENDS)
    hdr += f"  {'bench':>6} {'tests':>5}"
    print(hdr)
    print("-" * len(hdr))
    for r in rows:
        e = " ".join(f"{r['emitted'][b]:>6}" for b in BACKENDS)
        print(f"{r['op']:<22}{r['produced']:>6}  {e}  {r['bench_files']:>6} {r['test_programs']:>5}")

    dead = [r["op"] for r in rows
            if r["produced"] == 0 and all(r["emitted"][b] == 0 for b in BACKENDS)]
    gaps = [(r["op"], [b for b in BACKENDS if r["emitted"][b] == 0])
            for r in rows if r["produced"] > 0 and
            any(r["emitted"][b] == 0 for b in BACKENDS)]
    # ABS is produced only by the DSP-abs path; the C ternary `x<0?-x:x` lowers
    # to NEG + MUX/BR_CMP.  COPY is coalesced before any dump runs.  VA_BASE is
    # a compile-time area marker, consumed during layout without naming a node.
    # None of the three is "unreachable" - probing them with runtime-opaque
    # (argv-derived) operands either produces their documented lowering or, for
    # SXTB/UXTB/UTOF/VMAX/POPCNT/CLZ/CTZ/ALLOCA, the op itself.
    unused = [r["op"] for r in rows
              if (r["produced"] > 0 or any(r["emitted"][b] > 0 for b in BACKENDS))
              and r["bench_files"] == 0 and r["test_programs"] == 0
              and r["op"] not in ("OP_ABS", "OP_COPY", "OP_VA_BASE")]

    print("\n--- never produced AND never handled (dead-inventory candidates) ---")
    print(" ".join(dead) or "(none)")
    print("\n--- produced but unhandled on some arch (portability gaps) ---")
    for op, missing in gaps:
        print(f"  {op}: missing on {', '.join(missing)}")
    if not gaps:
        print("  (none)")
    print(f"\n--- produced/handled but never exercised ({len(unused)} Layer-2 targets) ---")
    print(" ".join(unused) or "(none)")

    if args.json:
        with open(args.json, "w") as f:
            json.dump(rows, f, indent=1)
        print(f"\nwrote {args.json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

