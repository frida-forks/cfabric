#!/usr/bin/env python3
"""Compile-time and code-size matrix: CFabric vs GCC vs TinyCC vs Clang.

All four compile the *same* source for the host ISA (arm64 here). Different
artefact models, so two kinds of number are reported:

  compile time
    - CFabric: in-process pipeline time (its --stats `compile=` figure, which
      excludes the ~2.4 ms process start) AND the wall time of a compile-only
      build (`--emit-only`, which emits but never executes) so it can be
      compared with the others end to end.
    - GCC / TinyCC / Clang: wall time of a full `-std=c99 -O2 -o <exe>` build, i.e.
      parse + codegen + write Mach-O, including process start.

  code size
    - CFabric: `code=` from --stats: the bytes of machine code + literal pool it
      JITs. CFabric produces no standalone executable (it is a JIT; the only
      image it writes is the bare-metal kernel).
    - GCC / TinyCC / Clang: the `__text` section of the produced executable
      (generated machine code, excluding CRT/PLT/strings), plus total file size
      for context.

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


def find_gcc():
    """A real GCC, not the /usr/bin/gcc -> clang shim macOS ships."""
    for name in ("gcc-16", "gcc-15", "gcc-14", "gcc-13", "gcc-12"):
        c = shutil.which(name)
        if c:
            return c
    for c in sorted(glob.glob("/opt/homebrew/bin/gcc-*")):
        if os.path.basename(c) in ("gcc-ar-16",):
            continue
        return c
    c = shutil.which("gcc")
    if c:
        r = run([c, "--version"])
        if "Apple clang" not in r.stdout:
            return c
    return None


TCC = find_tcc()
GCC = find_gcc()

FILES = sorted(glob.glob(os.path.join(ROOT, "tests", "programs", "*.c")))
EXAMPLES = ["raytracer", "sort_merge", "sort_quick", "sudoku", "sudoku_dlx"]
for e in EXAMPLES:
    p = os.path.join(ROOT, "examples", "c", e + ".c")
    if os.path.exists(p):
        FILES.append(p)


def run(cmd, cwd=None, timeout=120):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout)


def best_clock(cmd, runs=5, cwd=None):
    """Fastest of `runs` invocations (first run discarded as a warm-up).

    The benchmark machine is shared, so a median mostly measures whatever else
    happened to be running; the minimum is the run least disturbed by other
    load and reproduces an idle machine's median to within a few percent."""
    run(cmd, cwd=cwd)   # warm-up: cold page cache / dylib resolution
    best = float("inf")
    for _ in range(runs):
        t0 = time.perf_counter()
        r = run(cmd, cwd=cwd)
        best = min(best, (time.perf_counter() - t0) * 1000.0)
    return best, r


def text_bytes(path):
    """Exact .text/__text section size (falls back to file size)."""
    if SIZE:
        r = run([SIZE, "-m", path])
        # Xcode's ld puts code in __text; GCC's ld64 wrapper uses __text_startup
        # for the same bytes, so sum every __text* section.
        secs = re.findall(r"Section (__text\w*):\s*(\d+)", r.stdout)
        if secs:
            return sum(int(v) for _, v in secs)
        # GNU size has no -m: its default table is "text data bss dec hex file".
        r = run([SIZE, path])
        m = re.search(r"^\s*(\d+)\s+\d+\s+\d+", r.stdout, re.MULTILINE)
        if m:
            return int(m.group(1))
    return os.path.getsize(path)


def cfabric_stats(src):
    """(in-process compile us, code bytes) from --stats; runs the program (native)."""
    best_us, best_code = None, None
    for _ in range(5):
        r = run([CF, "--stats", src], cwd=ROOT)
        m = re.search(r"compile=([0-9.]+) us .*?code=(\d+) B", r.stderr)
        if not m:
            raise RuntimeError(f"no cfabric stats for {src}: {r.stderr[:300]}")
        us, code = float(m.group(1)), int(m.group(2))
        best_us = us if best_us is None else min(best_us, us)
        best_code = code
    return best_us, best_code


def fnum(v, nd=1):
    return ("%." + str(nd) + "f") % v if v == v else "-"


def fint(v):
    return "%d" % v if v == v else "-"


def fbest(vals, ref):
    ok = [v for v in vals if v == v and v > 0]
    return "%.2f×" % (ref / min(ok)) if ok and ref == ref else "-"


