#!/usr/bin/env python3
"""Doom row for the four-engine compile matrix.

Same program built by every engine: doomgeneric's engine TUs (the list in
Makefile.linuxvt, minus the platform backends) plus the headless port and the
driver, 82 translation units in total.

CFabric is a JIT: `--link ... --emit-only` compiles and links all TUs into the
slab without running the program.  GCC/TinyCC/Clang build a normal executable.

Measurement basis: every cross-engine comparison here is *wall-to-wall* -- one
process invocation per engine, including exec, dynamic loading, system-header
parsing, codegen and (for the native engines) linking.  CFabric's self-reported
"core pipeline" counter starts only once the compiler is resident, so it is
printed separately as informational and must not be compared with the wall
figures.  A one-time empty-program cost is also reported so the marginal
per-line rate (wall minus one-time cost) can be compared like for like.

Usage:
    DOOM_SRC=/path/to/doomgeneric python3 bench/doom_matrix.py
    python3 bench/doom_matrix.py --doom /path      # or pass it explicitly
"""
import argparse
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
PORT = os.path.join(ROOT, "examples", "c", "doom", "port_headless.c")
DRIVER = os.path.join(ROOT, "examples", "c", "doom", "driver.c")
DEFINES = ["-DNORMALUNIX", "-DLINUX"]
SIZE = shutil.which("size")

TCC_CANDIDATES = ["/tmp/tinycc/tcc", "/tmp/tcc-inst/bin/tcc", "/tmp/tcc-bench/arm64/bin/tcc"]


def find_tcc():
    for c in TCC_CANDIDATES:
        if os.path.exists(c):
            return c
    return shutil.which("tcc")


def find_gcc():
    for name in ("gcc-16", "gcc-15", "gcc-14", "gcc-13", "gcc-12"):
        c = shutil.which(name)
        if c:
            return c
    for c in sorted(glob.glob("/opt/homebrew/bin/gcc-*")):
        if os.path.basename(c).startswith("gcc-") and not os.path.basename(c).endswith(("-ar-16",)):
            return c
    c = shutil.which("gcc")
    if c:
        r = subprocess.run([c, "--version"], capture_output=True, text=True)
        if "Apple clang" not in r.stdout:
            return c
    return None


TCC = find_tcc()
GCC = find_gcc()
CLANG = shutil.which("clang") or "/usr/bin/clang"


def units(doom_dir):
    """The same TU rule as tools/doom_link.py."""
    mk = os.path.join(doom_dir, "Makefile.linuxvt")
    m = re.search(r"^SRC_DOOM\s*=\s*(.+)$", open(mk, errors="ignore").read(), re.M)
    if not m:
        sys.exit("no SRC_DOOM in %s" % mk)
    keep = []
    for tok in m.group(1).split():
        if not tok.endswith(".o"):
            continue
        name = tok[:-2] + ".c"
        path = os.path.join(doom_dir, name)
        if not os.path.exists(path):
            continue
        if re.match(r"^(doomgeneric_\w+|i_(sdl|allegro|win|xlib)\w*)\.c$", name):
            continue
        if re.search(r"^\s*int\s+main\s*\(", open(path, errors="ignore").read(), re.M):
            continue
        keep.append(path)
    return keep + [PORT, DRIVER]


def run(cmd, timeout=900):
    t0 = time.perf_counter()
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    return (time.perf_counter() - t0) * 1000.0, r


def timed(cmd, runs=5):
    """Fastest run; see bench/compile_matrix.py best_clock()."""
    run(cmd)                     # warm-up
    return min(run(cmd)[0] for _ in range(runs))


def text_bytes(path):
    if SIZE:
        r = subprocess.run([SIZE, "-m", path], capture_output=True, text=True)
        secs = re.findall(r"Section (__text\w*):\s*(\d+)", r.stdout)
        if secs:
            return sum(int(v) for _, v in secs)
    return os.path.getsize(path)


