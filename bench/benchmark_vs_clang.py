#!/usr/bin/env python3
"""Reproducible Dual-ISA Benchmarks: CFabric vs TinyCC (tcc) vs Clang (-O0, -O2, -O3).
Measures pure in-process execution time (via CLOCK_MONOTONIC / mach_absolute_time inside C,
or CFabric's built-in nanosecond timer) AND compile latency on both ARM64 and x86-64.
"""
import os
import platform
import re
import shutil
import statistics
import subprocess
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF_ARM = os.path.join(ROOT, "cfabric")
CF_X64 = os.path.join(ROOT, "cfabric-x64")

# Self-timed C benchmarks (report pure compute ms via clock_gettime inside main,
# so clang/tcc/CFabric execution times are 100% free of process-spawn noise!)
TIMER_PRELUDE = """
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#ifdef __CFABRIC__
static void bench_start(void) {}
static void bench_end(uint64_t chk) { printf("%llu\\n", (unsigned long long)chk); }
#else
#include <time.h>
static double _bench_t0;
static double _now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
static void bench_start(void) { _bench_t0 = _now_ms(); }
static void bench_end(uint64_t chk) {
    double t1 = _now_ms();
    printf("%llu %.4f\\n", (unsigned long long)chk, t1 - _bench_t0);
}
#endif
"""