def main():
    quick = "--quick" in sys.argv
    files = FILES[:6] if quick else FILES
    if not os.path.exists(CF):
        print("cfabric not built")
        return 1

    rows = []
    print("Compile-time / code-size matrix (%d programs)" % len(files))
    print("  timings: fastest of 5 runs; host load %.2f %.2f %.2f" % os.getloadavg())
    print("  engines: CFabric, %s, %s, %s\n" % (
        ("GCC " + GCC) if GCC else "GCC MISSING",
        ("TinyCC " + TCC) if TCC else "TinyCC MISSING", CLANG))

    for src in files:
        name = os.path.relpath(src, ROOT)
        cf_us, cf_code = cfabric_stats(src)
        # like-for-like wall clock: compile-only, never executes the program
        cf_wall, _ = best_clock([CF, "--emit-only", src], runs=5, cwd=ROOT)

        gcc_ms = gcc_text = gcc_file = float("nan")
        if GCC:
            with tempfile.TemporaryDirectory() as td:
                out = os.path.join(td, "a.out")
                gcc_ms, r = best_clock([GCC, "-std=c99", "-O2", "-o", out, src, "-lm"], runs=5)
                if r.returncode == 0 and os.path.exists(out):
                    gcc_text = text_bytes(out)
                    gcc_file = os.path.getsize(out)

        tcc_ms = tcc_text = tcc_file = float("nan")
        if TCC:
            with tempfile.TemporaryDirectory() as td:
                out = os.path.join(td, "a.out")
                tcc_ms, r = best_clock([TCC, "-std=c99", "-o", out, src], runs=5)
                if r.returncode == 0 and os.path.exists(out):
                    tcc_text = text_bytes(out)
                    tcc_file = os.path.getsize(out)

        with tempfile.TemporaryDirectory() as td:
            out = os.path.join(td, "a.out")
            cl_ms, r = best_clock([CLANG, "-std=c99", "-O2", "-o", out, src, "-lm"], runs=5)
            cl_text = cl_file = float("nan")
            if r.returncode == 0 and os.path.exists(out):
                cl_text = text_bytes(out)
                cl_file = os.path.getsize(out)

        rows.append(dict(name=name, cf_us=cf_us, cf_code=cf_code, cf_wall=cf_wall,
                         gcc_ms=gcc_ms, gcc_text=gcc_text, gcc_file=gcc_file,
                         tcc_ms=tcc_ms, tcc_text=tcc_text, tcc_file=tcc_file,
                         cl_ms=cl_ms, cl_text=cl_text, cl_file=cl_file))
        print("  %-42s cf %6.3f ms | gcc %6.1f ms | tcc %6.1f ms | clang %6.1f ms" %
              (name, cf_wall, gcc_ms, tcc_ms, cl_ms))

    def geo(vals):
        vals = [v for v in vals if v == v and v > 0]
        return statistics.geometric_mean(vals) if vals else float("nan")

    print("\n## Compile time, milliseconds (lower is better)\n")
    print("| Program | **CFabric (pipeline)** | **CFabric (wall)** | GCC `-O2` | TinyCC | Clang `-O2` |")
    print("| :--- | ---: | ---: | ---: | ---: | ---: |")
    for r in rows:
        print("| %s | **%.3f** | **%.3f** | %s | %s | %s |" %
              (r["name"], r["cf_us"] / 1000.0, r["cf_wall"],
               fnum(r["gcc_ms"]), fnum(r["tcc_ms"]), fnum(r["cl_ms"])))
    print("| **Geometric mean** | **%.3f** | **%.3f** | **%s** | **%s** | **%s** |" %
          (geo([r["cf_us"] / 1000.0 for r in rows]), geo([r["cf_wall"] for r in rows]),
           fnum(geo([r["gcc_ms"] for r in rows])), fnum(geo([r["tcc_ms"] for r in rows])),
           fnum(geo([r["cl_ms"] for r in rows]))))

    print("\n## Generated machine code, bytes (lower is better)\n")
    print("| Program | **CFabric `code=`** | GCC `-O2` `__text` | TinyCC `__text` | Clang `-O2` `__text` | CFabric vs best |")
    print("| :--- | ---: | ---: | ---: | ---: | ---: |")
    for r in rows:
        print("| %s | **%d** | %s | %s | %s | %s |" %
              (r["name"], r["cf_code"], fint(r["gcc_text"]), fint(r["tcc_text"]),
               fint(r["cl_text"]),
               fbest([r["gcc_text"], r["tcc_text"], r["cl_text"]], r["cf_code"])))
    g_cf = geo([r["cf_code"] for r in rows])
    g_all = [geo([r[k] for r in rows]) for k in ("cf_code", "gcc_text", "tcc_text", "cl_text")]
    print("| **Geometric mean** | **%.0f** | **%.0f** | **%.0f** | **%.0f** | **%s** |" %
          (g_cf, g_all[1], g_all[2], g_all[3],
           fbest(g_all[1:], g_cf)))

    print("\n## Total executable size, bytes (GCC/TinyCC/Clang; CFabric is a JIT)\n")
    print("| Program | GCC `-O2` | TinyCC | Clang `-O2` |")
    print("| :--- | ---: | ---: | ---: |")
    for r in rows:
        print("| %s | %s | %s | %s |" %
              (r["name"], fint(r["gcc_file"]), fint(r["tcc_file"]), fint(r["cl_file"])))
    print("| **Geometric mean** | **%.0f** | **%.0f** | **%.0f** |" %
          (geo([r["gcc_file"] for r in rows]), geo([r["tcc_file"] for r in rows]),
           geo([r["cl_file"] for r in rows])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
