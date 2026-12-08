#!/usr/bin/env python3
"""PGO training run: feed the instrumented compiler a representative corpus.

Used by `make pgo`. Runs the differential-suite programs and the examples
through the compiler in emit-only mode (no execution), which exercises the
whole pipeline -- preprocessor, synthesizer, optimizer, PnR and every native
emitter -- the same way real compiles do. LLVM writes the .profraw; the
Makefile merges it with llvm-profdata.

    LLVM_PROFILE_FILE=build/pgo/cfabric.profraw python3 tools/pgo_run.py
"""
import glob
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

SOURCES = sorted(glob.glob(os.path.join(ROOT, "tests", "programs", "*.c")))
for e in ("raytracer", "sort_merge", "sort_quick", "sudoku", "sudoku_dlx"):
    p = os.path.join(ROOT, "examples", "c", e + ".c")
    if os.path.exists(p):
        SOURCES.append(p)


def main():
    if not os.path.exists(CF):
        print("pgo_run: cfabric not built", file=sys.stderr)
        return 1
    bad = 0
    for src in SOURCES:
        r = subprocess.run([CF, "--emit-only", src], cwd=ROOT,
                           capture_output=True, text=True, timeout=120)
        if r.returncode != 0:
            print("pgo_run: %s failed: %s" % (src, (r.stderr or "").strip()[:160]),
                  file=sys.stderr)
            bad += 1
    # cross-arch emission and a multi-TU link round out the profile
    for src in SOURCES[:8]:
        subprocess.run([CF, "--arch=x64", "--emit-only", src], cwd=ROOT,
                       capture_output=True, text=True, timeout=120)
    for src in SOURCES[:8]:
        subprocess.run([CF, "--arch=rv64", "--emit-only", src], cwd=ROOT,
                       capture_output=True, text=True, timeout=120)
    subprocess.run([CF, "--link", "--emit-only"] + SOURCES[:6], cwd=ROOT,
                   capture_output=True, text=True, timeout=300)
    # the library API surface (api.c) in lib mode
    subprocess.run([sys.executable, "-c",
                    "import ctypes,os;"
                    "lib=ctypes.CDLL(os.path.join(os.environ['CF_ROOT'],'libcfabric.dylib'));"
                    "src=open(os.path.join(os.environ['CF_ROOT'],'tests','programs',"
                    "'01_arith_and_unsigned.c'),'rb').read();"
                    "buf=ctypes.create_string_buffer(src + b'\\x00');"
                    "lib.cf_add_symbol.argtypes=[ctypes.c_char_p,ctypes.c_void_p];"
                    "print(lib.cf_compile(ctypes.cast(buf,ctypes.c_char_p)))",
                    ], cwd=ROOT, capture_output=True, text=True, timeout=120,
                   env=dict(os.environ, CF_ROOT=ROOT))
    if bad:
        print("pgo_run: %d source(s) failed" % bad, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