BENCHMARKS = {
    "Mandelbrot 240x160": TIMER_PRELUDE + """
static int mandel_iter(int64_t cx, int64_t cy) {
    int64_t zx = 0, zy = 0;
    for (int i = 0; i < 64; i++) {
        int64_t zx2 = (zx * zx) >> 10;
        int64_t zy2 = (zy * zy) >> 10;
        if (zx2 + zy2 > 4096) return i;
        int64_t nzy = ((zx * zy) >> 9) + cy;
        zx = zx2 - zy2 + cx;
        zy = nzy;
    }
    return 64;
}
int main(void) {
    bench_start();
    int64_t total = 0;
    for (int py = 0; py < 160; py++) {
        int64_t cy = -1280 + py * 16;
        for (int px = 0; px < 240; px++) {
            int64_t cx = -2304 + px * 14;
            total += mandel_iter(cx, cy);
        }
    }
    bench_end(total);
    return 0;
}
""",
    "Collatz 1..100k": TIMER_PRELUDE + """
int main(void) {
    bench_start();
    int64_t total = 0;
    for (int64_t n = 1; n <= 100000; n++) {
        int64_t x = n;
        while (x != 1) {
            if ((x & 1) == 0) x = x >> 1;
            else              x = 3 * x + 1;
            total++;
        }
    }
    bench_end(total);
    return 0;
}
""",
    "Prime Sieve N=1M": TIMER_PRELUDE + """
int main(void) {
    bench_start();
    int n = 1000000;
    uint8_t *p = (uint8_t *)malloc((size_t)n);
    for (int i = 0; i < n; i++) p[i] = 1;
    p[0] = 0; p[1] = 0;
    for (int i = 2; i * i < n; i++) {
        if (p[i]) {
            for (int m = i * i; m < n; m += i) p[m] = 0;
        }
    }
    int64_t cnt = 0;
    for (int i = 0; i < n; i++) cnt += p[i];
    free(p);
    bench_end(cnt);
    return 0;
}
""",
    "fib(35)": TIMER_PRELUDE + """
int fib(int n) {
    if (n <= 1) return n;
    return fib(n - 1) + fib(n - 2);
}
int main(void) {
    bench_start();
    int r = fib(35);
    bench_end(r);
    return 0;
}
""",
    "Raytracer 320x200 (f64)": TIMER_PRELUDE + """
typedef struct { double cx, cy, cz, r, cr, cg, cb, refl; } Sphere;
static Sphere g_spheres[3];
static double clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }
static int trace_hit(double ox, double oy, double oz,
                     double dx, double dy, double dz,
                     double *out_t, int *out_id) {
    double best_t = 1e9;
    int best_id = -1;
    if (dy < -1e-6) {
        double tf = (-1.0 - oy) / dy;
        if (tf > 1e-4 && tf < best_t) { best_t = tf; best_id = 100; }
    }
    for (int i = 0; i < 3; i++) {
        double rx = ox - g_spheres[i].cx;
        double ry = oy - g_spheres[i].cy;
        double rz = oz - g_spheres[i].cz;
        double b  = rx * dx + ry * dy + rz * dz;
        double c  = rx * rx + ry * ry + rz * rz - g_spheres[i].r * g_spheres[i].r;
        double disc = b * b - c;
        if (disc > 0.0) {
            double t = -b - sqrt(disc);
            if (t > 1e-4 && t < best_t) { best_t = t; best_id = i; }
        }
    }
    *out_t = best_t; *out_id = best_id;
    return best_id >= 0;
}
static void shade(double ox, double oy, double oz,
                  double dx, double dy, double dz,
                  int depth, double *rr, double *rg, double *rb) {
    double t = 0.0; int id = -1;
    if (!trace_hit(ox, oy, oz, dx, dy, dz, &t, &id)) {
        double k = clamp01(0.5 * (dy + 1.0));
        *rr = (1.0 - k) * 0.90 + k * 0.35;
        *rg = (1.0 - k) * 0.95 + k * 0.55;
        *rb = (1.0 - k) * 1.00 + k * 0.95;
        return;
    }
    double hx = ox + dx * t, hy = oy + dy * t, hz = oz + dz * t;
    double nx, ny, nz, br, bg, bb, refl;
    if (id == 100) {
        nx = 0.0; ny = 1.0; nz = 0.0;
        int chk = ((int)floor(hx) + (int)floor(hz)) & 1;
        if (chk) { br = 0.85; bg = 0.85; bb = 0.85; }
        else     { br = 0.15; bg = 0.15; bb = 0.18; }
        refl = 0.25;
    } else {
        double invr = 1.0 / g_spheres[id].r;
        nx = (hx - g_spheres[id].cx) * invr;
        ny = (hy - g_spheres[id].cy) * invr;
        nz = (hz - g_spheres[id].cz) * invr;
        br = g_spheres[id].cr; bg = g_spheres[id].cg; bb = g_spheres[id].cb; refl = g_spheres[id].refl;
    }
    double lx = -0.577350269, ly = 0.577350269, lz = -0.577350269;
    double st = 0.0; int sid = -1;
    int in_shadow = trace_hit(hx + nx * 1e-4, hy + ny * 1e-4, hz + nz * 1e-4, lx, ly, lz, &st, &sid);
    double diff = clamp01(nx * lx + ny * ly + nz * lz);
    double spec = 0.0;
    if (!in_shadow && diff > 0.0) {
        double hvx = lx - dx, hvy = ly - dy, hvz = lz - dz;
        double hlen = sqrt(hvx * hvx + hvy * hvy + hvz * hvz);
        double ndh = clamp01((nx * hvx + ny * hvy + nz * hvz) / hlen);
        double p2 = ndh * ndh; double p4 = p2 * p2; double p8 = p4 * p4; double p16 = p8 * p8;
        spec = p16 * p16 * 0.6;
    }
    if (in_shadow) diff = 0.0;
    double lr = br * (0.14 + 0.86 * diff) + spec;
    double lg = bg * (0.14 + 0.86 * diff) + spec;
    double lb = bb * (0.14 + 0.86 * diff) + spec;
    if (depth > 0 && refl > 0.0) {
        double dn = dx * nx + dy * ny + dz * nz;
        double fr = 0.0, fg = 0.0, fb = 0.0;
        shade(hx + nx * 1e-4, hy + ny * 1e-4, hz + nz * 1e-4,
              dx - 2.0 * dn * nx, dy - 2.0 * dn * ny, dz - 2.0 * dn * nz,
              depth - 1, &fr, &fg, &fb);
        double k = 1.0 - refl;
        lr = lr * k + fr * refl; lg = lg * k + fg * refl; lb = lb * k + fb * refl;
    }
    *rr = clamp01(lr); *rg = clamp01(lg); *rb = clamp01(lb);
}
int main(void) {
    bench_start();
    g_spheres[0].cx =  0.0; g_spheres[0].cy =  0.0; g_spheres[0].cz = 4.0; g_spheres[0].r = 1.0;
    g_spheres[0].cr = 0.90; g_spheres[0].cg = 0.22; g_spheres[0].cb = 0.20; g_spheres[0].refl = 0.35;
    g_spheres[1].cx = -1.9; g_spheres[1].cy = -0.2; g_spheres[1].cz = 4.6; g_spheres[1].r = 0.8;
    g_spheres[1].cr = 0.20; g_spheres[1].cg = 0.78; g_spheres[1].cb = 0.35; g_spheres[1].refl = 0.30;
    g_spheres[2].cx =  1.8; g_spheres[2].cy = -0.3; g_spheres[2].cz = 3.5; g_spheres[2].r = 0.7;
    g_spheres[2].cr = 0.25; g_spheres[2].cg = 0.45; g_spheres[2].cb = 0.92; g_spheres[2].refl = 0.45;
    int W = 320, H = 200;
    uint8_t *img = (uint8_t *)malloc((size_t)(W * H * 3));
    uint64_t checksum = 0;
    for (int y = 0; y < H; y++) {
        double v = (0.5 - ((double)y + 0.5) / (double)H) * 1.1;
        for (int x = 0; x < W; x++) {
            double u = (((double)x + 0.5) / (double)W - 0.5) * 1.76;
            double len = sqrt(u * u + v * v + 1.0);
            double r = 0.0, g = 0.0, b = 0.0;
            shade(0.0, 0.2, 0.0, u / len, v / len, 1.0 / len, 1, &r, &g, &b);
            uint8_t ir = (uint8_t)(r * 255.0), ig = (uint8_t)(g * 255.0), ib = (uint8_t)(b * 255.0);
            int idx = (y * W + x) * 3;
            img[idx] = ir; img[idx + 1] = ig; img[idx + 2] = ib;
            checksum += (uint64_t)ir + (uint64_t)ig + (uint64_t)ib;
        }
    }
    free(img);
    bench_end(checksum);
    return 0;
}
""",
}


