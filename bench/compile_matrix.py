#!/usr/bin/env python3
"""Compile-time and code-size matrix: CFabric vs TinyCC vs Clang.

All three compile the *same* source for the host ISA (arm64 here). Different
artefact models, so two kinds of number are reported:

  compile time
    - CFabric: in-process pipeline time (its --stats `compile=` figure, which
      excludes the ~2.4 ms process start) AND the wall time of a cross-target
      build (`--arch=x64`, which compiles but never executes) so it can be
      compared with the others end to end.
    - TinyCC / Clang: wall time of a full `-o <exe>` build, i.e. parse + codegen
      + write Mach-O, including process start.

  code size
    - CFabric: `code=` from --stats: the bytes of machine code + literal pool it
      JITs. CFabric produces no standalone executable (it is a JIT; the only
      image it writes is the bare-metal kernel).
    - TinyCC / Clang: the `__text` section of the produced executable (generated
      machine code, excluding CRT/PLT/strings), plus total file size for context.

Usage:  python3 bench/compile_matrix.py [--quick]
"""
import glob
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

TCC_CANDIDATES = ["/tmp/tinycc/tcc", "/tmp/tcc-inst/bin/tcc", "/tmp/tcc-bench/arm64/bin/tcc"]
CLANG = shutil.which("clang") or "/usr/bin/clang"
SIZE = shutil.which("size")


def find_tcc():
    for c in TCC_CANDIDATES:
        if os.path.exists(c):
            return c
    return shutil.which("tcc")


TCC = find_tcc()

FILES = sorted(glob.glob(os.path.join(ROOT, "tests", "programs", "*.c")))
EXAMPLES = ["raytracer", "sort_merge", "sort_quick", "sudoku", "sudoku_dlx"]
for e in EXAMPLES:
    p = os.path.join(ROOT, "examples", e + ".c")
    if os.path.exists(p):
        FILES.append(p)


def run(cmd, cwd=None, timeout=120):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout)


def median_clock(cmd, runs=5, cwd=None):
    """Wall-clock median of `runs` invocations (first run discarded as a warm-up)."""
    run(cmd, cwd=cwd)   # warm-up: cold page cache / dylib resolution
    ts = []
    for _ in range(runs):
        t0 = time.perf_counter()
        r = run(cmd, cwd=cwd)
        ts.append((time.perf_counter() - t0) * 1000.0)
    return statistics.median(ts), r


def text_bytes(path):
    """Exact __text section size (falls back to file size)."""
    if SIZE:
        r = run([SIZE, "-m", path])
        m = re.search(r"Section __text:\s*(\d+)", r.stdout)
        if m:
            return int(m.group(1))
    return os.path.getsize(path)


def cfabric_stats(src):
    """(in-process compile us, code bytes) from --stats; runs the program (native)."""
    best_us, best_code = None, None
    for _ in range(3):
        r = run([CF, "--stats", src], cwd=ROOT)
        m = re.search(r"compile=([0-9.]+) us \| .*?code=(\d+) B", r.stderr)
        if not m:
            raise RuntimeError(f"no cfabric stats for {src}: {r.stderr[:300]}")
        us, code = float(m.group(1)), int(m.group(2))
        best_us = us if best_us is None else min(best_us, us)
        best_code = code
    return best_us, best_code


def main():
    quick = "--quick" in sys.argv
    files = FILES[:6] if quick else FILES
    if not os.path.exists(CF):
        print("cfabric not built")
        return 1

    rows = []
    print("Compile-time / code-size matrix (%d programs)" % len(files))
    print("  engines: CFabric, %s, %s\n" % (
        ("TinyCC " + (TCC or "MISSING")) if TCC else "TinyCC MISSING", CLANG))

    for src in files:
        name = os.path.relpath(src, ROOT)
        cf_us, cf_code = cfabric_stats(src)
        # like-for-like wall clock: cross-target build, never executes the program
        cf_wall, _ = median_clock([CF, "--arch=x64", src], runs=3, cwd=ROOT)

        tcc_ms = tcc_text = tcc_file = float("nan")
        if TCC:
            with tempfile.TemporaryDirectory() as td:
                out = os.path.join(td, "a.out")
                tcc_ms, r = median_clock([TCC, "-o", out, src], runs=3)
                if r.returncode == 0 and os.path.exists(out):
                    tcc_text = text_bytes(out)
                    tcc_file = os.path.getsize(out)

        with tempfile.TemporaryDirectory() as td:
            out = os.path.join(td, "a.out")
            cl_ms, r = median_clock([CLANG, "-O2", "-o", out, src, "-lm"], runs=3)
            cl_text = cl_file = float("nan")
            if r.returncode == 0 and os.path.exists(out):
                cl_text = text_bytes(out)
                cl_file = os.path.getsize(out)

        rows.append(dict(name=name, cf_us=cf_us, cf_code=cf_code, cf_wall=cf_wall,
                         tcc_ms=tcc_ms, tcc_text=tcc_text, tcc_file=tcc_file,
                         cl_ms=cl_ms, cl_text=cl_text, cl_file=cl_file))
        print("  %-42s cf %6.3f ms | tcc %6.1f ms | clang %6.1f ms" %
              (name, cf_wall, tcc_ms, cl_ms))

    def geo(vals):
        vals = [v for v in vals if v == v and v > 0]
        return statistics.geometric_mean(vals) if vals else float("nan")

    print("\n## Compile time, milliseconds (lower is better)\n")
    print("| Program | **CFabric (pipeline)** | **CFabric (wall, compile only)** | TinyCC | Clang `-O2` |")
    print("| :--- | ---: | ---: | ---: | ---: |")
    for r in rows:
        print("| %s | **%.3f** | **%.3f** | %.1f | %.1f |" %
              (r["name"], r["cf_us"] / 1000.0, r["cf_wall"], r["tcc_ms"], r["cl_ms"]))
    print("| **Geometric mean** | **%.3f** | **%.3f** | **%.1f** | **%.1f** |" %
          (geo([r["cf_us"] / 1000.0 for r in rows]), geo([r["cf_wall"] for r in rows]),
           geo([r["tcc_ms"] for r in rows]), geo([r["cl_ms"] for r in rows])))

    print("\n## Generated machine code, bytes (lower is better)\n")
    print("| Program | **CFabric `code=`** | TinyCC `__text` | Clang `-O2` `__text` | CFabric vs best |")
    print("| :--- | ---: | ---: | ---: | ---: |")
    for r in rows:
        best = min(v for v in (r["cf_code"], r["tcc_text"], r["cl_text"]) if v == v)
        print("| %s | **%d** | %d | %d | %.2f× |" %
              (r["name"], r["cf_code"], r["tcc_text"], r["cl_text"], r["cf_code"] / best))
    g_cf = geo([r["cf_code"] for r in rows])
    g_all = [geo([r[k] for r in rows]) for k in ("cf_code", "tcc_text", "cl_text")]
    print("| **Geometric mean** | **%.0f** | **%.0f** | **%.0f** | **%.2f×** |" %
          (g_cf, g_all[1], g_all[2], g_cf / min(g_all)))

    print("\n## Total executable size, bytes (TinyCC/Clang only; CFabric is a JIT)\n")
    print("| Program | TinyCC | Clang `-O2` | tcc/clang |")
    print("| :--- | ---: | ---: | ---: |")
    for r in rows:
        print("| %s | %d | %d | %.2f× |" % (r["name"], r["tcc_file"], r["cl_file"],
                                            r["tcc_file"] / r["cl_file"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
