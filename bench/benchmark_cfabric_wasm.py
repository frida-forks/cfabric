#!/usr/bin/env python3
"""CFabric-Wasm vs clang-Wasm vs native, on the same nine kernels.

Reuses the baseline harness (bench/benchmark_wasm.py) for the clang/native
sides and adds a CFabric `--wasm` column. CFabric's scalar backend uses i64
for all C integers, so the Node runner tries BigInt and falls back to Number.

Usage: python3 bench/benchmark_cfabric_wasm.py [--reps N] [--quick]
"""
import argparse
import importlib.util
import json
import os
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

spec = importlib.util.spec_from_file_location(
    "bw", os.path.join(ROOT, "bench", "benchmark_wasm.py"))
bw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bw)

CF_PRELUDE = r"""
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <math.h>
static unsigned char cf_heap[8u*1024u*1024u];
static size_t cf_heap_used;
void *malloc(size_t n) {
    size_t a = (n + 15u) & ~(size_t)15u;
    if (cf_heap_used + a > 8u*1024u*1024u) return (void *)0;
    void *p = cf_heap + cf_heap_used;
    cf_heap_used += a;
    return p;
}
void free(void *p) { (void)p; }
"""


CF_DRIVER = r'''
static volatile int cf_zero = 0;
static volatile uint64_t cf_sink = 0;

uint64_t run_batch(int n) {
    uint64_t chk = 0;
    for (int i = 0; i < n; i++) {
        cf_heap_used = 0;
        chk = bench_kernel(cf_zero);
        cf_sink = chk;
    }
    return chk;
}
'''


def build_cf_source(kernel):
    return CF_PRELUDE + "\n" + kernel + "\n" + CF_DRIVER


def compile_cf(src, out, reps=3):
    times = []
    for i in range(reps):
        t0 = time.perf_counter()
        r = subprocess.run([CF, "--wasm", "-o", out, src],
                           capture_output=True, text=True, cwd=ROOT)
        t1 = time.perf_counter()
        if r.returncode != 0:
            raise RuntimeError(r.stderr[:2000])
        if i > 0:
            times.append((t1 - t0) * 1000.0)
    return statistics.median(times), os.path.getsize(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--out", default=os.path.join(ROOT, "bench",
                                                  "wasm_cfabric_results.txt"))
    args = ap.parse_args()
    reps = 2 if args.quick else args.reps

    benchs = bw.load_benchmarks()
    arch = __import__("platform").machine()
    clang_ver = subprocess.check_output(["clang", "--version"], text=True).splitlines()[0]
    node_ver = subprocess.check_output(["node", "--version"], text=True).strip()
    lines = [
        f"CFabric-Wasm vs clang-Wasm vs native — {clang_ver} / {arch} / Node {node_ver}",
        f"generated {time.strftime('%Y-%m-%d %H:%M:%S')}  reps={reps}",
        "",
    ]
    header = (f"{'benchmark':<26} | {'native O3':>9} | {'clang-wasm':>10} | "
              f"{'CF-wasm':>7} | {'CF/clang':>8} | {'CF comp':>7} | {'CF KB':>6} | "
              f"{'clang comp':>10} | {'clang KB':>8} | checksum")
    lines += [header, "-" * len(header)]
    ratios = []
    mismatches = 0
    rows = []

    with tempfile.TemporaryDirectory() as td:
        for name, (warm, timed, kernel) in benchs.items():
            slug = "".join(c if c.isalnum() else "_" for c in name)[:40]
            bdir = os.path.join(td, slug)
            os.makedirs(bdir, exist_ok=True)

            # native clang -O3
            nsrc = os.path.join(bdir, "native.c")
            with open(nsrc, "w") as f:
                f.write(bw.build_source(kernel, False))
            nbin = os.path.join(bdir, "native")
            ncomp, _ = bw.compile_native(nsrc, nbin, ["-O3"])
            nrun = bw.run_native(nbin, warm, timed, reps)
            nchk = nrun["checksum"]

            # clang -O3 wasm32
            csrc = os.path.join(bdir, "clang.c")
            with open(csrc, "w") as f:
                f.write(bw.build_source(kernel, True))
            cwasm = os.path.join(bdir, "clang.wasm")
            ccomp, csize = bw.compile_wasm(csrc, cwasm, ["-O3"])
            crun = bw.run_wasm(cwasm, warm, timed, reps)

            # CFabric --wasm
            fsrc = os.path.join(bdir, "cf.c")
            with open(fsrc, "w") as f:
                f.write(build_cf_source(kernel))
            fwasm = os.path.join(bdir, "cf.wasm")
            fcomp, fsize = compile_cf(fsrc, fwasm)
            frun = bw.run_wasm(fwasm, warm, timed, reps)

            ratio = frun["ms_per_iter"] / max(crun["ms_per_iter"], 1e-9)
            ratios.append(ratio)
            ok = (frun["checksum"] == crun["checksum"] == nchk)
            if not ok:
                mismatches += 1
            ck = "ok" if ok else f"MISMATCH {frun['checksum']}/{crun['checksum']}/{nchk}"
            line = (f"{name:<26} | {nrun['ms_per_iter']:9.2f} | {crun['ms_per_iter']:10.2f} | "
                    f"{frun['ms_per_iter']:7.2f} | {ratio:7.2f}x | {fcomp:7.1f} | "
                    f"{fsize/1024.0:6.1f} | {ccomp:10.1f} | {csize/1024.0:8.1f} | {ck}")
            lines.append(line)
            rows.append({"name": name, "native_ms": nrun["ms_per_iter"],
                         "clang_wasm_ms": crun["ms_per_iter"],
                         "cf_wasm_ms": frun["ms_per_iter"], "ratio": ratio,
                         "cf_compile_ms": fcomp, "cf_size": fsize,
                         "clang_compile_ms": ccomp, "clang_size": csize,
                         "checksum_ok": ok, "native_compile_ms": ncomp})
            print(line, flush=True)

    gm = statistics.geometric_mean(ratios) if ratios else 1.0
    lines += ["", f"Geometric mean CF-wasm / clang-wasm: {gm:.3f}x"]
    if mismatches:
        lines.append(f"WARNING: {mismatches} checksum mismatch(es)")
    text = "\n".join(lines) + "\n"
    print("\n" + text)
    if args.out:
        with open(args.out, "w") as f:
            f.write(text)
        print(f"wrote {args.out}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