def parse_stats(stderr_txt):
    m = re.search(r"compile=([0-9.]+) us \| exec=([0-9.]+) ms", stderr_txt)
    if not m:
        raise RuntimeError(f"Failed to parse stats: {stderr_txt}")
    return float(m.group(1)), float(m.group(2))


def find_tcc(is_x64):
    cand = "/tmp/tcc-bench/x64/bin/tcc" if is_x64 else "/tmp/tcc-bench/arm64/bin/tcc"
    if os.path.exists(cand):
        return cand
    if not is_x64:
        return shutil.which("tcc")
    return None


def bench_suite(arch_label, cf_cmd, clang_flags, run_prefix, tcc_path):
    has_tcc = tcc_path is not None
    print(f"\n=== Pure In-Process Execution & Compile Benchmark [{arch_label}] (median of 7 runs) ===")
    if has_tcc:
        print(f"{'Benchmark':<23} | {'CF Comp':>8} | {'TCC Comp':>8} | {'O3 Comp':>8} || {'CF Exec':>8} | {'TCC Exec':>8} | {'C -O0':>8} | {'C -O3':>8} | {'vs TCC':>7} | {'vs O3':>6}")
        print("-" * 124)
    else:
        print(f"{'Benchmark':<23} | {'CF Comp':>8} | {'O3 Comp':>8} || {'CF Exec':>8} | {'C -O0':>8} | {'C -O2':>8} | {'C -O3':>8} | {'vs O3':>6}")
        print("-" * 100)

    with tempfile.TemporaryDirectory() as td:
        for name, code in BENCHMARKS.items():
            cfile = os.path.join(td, "b.c")
            with open(cfile, "w") as f:
                f.write(code)

            # 1. CFabric (2 warmup + 7 measured)
            cf_comp, cf_exec = [], []
            cf_chk = ""
            for k in range(9):
                r = subprocess.run(cf_cmd + ["--stats", cfile], capture_output=True, text=True)
                assert r.returncode == 0, f"{name} failed: {r.stderr}"
                c_us, e_ms = parse_stats(r.stderr)
                if k >= 2:
                    cf_comp.append(c_us)
                    cf_exec.append(e_ms)
                cf_chk = r.stdout.strip()
            med_cf_comp = statistics.median(cf_comp)
            med_cf_exec = statistics.median(cf_exec)

            # 2. TinyCC (if available): measure pure in-memory `tcc -run` compile + exec
            #    (avoids macOS `codesign` overhead from `tcc -o` for fairest comparison!)
            med_tcc_comp = 0.0
            med_tcc_exec = 0.0
            if has_tcc:
                tcc_ctimes, tcc_etimes = [], []
                for k in range(9):
                    t0 = time.perf_counter()
                    rr = subprocess.run(run_prefix + [tcc_path, "-run", cfile],
                                        capture_output=True, text=True)
                    t1 = time.perf_counter()
                    assert rr.returncode == 0, f"tcc -run failed on {name}: {rr.stderr}"
                    parts = rr.stdout.strip().split()
                    assert parts[0] == cf_chk, f"TCC mismatch on {name}: {parts[0]} vs {cf_chk}"
                    ems = float(parts[1])
                    if k >= 2:
                        tcc_etimes.append(ems)
                        tcc_ctimes.append(max(0.0, (t1 - t0) * 1000.0 - ems))
                med_tcc_comp = statistics.median(tcc_ctimes)
                med_tcc_exec = statistics.median(tcc_etimes)

            # 3. Clang -O0 / -O2 / -O3
            c_meds = {}
            o3_comp_ms = 0.0
            for opt in ("-O0", "-O2", "-O3"):
                out_bin = os.path.join(td, f"b{opt}")
                t0 = time.perf_counter()
                cc = subprocess.run(["clang", opt, "-std=c99"] + clang_flags + [cfile, "-lm", "-o", out_bin],
                                    capture_output=True, text=True)
                t1 = time.perf_counter()
                assert cc.returncode == 0, cc.stderr
                if opt == "-O3":
                    o3_comp_ms = (t1 - t0) * 1000.0
                etimes = []
                for k in range(9):
                    rr = subprocess.run(run_prefix + [out_bin], capture_output=True, text=True)
                    assert rr.returncode == 0
                    parts = rr.stdout.strip().split()
                    assert parts[0] == cf_chk, f"Clang {opt} mismatch on {name}: {parts[0]} vs {cf_chk}"
                    if k >= 2:
                        etimes.append(float(parts[1]))
                c_meds[opt] = statistics.median(etimes)

            vs_o3 = med_cf_exec / max(c_meds["-O3"], 1e-6)
            if has_tcc:
                vs_tcc = med_tcc_exec / max(med_cf_exec, 1e-6)
                print(f"{name:<23} | {med_cf_comp:5.0f} us | {med_tcc_comp:5.1f} ms | {o3_comp_ms:5.1f} ms || "
                      f"{med_cf_exec:5.2f} ms | {med_tcc_exec:5.2f} ms | {c_meds['-O0']:5.2f} ms | {c_meds['-O3']:5.2f} ms | "
                      f"{vs_tcc:5.2f}x | {vs_o3:5.2f}x")
            else:
                print(f"{name:<23} | {med_cf_comp:5.0f} us | {o3_comp_ms:5.1f} ms || "
                      f"{med_cf_exec:5.2f} ms | {c_meds['-O0']:5.2f} ms | {c_meds['-O2']:5.2f} ms | {c_meds['-O3']:5.2f} ms | {vs_o3:5.2f}x")


def main():
    if platform.machine() in ("arm64", "aarch64"):
        bench_suite("ARM64 Native", [CF_ARM], [], [], find_tcc(False))
        if os.path.exists(CF_X64):
            bench_suite("x86-64 (Rosetta 2)", ["arch", "-x86_64", CF_X64],
                        ["-arch", "x86_64"], ["arch", "-x86_64"], find_tcc(True))
    else:
        bench_suite("x86-64 Native", [CF_ARM], [], [], find_tcc(False))


if __name__ == "__main__":
    main()