def fnum(v, nd=1):
    return ("%." + str(nd) + "f") % v if v == v else "-"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--doom", default=os.environ.get("DOOM_SRC", "/tmp/doomsrc2"))
    args = ap.parse_args()

    if not os.path.isdir(args.doom):
        sys.exit("set DOOM_SRC or --doom")
    if not os.path.exists(CF):
        sys.exit("cfabric not built")

    files = units(args.doom)
    total_lines = 0
    for f in files:
        try:
            total_lines += sum(1 for _ in open(f, errors="ignore"))
        except OSError:
            pass
    print("Doom matrix: %d translation units, %d physical lines, %s" %
          (len(files), total_lines, args.doom))
    print("  timings: fastest of 5 runs; host load %.2f %.2f %.2f" % os.getloadavg())
    print("  engines: CFabric, %s, %s, %s\n" % (
        ("GCC " + GCC) if GCC else "GCC MISSING",
        ("TinyCC " + TCC) if TCC else "TinyCC MISSING", CLANG))

    rows = {}

    # CFabric: compile+link only, never runs the program.
    cf_cmd = [CF, "--link", "--stats", "-I", args.doom] + DEFINES + files + ["--emit-only"]
    walls, pipes, cf_code = [], [], None
    for i in range(6):                      # first run warms the page cache
        t0 = time.perf_counter()
        r = subprocess.run(cf_cmd, capture_output=True, text=True, timeout=900)
        wall = (time.perf_counter() - t0) * 1000.0
        m = re.search(r"code=(\d+) B", r.stderr)
        t = re.search(r"compile=([0-9.]+) us", r.stderr)
        if not m or not t:
            sys.exit("no CFabric stats: " + r.stderr[:400])
        cf_code = int(m.group(1))
        if i:
            walls.append(wall)
            pipes.append(float(t.group(1)) / 1000.0)
    cf_wall = min(walls)
    cf_pipeline = min(pipes)
    rows["cfabric"] = dict(ms=cf_wall, pipe=cf_pipeline, code=cf_code,
                           exe=float("nan"), text=cf_code)

    native = [("gcc", GCC, ["-std=c99", "-O2", "-w"]),
              ("tcc", TCC, ["-std=c99", "-w"]),
              ("clang", CLANG, ["-std=c99", "-O2", "-w"])]
    for name, cc, flags in native:
        if not cc:
            rows[name] = dict(ms=float("nan"), code=float("nan"),
                              exe=float("nan"), text=float("nan"))
            continue
        with tempfile.TemporaryDirectory() as td:
            out = os.path.join(td, "doom")
            cmd = [cc] + flags + ["-I", args.doom] + DEFINES + files + ["-o", out, "-lm"]
            ms = timed(cmd, runs=3)
            exe = os.path.getsize(out) if os.path.exists(out) else float("nan")
            text = text_bytes(out) if os.path.exists(out) else float("nan")
            rows[name] = dict(ms=ms, code=text, exe=exe, text=text)

    # One-time cost: build an empty program the exact way each engine is invoked.
    fixed = {}
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "empty.c")
        with open(src, "w") as f:
            f.write("int main(void){return 0;}\n")
        fixed["cfabric"] = timed([CF, "--link", "--emit-only", src], runs=5)
        fixed["gcc"] = timed([GCC, "-std=c99", "-O2", src, "-o", os.path.join(td, "g")], runs=5) if GCC else float("nan")
        fixed["tcc"] = timed([TCC, "-std=c99", src, "-o", os.path.join(td, "t")], runs=5) if TCC else float("nan")
        fixed["clang"] = timed([CLANG, "-std=c99", "-O2", src, "-o", os.path.join(td, "c")], runs=5)

    def rate(ms, subtract=0.0):
        denom = ms - subtract
        return total_lines / denom if denom == denom and denom > 0 else float("nan")

    order = [("cfabric", "CFabric"), ("gcc", "GCC"), ("tcc", "TinyCC"),
             ("clang", "Clang")]
    print("## Doom (82 TUs, %d physical lines)\n" % total_lines)
    print("All **Wall clock** figures are wall-to-wall: one process per engine, "
          "including exec, dynamic loading, system headers, codegen and link.\n")
    print("| Metric | CFabric | GCC `-O2` | TinyCC | Clang `-O2` |")
    print("| :--- | ---: | ---: | ---: | ---: |")
    print("| **Wall clock (ms)** | **%s** | %s | %s | %s |" % tuple(
        [fnum(rows[k]["ms"]) for k, _ in order]))
    print("| **Throughput, Klps (wall)** | **%s** | %s | %s | %s |" % tuple(
        [fnum(rate(rows[k]["ms"]), 0) for k, _ in order]))
    print("| One-time cost, empty program (ms) | %s | %s | %s | %s |" % tuple(
        [fnum(fixed[k]) for k, _ in order]))
    print("| Throughput, Klps (wall − one-time) | %s | %s | %s | %s |" % tuple(
        [fnum(rate(rows[k]["ms"], fixed[k]), 0) for k, _ in order]))
    print("| CFabric core pipeline (ms) † | %s | n/a | n/a | n/a |" %
          fnum(rows["cfabric"]["pipe"]))
    print("| Generated code (B) | **%d** | %s | %s | %s |" % (
        rows["cfabric"]["code"], fnum(rows["gcc"]["code"], 0),
        fnum(rows["tcc"]["code"], 0), fnum(rows["clang"]["code"], 0)))
    print("| Executable (B) | n/a (JIT) | %s | %s | %s |" % (
        fnum(rows["gcc"]["exe"], 0), fnum(rows["tcc"]["exe"], 0),
        fnum(rows["clang"]["exe"], 0)))
    print("\n† Starts once the compiler is resident: excludes process start, "
          "dylib load and system-header work.  Informational only; do not "
          "compare it with the wall figures.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
