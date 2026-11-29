#!/usr/bin/env python3
"""WebAssembly baseline: the same C99 kernels, clang wasm32 vs native clang.

This is the "LLVM ceiling" measurement for a future CFabric Wasm backend:
  * identical kernel source to bench/benchmark_vs_clang.py;
  * native clang -O3 (dylib, in-process via ctypes);
  * clang --target=wasm32 -O2/-O3 (+ optional -msimd128), run in Node/V8;
  * checksums verified; compile latency and module size reported.

The Wasm modules are freestanding (no WASI): a bump allocator, mem* loops and
sqrt/floor builtins are provided by the harness.  Each timed call runs the
warmup + batch *inside* Wasm, so JS->Wasm call overhead is amortised away.

Usage:
    python3 bench/benchmark_wasm.py [--reps N] [--quick] [--only SUBSTR]
"""
import argparse
import importlib.util
import json
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUNNER = os.path.join(ROOT, "bench", "wasm_runner.js")

NATIVE_PRELUDE = """#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <math.h>
"""

WASM_SHIMS = r"""
#include <stdint.h>
#include <stddef.h>
#define CF_WASM_HEAP (8u * 1024u * 1024u)
static unsigned char cf_heap[CF_WASM_HEAP];
static size_t cf_heap_used;

void *malloc(size_t n) {
    size_t a = (n + 15u) & ~(size_t)15u;
    if (cf_heap_used + a > CF_WASM_HEAP) return (void *)0;
    void *p = cf_heap + cf_heap_used;
    cf_heap_used += a;
    return p;
}
void free(void *p) { (void)p; }

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}
void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) { while (n--) *d++ = *s++; }
    else { d += n; s += n; while (n--) *--d = *--s; }
    return dst;
}
void *memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}
double sqrt(double x) { return __builtin_sqrt(x); }
double floor(double x) { return __builtin_floor(x); }
double fabs(double x) { return __builtin_fabs(x); }
"""

NATIVE_MAIN = r"""
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
int main(int argc, char **argv) {
    int warm = argc > 1 ? atoi(argv[1]) : 1;
    int timed = argc > 2 ? atoi(argv[2]) : 1;
    struct timespec a, b;
    uint64_t chk = run_batch(warm);
    clock_gettime(CLOCK_MONOTONIC, &a);
    chk = run_batch(timed);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = ((double)(b.tv_sec - a.tv_sec) * 1e3 +
                 (double)(b.tv_nsec - a.tv_nsec) / 1e6) / (double)timed;
    printf("%llu %.6f\n", (unsigned long long)chk, ms);
    return 0;
}
"""

DRIVER = r"""
static volatile int cf_zero = 0;
static volatile uint64_t cf_sink = 0;

uint64_t run_batch(int n) {
    uint64_t chk = 0;
    for (int i = 0; i < n; i++) {
#ifdef CF_WASM
        cf_heap_used = 0;
#endif
        chk = bench_kernel(cf_zero);
        cf_sink = chk;
    }
    return chk;
}
#ifdef CF_WASM
__attribute__((export_name("kernel_once")))
uint64_t kernel_once(void) { cf_heap_used = 0; return bench_kernel(cf_zero); }
#endif
"""


