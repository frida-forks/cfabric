#!/usr/bin/env python3
"""Regression tests for the static timing analysis (`--timing`).

The pass reports two numbers per IP core, in abstract latency units:

  Long  -- setup critical path (longest combinational path)
  Short -- hold proxy (shortest Flip-Flop-to-Flip-Flop path; 0 = a direct
           flop-to-flop copy)

Covered here:
  T1  corpus invariants: 0 <= Short <= Long when both are numeric
  T2  shape: a serial multiply chain is deeper than a balanced tree
  T3  determinism: two runs produce byte-identical tables
  T4  the netlist annotation (`--netlist --timing`) carries long=/short= per wire
  T5  `--timing=<ns>` scales the Fmax estimate
  T6  critical-path attribution sums to Long and names the dominant family
  T7  Work bounds Long and ILP = Work / Long (a serial chain exposes ILP ~ 1)
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

ROW = re.compile(
    r"^(?P<core>\S.*?)\s*\|\s*(?P<nodes>\d+)\s*\|\s*(?P<long>\d+)\s*\|"
    r"\s*(?P<short>\d+|-)\s*\|\s*(?P<fmax>\S+)\s*\|")


def run(args):
    return subprocess.run([CF] + args, capture_output=True, text=True, timeout=300)


def parse_timing(stderr):
    """-> {core: {"nodes", "long", "short", "fmax"}} from the --timing table."""
    rows = {}
    for line in stderr.splitlines():
        m = ROW.match(line)
        if not m:
            continue
        attrib = {}
        parts = [p.strip() for p in line.split("|")]
        if len(parts) >= 7 and parts[6] != "-":
            for tok in parts[6].split():
                fam, _, val = tok.partition("=")
                attrib[fam] = int(val)
        work = int(parts[7]) if len(parts) >= 8 else None
        ilp = float(parts[8]) if len(parts) >= 9 and parts[8] != "-" else None
        rows[m.group("core").strip()] = {
            "nodes": int(m.group("nodes")),
            "long": int(m.group("long")),
            "short": None if m.group("short") == "-" else int(m.group("short")),
            "fmax": None if m.group("fmax") == "-" else float(m.group("fmax")),
            "attrib": attrib,
            "work": work,
            "ilp": ilp,
        }
    return rows


def timing_of(source):
    r = run(["--timing", "--emit-only", "-e", source])
    assert r.returncode == 0, r
    return parse_timing(r.stderr)


def test_invariants():
    programs = sorted(
        os.path.join(ROOT, "tests", "programs", f)
        for f in os.listdir(os.path.join(ROOT, "tests", "programs"))
        if f.endswith(".c"))
    checked = 0
    for path in programs:
        r = run(["--timing", "--emit-only", path])
        assert r.returncode == 0, (path, r)
        rows = parse_timing(r.stderr)
        assert rows, ("no timing rows", path)
        for core, row in rows.items():
            assert row["long"] >= 0, (path, core, row)
            if row["short"] is not None:
                assert 0 <= row["short"] <= row["long"], (path, core, row)
            if row["fmax"] is not None:
                assert row["long"] > 0, (path, core, row)
                assert abs(row["fmax"] - 1000.0 / row["long"]) < 0.1, (path, core, row)
            # The attribution walks the same critical path Long was built from.
            assert sum(row["attrib"].values()) == row["long"], (path, core, row)
            # Work is every latency unit in the core, so it bounds Long.
            assert row["work"] is not None and row["work"] >= row["long"], (path, core, row)
            if row["long"] > 0:
                assert row["ilp"] is not None, (path, core, row)
                assert abs(row["ilp"] - row["work"] / row["long"]) < 0.01, (path, core, row)
            checked += 1
    assert checked > 0


def test_shape():
    source = """
long long chain(long long a, long long b, long long c, long long d) {
    return a * b * c * d;
}
long long balanced(long long a, long long b, long long c, long long d) {
    return a * b + c * d;
}
long long adds(long long a, long long b, long long c, long long d) {
    return a + b + c + d;
}
long long par(long long a, long long b, long long c, long long d) {
    return a / b + c / d;
}
"""
    rows = timing_of(source)
    for name in ("chain", "balanced", "adds", "par"):
        assert name in rows, (name, rows)
    assert rows["chain"]["long"] > rows["balanced"]["long"], rows
    assert rows["balanced"]["long"] > rows["adds"]["long"], rows
    # A serial chain exposes no parallelism (ILP ~ 1); two independent divides
    # overlap, so Work exceeds Long and ILP rises above 1.
    assert rows["chain"]["ilp"] < 1.1, rows
    assert rows["par"]["ilp"] > rows["chain"]["ilp"], rows


def test_attribution():
    source = """
long long divs(long long a, long long b, long long c) { return a / b / c; }
long long mul(long long a, long long b) { return a * b + a; }
"""
    rows = timing_of(source)
    assert rows["divs"]["attrib"].get("div") == rows["divs"]["long"] == 20, rows
    assert rows["mul"]["attrib"].get("mul") == rows["mul"]["long"] == 3, rows


def test_loop_carried_short_path():
    source = """
long long acc(long long n) {
    long long s = 0;
    while (n > 0) { s += n; n--; }
    return s;
}
"""
    rows = timing_of(source)
    assert "acc" in rows, rows
    assert rows["acc"]["short"] is not None, rows
    assert rows["acc"]["short"] <= rows["acc"]["long"], rows


def test_determinism():
    path = os.path.join(ROOT, "tests", "programs", "14_core_bricks_opt.c")
    a = run(["--timing", "--emit-only", path])
    b = run(["--timing", "--emit-only", path])
    assert a.returncode == 0 and b.returncode == 0
    assert a.stderr == b.stderr, "timing table is not deterministic"


def test_netlist_annotations():
    path = os.path.join(ROOT, "tests", "programs", "01_arith_and_unsigned.c")
    r = run(["--netlist", "--timing", "--emit-only", path])
    assert r.returncode == 0, r
    annotated = [line for line in r.stderr.splitlines() if "long=" in line]
    assert annotated, "no long=/short= annotations in the netlist dump"
    assert any("short=-" in line or "short=" in line for line in annotated)


def test_unit_scaling():
    path = os.path.join(ROOT, "tests", "programs", "01_arith_and_unsigned.c")
    one = parse_timing(run(["--timing=1.0", "--emit-only", path]).stderr)
    two = parse_timing(run(["--timing=2.0", "--emit-only", path]).stderr)
    core = max(one, key=lambda c: one[c]["long"])
    assert one[core]["long"] == two[core]["long"], (core, one[core], two[core])
    assert one[core]["fmax"] is not None and two[core]["fmax"] is not None
    assert abs(one[core]["fmax"] - 2.0 * two[core]["fmax"]) < 0.2, (core, one, two)


def main():
    if not os.path.exists(CF):
        print("test_timing: build the compiler first (make)", file=sys.stderr)
        return 2
    failures = 0
    for fn in (test_invariants, test_shape, test_attribution,
               test_loop_carried_short_path, test_determinism,
               test_netlist_annotations, test_unit_scaling):
        try:
            fn()
            print("  [PASS] %s" % fn.__name__)
        except AssertionError as e:
            failures += 1
            print("  [FAIL] %s: %s" % (fn.__name__, e))
    print("\n=== Static timing regressions ===")
    print("  %s (%d failures)" % ("[PASS] all timing checks" if not failures
                                 else "[FAIL] timing checks", failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
