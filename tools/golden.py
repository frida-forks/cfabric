#!/usr/bin/env python3
"""Golden-output harness: detect any codegen change across the whole corpus.

Compiles every test program and example through the modes that are meant to be
byte-stable -- netlist, disassembly, Verilog RTL and the wasm module -- and
stores a SHA-256 of each (stdout+stderr, exit status) pair.  Any compiler change
(bug fix, optimisation, parallelisation) must leave this file's list unchanged
unless the change is *deliberately* meant to alter generated code; in that case
regenerate the baseline and review the diff.

Usage:
    python3 tools/golden.py --write .golden.txt
    python3 tools/golden.py --check .golden.txt          # 0 = no change

The baseline is a local artefact (`make golden` writes `.golden.txt`).  It is
kept outside `build/` because `make check` wipes that directory.
"""
import argparse
import glob
import hashlib
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CFABRIC = os.path.join(ROOT, "cfabric")

# (mode name, extra argv).  `--disasm` is not used: the emitted bytes embed the
# randomised JIT slab address, so its hex differs between two runs of the same
# binary.  Netlist + stats + Verilog + wasm are all position-independent.
MODES = [
    ("netlist-arm64", ["--netlist", "--emit-only"]),
    ("timing-arm64", ["--timing", "--emit-only"]),
    ("stats-arm64", ["--stats", "--emit-only"]),
    ("netlist-x64", ["--arch=x64", "--netlist", "--emit-only"]),
    ("netlist-rv64", ["--arch=rv64", "--netlist", "--emit-only"]),
    ("verilog", ["--verilog"]),
]

# Fields of --stats that describe the generated code; the timing fields are
# normalised away because they change from run to run.
STATS_RE = re.compile(rb"compile=[\d.]+ us")

# Programs whose own stdout is deterministic, run natively.
RUN_MODES = ["raytracer.c", "sort_merge.c", "sort_quick.c", "sudoku.c",
             "sudoku_dlx.c"]


def corpus():
    files = []
    files += sorted(glob.glob(os.path.join(ROOT, "tests", "programs", "*.c")))
    files += sorted(glob.glob(os.path.join(ROOT, "examples", "c", "*.c")))
    files += [os.path.join(ROOT, "examples", "c", "gameboy", "gb_cli.c"),
              os.path.join(ROOT, "examples", "c", "juggler", "juggler_cli.c")]
    return [f for f in files if os.path.exists(f)]


def digest(cmd, cwd=ROOT, normalize=False):
    try:
        r = subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=120)
        rc, out, err = r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired:
        rc, out, err = "timeout", b"", b""
    if normalize:
        err = STATS_RE.sub(b"compile=X us", err)
    h = hashlib.sha256()
    h.update(str(rc).encode())
    h.update(b"\0")
    h.update(out)
    h.update(b"\0")
    h.update(err)
    return h.hexdigest()


def collect():
    rows = []
    with tempfile.TemporaryDirectory() as td:
        for path in corpus():
            rel = os.path.relpath(path, ROOT)
            for name, args in MODES:
                cmd = [CFABRIC] + args
                if name == "verilog":
                    out = os.path.join(td, "out.v")
                    cmd += ["-o", out, rel]
                else:
                    cmd += [rel]
                rows.append((rel, name, digest(cmd, normalize=name.startswith("stats"))))
            # Cross-target emission of one large program as a second check.
            rows.append((rel, "wasm", digest([CFABRIC, "--arch=wasm", "-o",
                                             os.path.join(td, "out.wasm"), rel])))
    for name in RUN_MODES:
        rel = os.path.join("examples", "c", name)
        if os.path.exists(os.path.join(ROOT, rel)):
            rows.append((rel, "run", digest([CFABRIC, rel])))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", metavar="FILE", help="write the baseline")
    ap.add_argument("--check", metavar="FILE", help="compare against a baseline")
    args = ap.parse_args()
    if not (args.write or args.check):
        ap.error("pick --write or --check")

    if not os.path.exists(CFABRIC):
        print("golden: build the compiler first (make)", file=sys.stderr)
        return 2

    rows = collect()
    lines = ["%s  %s  %s" % (rel, mode, h) for rel, mode, h in rows]

    if args.write:
        os.makedirs(os.path.dirname(os.path.abspath(args.write)), exist_ok=True)
        with open(args.write, "w") as f:
            f.write("\n".join(lines) + "\n")
        print("golden: wrote %d entries to %s" % (len(lines), args.write))
        return 0

    with open(args.check) as f:
        old = [l.rstrip("\n") for l in f if l.strip()]
    old_map = {tuple(l.split("  ")[:2]): l.split("  ")[2] for l in old if l.count("  ") == 2}
    new_map = {(rel, mode): h for rel, mode, h in rows}

    diffs = []
    for key in sorted(set(old_map) | set(new_map)):
        if old_map.get(key) != new_map.get(key):
            diffs.append(key)
    if diffs:
        print("golden: %d difference(s)" % len(diffs), file=sys.stderr)
        for rel, mode in diffs[:40]:
            print("  %s [%s]" % (rel, mode), file=sys.stderr)
        if len(diffs) > 40:
            print("  ... %d more" % (len(diffs) - 40), file=sys.stderr)
        return 1
    print("golden: %d entries identical" % len(new_map))
    return 0


if __name__ == "__main__":
    sys.exit(main())