def load_benchmarks():
    path = os.path.join(ROOT, "bench", "benchmark_vs_clang.py")
    spec = importlib.util.spec_from_file_location("bench_vs_clang", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.BENCHMARKS


def build_source(kernel, is_wasm):
    head = WASM_SHIMS if is_wasm else NATIVE_PRELUDE
    tail = DRIVER + ("" if is_wasm else NATIVE_MAIN)
    return head + "\n" + kernel + "\n" + tail


def timed_compile(cmd, reps=3):
    times = []
    for i in range(reps):
        t0 = time.perf_counter()
        r = subprocess.run(cmd, capture_output=True, text=True)
        t1 = time.perf_counter()
        if r.returncode != 0:
            raise RuntimeError(f"{' '.join(cmd)}\n{r.stderr[:2000]}")
        if i > 0:
            times.append((t1 - t0) * 1000.0)
    return statistics.median(times)


def compile_wasm(src, out, flags):
    cmd = ["clang", "--target=wasm32", "-std=c99", "-DCF_WASM",
           "-nostdlib", "-fno-builtin-memcpy", "-fno-builtin-memset",
           "-Wl,--no-entry", "-Wl,--export=run_batch", "-Wl,--export=kernel_once",
           "-Wl,--export-memory"] + flags + [src, "-o", out]
    return timed_compile(cmd), os.path.getsize(out)


def compile_native(src, out, flags):
    cmd = ["clang", "-std=c99"] + flags + [src, "-lm", "-o", out]
    return timed_compile(cmd), os.path.getsize(out)


def run_wasm(module, warmup, timed, reps):
    r = subprocess.run(["node", RUNNER, module, str(warmup), str(timed), str(reps)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(r.stderr[:2000])
    return json.loads(r.stdout.strip().splitlines()[-1])


def run_native(binpath, warmup, timed, reps):
    samples = []
    checks = set()
    for _ in range(reps):
        r = subprocess.run([binpath, str(warmup), str(timed)], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(r.stderr[:2000])
        chk, ms = r.stdout.split()
        samples.append(float(ms))
        checks.add(chk)
    samples.sort()
    return {"checksum": checks.pop() if len(checks) == 1 else "/".join(sorted(checks)),
            "ms_per_iter": samples[len(samples) // 2], "samples": samples}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--quick", action="store_true", help="fewer reps, no SIMD")
    ap.add_argument("--only", default=None)
    ap.add_argument("--out", default=os.path.join(ROOT, "bench", "wasm_results.txt"))
    args = ap.parse_args()

    reps = 2 if args.quick else args.reps
    benchs = load_benchmarks()
    names = [n for n in benchs if not args.only or args.only.lower() in n.lower()]
    if not names:
        print("no benchmarks matched", file=sys.stderr)
        return 2

    configs = [("-O2", ["-O2"]), ("-O3", ["-O3"])]
    if not args.quick:
        configs.append(("-O3+SIMD", ["-O3", "-msimd128"]))

    arch = platform.machine()
    clang_ver = subprocess.check_output(["clang", "--version"], text=True).splitlines()[0]
    node_ver = subprocess.check_output(["node", "--version"], text=True).strip()
    lines = []
    lines.append(f"WebAssembly baseline — {clang_ver} / {arch} / Node {node_ver}")
    lines.append(f"generated {time.strftime('%Y-%m-%d %H:%M:%S')}  reps={reps}")
    lines.append("")
    header = (f"{'benchmark':<26} | {'native O3':>9} | {'wasm O3':>8} | {'ratio':>6} | "
              f"{'wasm O2':>8} | {'O3+SIMD':>8} | {'size KB':>7} | {'comp ms':>7} | checksum")
    lines.append(header)
    lines.append("-" * len(header))

    ratios = []
    mismatches = 0
    rows = []
    with tempfile.TemporaryDirectory() as td:
        for name in names:
            warm, timed, kernel = benchs[name]
            slug = "".join(c if c.isalnum() else "_" for c in name)[:40]
            bdir = os.path.join(td, slug)
            os.makedirs(bdir, exist_ok=True)
            src_native = os.path.join(bdir, "native.c")
            with open(src_native, "w") as f:
                f.write(build_source(kernel, False))
            native_bin = os.path.join(bdir, "k_native")
            ncomp, nsize = compile_native(src_native, native_bin, ["-O3"])
            nrun = run_native(native_bin, warm, timed, reps)
            nchk = nrun["checksum"]

            wasm_runs = {}
            wasm_sizes = {}
            wasm_comps = {}
            src_wasm = os.path.join(bdir, "wasm.c")
            for label, flags in configs:
                with open(src_wasm, "w") as f:
                    f.write(build_source(kernel, True))
                out = os.path.join(bdir, f"k_{label.replace('+','_')}.wasm")
                cms, size = compile_wasm(src_wasm, out, flags)
                wr = run_wasm(out, warm, timed, reps)
                wasm_runs[label] = wr
                wasm_sizes[label] = size
                wasm_comps[label] = cms

            o3 = wasm_runs["-O3"]
            ratio = o3["ms_per_iter"] / max(nrun["ms_per_iter"], 1e-9)
            ratios.append(ratio)
            ok = o3["checksum"] == nchk
            if not ok:
                mismatches += 1
            ck = "ok" if ok else f"MISMATCH {o3['checksum']} vs {nchk}"
            simd = wasm_runs.get("-O3+SIMD")
            simd_s = f"{simd['ms_per_iter']:8.2f}" if simd else f"{'-':>8}"
            line = (f"{name:<26} | {nrun['ms_per_iter']:9.2f} | {o3['ms_per_iter']:8.2f} | "
                    f"{ratio:5.2f}x | {wasm_runs['-O2']['ms_per_iter']:8.2f} | {simd_s} | "
                    f"{wasm_sizes['-O3']/1024.0:7.1f} | {wasm_comps['-O3']:7.1f} | {ck}")
            lines.append(line)
            rows.append({"name": name, "native_ms": nrun["ms_per_iter"],
                         "wasm_o3_ms": o3["ms_per_iter"], "ratio": ratio,
                         "wasm_o2_ms": wasm_runs["-O2"]["ms_per_iter"],
                         "wasm_simd_ms": simd["ms_per_iter"] if simd else None,
                         "size_o3": wasm_sizes["-O3"],
                         "compile_ms_o3": wasm_comps["-O3"],
                         "native_compile_ms": ncomp, "checksum_ok": ok})
            print(line, flush=True)

    gm = 1.0
    if ratios:
        gm = statistics.geometric_mean(ratios) if hasattr(statistics, "geometric_mean") else \
            (lambda v: __import__("math").exp(sum(__import__("math").log(x) for x in v) / len(v)))(ratios)
    lines.append("")
    lines.append(f"Geometric mean wasm-O3 / native-O3: {gm:.3f}x "
                 f"({gm*100:.1f}% of native speed)")
    if mismatches:
        lines.append(f"WARNING: {mismatches} checksum mismatch(es) — see rows marked MISMATCH")
    text = "\n".join(lines) + "\n"
    print("\n" + text)
    if args.out:
        with open(args.out, "w") as f:
            f.write(text)
        print(f"wrote {args.out}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
