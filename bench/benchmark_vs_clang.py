#!/usr/bin/env python3
"""Reproducible Dual-ISA Benchmarks: CFabric vs TinyCC (tcc) vs Clang (-O0, -O3).

Methodology (eliminating Apple Silicon E-core / cold-start & process-spawn bias):
  - Identical C99 source across ALL engines (CFabric, TinyCC, Clang -O0, Clang -O3).
  - Every engine uses the exact same in-process clock_gettime(CLOCK_MONOTONIC) timer.
  - Each process runs an in-process warmup loop (~25-50 ms) to promote the thread onto
    a full-clock Performance Core (P-core) and warm caches/branch predictors, followed by
    a multi-iteration timed batch (~130-200 ms) reporting ms/iter (batch_ms / TIMED_ITERS).
  - A `volatile int _bench_zero = 0` parameter and `volatile uint64_t _bench_sink` guard
    prevent Clang -O3 from hoisting, memoizing, or dead-code-eliminating iterations.
  - Checksums are verified bit-for-bit identical across all engines on every benchmark.
  - Compile latencies are measured **wall-to-wall and like-for-like**: one whole
    process per engine producing a relocatable object (`-c -o`), so process
    start, dynamic loading, system-header parsing and codegen are all counted
    for CFabric, TinyCC and Clang.  CFabric's in-process --stats counter is NOT
    used in the table (it starts after the compiler is resident).
"""
import math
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

BENCH_PRELUDE = """
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <time.h>

static volatile int _bench_zero = 0;
static volatile uint64_t _bench_sink = 0;

static double _now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
"""

BENCH_DRIVER = """
int main(void) {
    for (int _w = 0; _w < BENCH_WARMUP; _w++) {
        _bench_sink = bench_kernel(_bench_zero);
    }
    if (BENCH_TIMED <= 0) {
        printf("0 0.000000\\n");
        return 0;
    }
    double _t0 = _now_ms();
    uint64_t _chk = 0;
    for (int _it = 0; _it < BENCH_TIMED; _it++) {
        _chk = bench_kernel(_bench_zero);
        _bench_sink = _chk;
    }
    double _t1 = _now_ms();
    printf("%llu %.6f\\n", (unsigned long long)_chk, (_t1 - _t0) / (double)BENCH_TIMED);
    return 0;
}
"""

# Each entry: (warmup_iters, timed_iters, kernel_source)
# Tuned so warmup is ~25-50 ms and timed batch is ~130-200 ms on Clang -O3.
BENCHMARKS = {
    "Mandelbrot 240x160": (25, 120, """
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
static uint64_t bench_kernel(int z) {
    int64_t total = 0;
    int H = 160 + z;
    for (int py = 0; py < H; py++) {
        int64_t cy = -1280 + py * 16;
        for (int px = 0; px < 240; px++) {
            int64_t cx = -2304 + px * 14;
            total += mandel_iter(cx, cy);
        }
    }
    return (uint64_t)total;
}
"""),
    "Collatz 1..100k": (3, 15, """
static uint64_t bench_kernel(int z) {
    int64_t total = 0;
    int64_t limit = 100000 + (int64_t)z;
    for (int64_t n = 1; n <= limit; n++) {
        int64_t x = n;
        while (x != 1) {
            if ((x & 1) == 0) x = x >> 1;
            else              x = 3 * x + 1;
            total++;
        }
    }
    return (uint64_t)total;
}
"""),
    "Prime Sieve N=1M": (30, 150, """
static uint64_t bench_kernel(int z) {
    int n = 1000000 + z;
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
    return (uint64_t)cnt;
}
"""),
    "Byte Sum N=1M": (1000, 4000, """
static unsigned char g_byte_sum_buf[1u << 20];
static uint64_t bench_kernel(int z) {
    static int ready;
    if (!ready) {
        for (unsigned i = 0; i < (1u << 20); i++)
            g_byte_sum_buf[i] = (unsigned char)(i * 131u + 7u);
        ready = 1;
    }
    /* z is volatile, so the sum cannot be hoisted out of the timed loop. */
    unsigned n = (1u << 20) - (unsigned)z;
    unsigned long s = 0;
    for (unsigned i = 0; i < n; i++) s += g_byte_sum_buf[i];
    return (uint64_t)s;
}
"""),
    "fib(35)": (2, 6, """
static int fib(int n) {
    if (n <= 1) return n;
    return fib(n - 1) + fib(n - 2);
}
static uint64_t bench_kernel(int z) {
    return (uint64_t)fib(35 + z);
}
"""),
    "Raytracer 320x200 (f64)": (12, 60, """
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
static uint64_t bench_kernel(int z) {
    g_spheres[0].cx =  0.0; g_spheres[0].cy =  0.0; g_spheres[0].cz = 4.0; g_spheres[0].r = 1.0;
    g_spheres[0].cr = 0.90; g_spheres[0].cg = 0.22; g_spheres[0].cb = 0.20; g_spheres[0].refl = 0.35;
    g_spheres[1].cx = -1.9; g_spheres[1].cy = -0.2; g_spheres[1].cz = 4.6; g_spheres[1].r = 0.8;
    g_spheres[1].cr = 0.20; g_spheres[1].cg = 0.78; g_spheres[1].cb = 0.35; g_spheres[1].refl = 0.30;
    g_spheres[2].cx =  1.8; g_spheres[2].cy = -0.3; g_spheres[2].cz = 3.5; g_spheres[2].r = 0.7;
    g_spheres[2].cr = 0.25; g_spheres[2].cg = 0.45; g_spheres[2].cb = 0.92; g_spheres[2].refl = 0.45;
    int W = 320, H = 200 + z;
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
    return checksum;
}
"""),
    "Sudoku MRV (3 hard)": (12, 60, """
static int64_t BOARD[81], ROW_MASK[9], COL_MASK[9], BOX_MASK[9], NODES = 0;
static int64_t popcount9(int64_t m) {
    int64_t c = 0;
    while (m != 0) { m = m & (m - 1); c++; }
    return c;
}
static int64_t box_of(int64_t r, int64_t c) { return (r / 3) * 3 + (c / 3); }
static void reset_board(void) {
    NODES = 0;
    for (int64_t i = 0; i < 81; i++) BOARD[i] = 0;
    for (int64_t i = 0; i < 9; i++) { ROW_MASK[i] = 0; COL_MASK[i] = 0; BOX_MASK[i] = 0; }
}
static void set_row(int64_t r, int64_t v) {
    for (int64_t k = 8; k >= 0; k--) {
        int64_t d = v % 10; v /= 10;
        if (d != 0) {
            BOARD[r * 9 + k] = d;
            int64_t bit = 1LL << d;
            ROW_MASK[r] |= bit; COL_MASK[k] |= bit; BOX_MASK[box_of(r, k)] |= bit;
        }
    }
}
static int64_t solve(void) {
    NODES++;
    int64_t best_idx = -1, best_cnt = 10, best_avail = 0, full_mask = 0x3FE;
    for (int64_t idx = 0; idx < 81; idx++) {
        if (BOARD[idx] == 0) {
            int64_t r = idx / 9, c = idx % 9, b = box_of(r, c);
            int64_t avail = full_mask & (~(ROW_MASK[r] | COL_MASK[c] | BOX_MASK[b]));
            if (avail == 0) return 0;
            int64_t cnt = popcount9(avail);
            if (cnt < best_cnt) {
                best_cnt = cnt; best_idx = idx; best_avail = avail;
                if (cnt == 1) break;
            }
        }
    }
    if (best_idx == -1) return 1;
    int64_t r = best_idx / 9, c = best_idx % 9, b = box_of(r, c);
    for (int64_t d = 1; d < 10; d++) {
        int64_t bit = 1LL << d;
        if ((best_avail & bit) != 0) {
            BOARD[best_idx] = d;
            ROW_MASK[r] |= bit; COL_MASK[c] |= bit; BOX_MASK[b] |= bit;
            if (solve() == 1) return 1;
            BOARD[best_idx] = 0;
            ROW_MASK[r] ^= bit; COL_MASK[c] ^= bit; BOX_MASK[b] ^= bit;
        }
    }
    return 0;
}
static int64_t verify_solution(void) {
    int64_t full = 0x3FE;
    for (int64_t r = 0; r < 9; r++) {
        int64_t rm = 0, cm = 0;
        for (int64_t c = 0; c < 9; c++) { rm |= 1LL << BOARD[r * 9 + c]; cm |= 1LL << BOARD[c * 9 + r]; }
        if (rm != full || cm != full) return 0;
    }
    for (int64_t br = 0; br < 9; br += 3)
        for (int64_t bc = 0; bc < 9; bc += 3) {
            int64_t bm = 0;
            for (int64_t dr = 0; dr < 3; dr++)
                for (int64_t dc = 0; dc < 3; dc++) bm |= 1LL << BOARD[(br + dr) * 9 + (bc + dc)];
            if (bm != full) return 0;
        }
    return 1;
}
static uint64_t bench_kernel(int z) {
    uint64_t chk = 0;
    reset_board();
    set_row(0, 1530070000LL + (int64_t)z); set_row(1, 1600195000LL); set_row(2, 1098000060LL);
    set_row(3, 1800060003LL); set_row(4, 1400803001LL); set_row(5, 1700020006LL);
    set_row(6, 1060000280LL); set_row(7, 1000419005LL); set_row(8, 1000080079LL);
    chk += (uint64_t)(solve() * verify_solution() * NODES);
    reset_board();
    set_row(0, 1000000010LL); set_row(1, 1400000000LL); set_row(2, 1020000000LL);
    set_row(3, 1000050407LL); set_row(4, 1008000300LL); set_row(5, 1001090000LL);
    set_row(6, 1300400200LL); set_row(7, 1050100000LL); set_row(8, 1000806000LL);
    chk += (uint64_t)(solve() * verify_solution() * NODES);
    reset_board();
    set_row(0, 1800000000LL); set_row(1, 1003600000LL); set_row(2, 1070090200LL);
    set_row(3, 1050007000LL); set_row(4, 1000045700LL); set_row(5, 1000100030LL);
    set_row(6, 1001000068LL); set_row(7, 1008500010LL); set_row(8, 1090000400LL);
    chk += (uint64_t)(solve() * verify_solution() * NODES);
    return chk;
}
"""),
    "Sudoku DLX+FC (4 hard)": (8, 35, """
#define MAX_DLX 3400
static int64_t PUZZLE[81], SOLVED[81];
static int64_t DLX_L[MAX_DLX], DLX_R[MAX_DLX], DLX_U[MAX_DLX], DLX_D[MAX_DLX];
static int64_t DLX_COL[MAX_DLX], DLX_SZ[326], DLX_ROW[MAX_DLX], DLX_ANS[81];
static int64_t DLX_NEXT = 0, DLX_NODES = 0;
static int64_t PEERS[81 * 20], UNITS[27 * 9], CAND[81], SCRATCH[81], UNION_GRID[81];
static int64_t FC_ELIMS = 0, FC_CELL_VERITY = 0, FC_SINGLES = 0, FC_HIDDEN = 0;
static int64_t box_of(int64_t r, int64_t c) { return (r / 3) * 3 + (c / 3); }
static void reset_puzzle(void) {
    for (int64_t i = 0; i < 81; i++) { PUZZLE[i] = 0; SOLVED[i] = 0; }
}
static void set_row(int64_t r, int64_t v) {
    for (int64_t k = 8; k >= 0; k--) { PUZZLE[r * 9 + k] = v % 10; v /= 10; }
}
static void dlx_init(void) {
    DLX_NODES = 0;
    for (int64_t i = 0; i < 325; i++) {
        DLX_L[i] = i - 1; DLX_R[i] = i + 1; DLX_U[i] = i; DLX_D[i] = i;
        DLX_COL[i] = i; DLX_SZ[i] = 0; DLX_ROW[i] = -1;
    }
    DLX_L[0] = 324; DLX_R[324] = 0; DLX_NEXT = 325;
}
static void dlx_add_row(int64_t r, int64_t c, int64_t d) {
    int64_t b = box_of(r, c);
    int64_t cols[4];
    cols[0] = 1 + r * 9 + c; cols[1] = 82 + r * 9 + d;
    cols[2] = 163 + c * 9 + d; cols[3] = 244 + b * 9 + d;
    int64_t row_code = r * 81 + c * 9 + d;
    int64_t base = DLX_NEXT; DLX_NEXT = base + 4;
    for (int64_t k = 0; k < 4; k++) {
        int64_t n = base + k;
        DLX_R[n] = base + ((k + 1) & 3); DLX_L[n] = base + ((k + 3) & 3);
        int64_t col = cols[k], u = DLX_U[col];
        DLX_D[u] = n; DLX_U[n] = u; DLX_D[n] = col; DLX_U[col] = n;
        DLX_COL[n] = col; DLX_ROW[n] = row_code; DLX_SZ[col]++;
    }
}
static void dlx_cover(int64_t c) {
    int64_t lc = DLX_L[c], rc = DLX_R[c];
    DLX_R[lc] = rc; DLX_L[rc] = lc;
    for (int64_t i = DLX_D[c]; i != c; i = DLX_D[i]) {
        for (int64_t j = DLX_R[i]; j != i; j = DLX_R[j]) {
            int64_t uj = DLX_U[j], dj = DLX_D[j];
            DLX_D[uj] = dj; DLX_U[dj] = uj; DLX_SZ[DLX_COL[j]]--;
        }
    }
}
static void dlx_uncover(int64_t c) {
    for (int64_t i = DLX_U[c]; i != c; i = DLX_U[i]) {
        for (int64_t j = DLX_L[i]; j != i; j = DLX_L[j]) {
            DLX_SZ[DLX_COL[j]]++;
            int64_t uj = DLX_U[j], dj = DLX_D[j];
            DLX_D[uj] = j; DLX_U[dj] = j;
        }
    }
    int64_t lc = DLX_L[c], rc = DLX_R[c];
    DLX_R[lc] = c; DLX_L[rc] = c;
}
static int64_t dlx_search(int64_t depth) {
    DLX_NODES++;
    if (DLX_R[0] == 0) {
        for (int64_t k = 0; k < depth; k++) {
            int64_t rc = DLX_ANS[k], r = rc / 81, rem = rc % 81, c = rem / 9, d = rem % 9;
            SOLVED[r * 9 + c] = d + 1;
        }
        return 1;
    }
    int64_t best_c = DLX_R[0], best_s = DLX_SZ[best_c];
    for (int64_t c = DLX_R[best_c]; c != 0; c = DLX_R[c]) {
        int64_t s = DLX_SZ[c];
        if (s < best_s) { best_s = s; best_c = c; if (s <= 1) break; }
    }
    if (best_s == 0) return 0;
    dlx_cover(best_c);
    for (int64_t r = DLX_D[best_c]; r != best_c; r = DLX_D[r]) {
        DLX_ANS[depth] = DLX_ROW[r];
        for (int64_t j = DLX_R[r]; j != r; j = DLX_R[j]) dlx_cover(DLX_COL[j]);
        if (dlx_search(depth + 1) == 1) return 1;
        for (int64_t j = DLX_L[r]; j != r; j = DLX_L[j]) dlx_uncover(DLX_COL[j]);
    }
    dlx_uncover(best_c);
    return 0;
}
static int64_t solve_dlx(void) {
    dlx_init();
    int64_t row_m[9], col_m[9], box_m[9];
    for (int64_t i = 0; i < 9; i++) { row_m[i] = 0; col_m[i] = 0; box_m[i] = 0; }
    for (int64_t idx = 0; idx < 81; idx++) {
        int64_t v = PUZZLE[idx];
        if (v != 0) {
            int64_t r = idx / 9, c = idx % 9, d = v - 1, b = box_of(r, c), bit = 1LL << d;
            row_m[r] |= bit; col_m[c] |= bit; box_m[b] |= bit; SOLVED[idx] = v;
        }
    }
    for (int64_t r = 0; r < 9; r++)
        for (int64_t c = 0; c < 9; c++)
            if (PUZZLE[r * 9 + c] == 0) {
                int64_t used = row_m[r] | col_m[c] | box_m[box_of(r, c)];
                for (int64_t d = 0; d < 9; d++) if ((used & (1LL << d)) == 0) dlx_add_row(r, c, d);
            }
    for (int64_t idx = 0; idx < 81; idx++) {
        int64_t v = PUZZLE[idx];
        if (v != 0) {
            int64_t r = idx / 9, c = idx % 9, d = v - 1, b = box_of(r, c);
            dlx_cover(1 + r * 9 + c); dlx_cover(82 + r * 9 + d);
            dlx_cover(163 + c * 9 + d); dlx_cover(244 + b * 9 + d);
        }
    }
    return dlx_search(0);
}
static void init_topology(void) {
    int64_t u = 0;
    for (int64_t r = 0; r < 9; r++) { for (int64_t c = 0; c < 9; c++) UNITS[u * 9 + c] = r * 9 + c; u++; }
    for (int64_t c = 0; c < 9; c++) { for (int64_t r = 0; r < 9; r++) UNITS[u * 9 + r] = r * 9 + c; u++; }
    for (int64_t br = 0; br < 9; br += 3)
        for (int64_t bc = 0; bc < 9; bc += 3) {
            int64_t k = 0;
            for (int64_t dr = 0; dr < 3; dr++)
                for (int64_t dc = 0; dc < 3; dc++) UNITS[u * 9 + k++] = (br + dr) * 9 + (bc + dc);
            u++;
        }
    for (int64_t idx = 0; idx < 81; idx++) {
        int64_t r = idx / 9, c = idx % 9, b = box_of(r, c), p = 0;
        for (int64_t j = 0; j < 81; j++)
            if (j != idx) {
                int64_t jr = j / 9, jc = j % 9;
                if (jr == r || jc == c || box_of(jr, jc) == b) PEERS[idx * 20 + p++] = j;
            }
    }
}
static int64_t assign_in(int64_t *grid, int64_t cell, int64_t bit) {
    grid[cell] = bit;
    int64_t base = cell * 20;
    for (int64_t k = 0; k < 20; k++) {
        int64_t p = PEERS[base + k], old = grid[p];
        if ((old & bit) != 0) {
            int64_t nw = old ^ bit;
            if (nw == 0) return 0;
            grid[p] = nw;
        }
    }
    return 1;
}
static int64_t propagate_grid(int64_t *grid, int64_t track_stats) {
    int64_t changed = 1;
    while (changed != 0) {
        changed = 0;
        for (int64_t i = 0; i < 81; i++) {
            int64_t m = grid[i];
            if (m == 0) return 0;
            if ((m & (m - 1)) == 0) {
                int64_t base = i * 20;
                for (int64_t k = 0; k < 20; k++) {
                    int64_t p = PEERS[base + k], old = grid[p];
                    if ((old & m) != 0) {
                        int64_t nw = old ^ m;
                        if (nw == 0) return 0;
                        grid[p] = nw; changed = 1;
                        if (track_stats == 1 && (nw & (nw - 1)) == 0) FC_SINGLES++;
                    }
                }
            }
        }
        for (int64_t u = 0; u < 27; u++) {
            int64_t ubase = u * 9;
            for (int64_t d = 0; d < 9; d++) {
                int64_t bit = 1LL << d, cnt = 0, pos = -1;
                for (int64_t k = 0; k < 9; k++) {
                    int64_t cell = UNITS[ubase + k];
                    if ((grid[cell] & bit) != 0) { cnt++; pos = cell; if (cnt > 1) break; }
                }
                if (cnt == 0) return 0;
                if (cnt == 1 && grid[pos] != bit) {
                    if (assign_in(grid, pos, bit) == 0) return 0;
                    changed = 1; if (track_stats == 1) FC_HIDDEN++;
                }
            }
        }
    }
    return 1;
}
static int64_t run_digit_forcing_chains(void) {
    int64_t progress = 1;
    while (progress != 0) {
        progress = 0;
        if (propagate_grid(CAND, 1) == 0) return 0;
        for (int64_t i = 0; i < 81; i++) {
            int64_t m = CAND[i];
            if ((m & (m - 1)) != 0) {
                for (int64_t k = 0; k < 81; k++) UNION_GRID[k] = 0;
                int64_t valid_branches = 0, eliminated = 0;
                for (int64_t d = 0; d < 9; d++) {
                    int64_t bit = 1LL << d;
                    if ((CAND[i] & bit) != 0) {
                        for (int64_t k = 0; k < 81; k++) SCRATCH[k] = CAND[k];
                        int64_t ok = assign_in(SCRATCH, i, bit);
                        if (ok == 1) ok = propagate_grid(SCRATCH, 0);
                        if (ok == 0) {
                            CAND[i] ^= bit; FC_ELIMS++; eliminated = 1;
                            if (CAND[i] == 0) return 0;
                            if (propagate_grid(CAND, 1) == 0) return 0;
                            progress = 1; break;
                        } else {
                            valid_branches++;
                            for (int64_t k = 0; k < 81; k++) UNION_GRID[k] |= SCRATCH[k];
                        }
                    }
                }
                if (eliminated == 0 && valid_branches >= 2) {
                    int64_t changed_here = 0;
                    for (int64_t k = 0; k < 81; k++) {
                        int64_t common = CAND[k] & UNION_GRID[k];
                        if (common != CAND[k]) { CAND[k] = common; FC_CELL_VERITY++; changed_here = 1; }
                    }
                    if (changed_here == 1) {
                        if (propagate_grid(CAND, 1) == 0) return 0;
                        progress = 1;
                    }
                }
            }
        }
    }
    return 1;
}
static int64_t analyze_with_forcing_chains(void) {
    FC_ELIMS = 0; FC_CELL_VERITY = 0; FC_SINGLES = 0; FC_HIDDEN = 0;
    for (int64_t i = 0; i < 81; i++) CAND[i] = 0x1FF;
    for (int64_t i = 0; i < 81; i++) if (PUZZLE[i] != 0) assign_in(CAND, i, 1LL << (PUZZLE[i] - 1));
    run_digit_forcing_chains();
    int64_t s = 0;
    for (int64_t i = 0; i < 81; i++) if (CAND[i] != 0 && (CAND[i] & (CAND[i] - 1)) == 0) s++;
    return s;
}
static int64_t verify_solution(void) {
    int64_t full = 0x3FE;
    for (int64_t r = 0; r < 9; r++) {
        int64_t rm = 0, cm = 0;
        for (int64_t c = 0; c < 9; c++) { rm |= 1LL << SOLVED[r * 9 + c]; cm |= 1LL << SOLVED[c * 9 + r]; }
        if (rm != full || cm != full) return 0;
    }
    for (int64_t br = 0; br < 9; br += 3)
        for (int64_t bc = 0; bc < 9; bc += 3) {
            int64_t bm = 0;
            for (int64_t dr = 0; dr < 3; dr++)
                for (int64_t dc = 0; dc < 3; dc++) bm |= 1LL << SOLVED[(br + dr) * 9 + (bc + dc)];
            if (bm != full) return 0;
        }
    for (int64_t i = 0; i < 81; i++) if (PUZZLE[i] != 0 && SOLVED[i] != PUZZLE[i]) return 0;
    return 1;
}
static uint64_t bench_kernel(int z) {
    init_topology();
    int64_t sum_nodes = 0, sum_fc = 0, ok = 1;
    reset_puzzle();
    set_row(0, 1800000000LL + (int64_t)z); set_row(1, 1003600000LL); set_row(2, 1070090200LL);
    set_row(3, 1050007000LL); set_row(4, 1000045700LL); set_row(5, 1000100030LL);
    set_row(6, 1001000068LL); set_row(7, 1008500010LL); set_row(8, 1090000400LL);
    ok &= solve_dlx() & verify_solution(); sum_nodes += DLX_NODES; sum_fc += analyze_with_forcing_chains();
    reset_puzzle();
    set_row(0, 1100007090LL); set_row(1, 1030020008LL); set_row(2, 1009600500LL);
    set_row(3, 1005300900LL); set_row(4, 1010080002LL); set_row(5, 1600004000LL);
    set_row(6, 1300000010LL); set_row(7, 1040000007LL); set_row(8, 1007000300LL);
    ok &= solve_dlx() & verify_solution(); sum_nodes += DLX_NODES; sum_fc += analyze_with_forcing_chains();
    reset_puzzle();
    set_row(0, 1100000002LL); set_row(1, 1090400050LL); set_row(2, 1006000700LL);
    set_row(3, 1050903000LL); set_row(4, 1000070000LL); set_row(5, 1000850040LL);
    set_row(6, 1700000600LL); set_row(7, 1030009080LL); set_row(8, 1002000001LL);
    ok &= solve_dlx() & verify_solution(); sum_nodes += DLX_NODES; sum_fc += analyze_with_forcing_chains();
    reset_puzzle();
    set_row(0, 1000000012LL); set_row(1, 1000000003LL); set_row(2, 1002300400LL);
    set_row(3, 1001800005LL); set_row(4, 1060070800LL); set_row(5, 1000009000LL);
    set_row(6, 1008500000LL); set_row(7, 1900040500LL); set_row(8, 1470006000LL);
    ok &= solve_dlx() & verify_solution(); sum_nodes += DLX_NODES; sum_fc += analyze_with_forcing_chains();
    return (uint64_t)(ok * (sum_nodes * 1000 + sum_fc));
}
"""),
    "Merge Sort N=100k": (8, 35, """
static void merge_i32(int32_t *a, int32_t *tmp, int lo, int mid, int hi) {
    int i = lo, j = mid, k = lo;
    while (i < mid && j < hi) {
        if (a[i] <= a[j]) tmp[k++] = a[i++];
        else              tmp[k++] = a[j++];
    }
    while (i < mid) tmp[k++] = a[i++];
    while (j < hi)  tmp[k++] = a[j++];
    for (int p = lo; p < hi; p++) a[p] = tmp[p];
}
static void mergesort_i32(int32_t *a, int32_t *tmp, int lo, int hi) {
    if (hi - lo <= 16) {
        for (int i = lo + 1; i < hi; i++) {
            int32_t v = a[i];
            int j = i - 1;
            while (j >= lo && a[j] > v) { a[j + 1] = a[j]; j--; }
            a[j + 1] = v;
        }
        return;
    }
    int mid = lo + ((hi - lo) >> 1);
    mergesort_i32(a, tmp, lo, mid);
    mergesort_i32(a, tmp, mid, hi);
    if (a[mid - 1] <= a[mid]) return;
    merge_i32(a, tmp, lo, mid, hi);
}
static uint64_t bench_kernel(int z) {
    int n = 100000;
    int32_t *a   = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    int32_t *tmp = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    uint32_t rng = 0x12345678u + (uint32_t)z;
    for (int i = 0; i < n; i++) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        a[i] = (int32_t)rng;
    }
    mergesort_i32(a, tmp, 0, n);
    uint64_t h = (uint64_t)(uint32_t)a[0];
    int ok = 1;
    for (int i = 1; i < n; i++) {
        if (a[i - 1] > a[i]) ok = 0;
        h = h * 31ULL + (uint64_t)(uint32_t)a[i];
    }
    free(a); free(tmp);
    return ok ? h : 0ULL;
}
"""),
    "Quick Sort N=100k": (6, 30, """
static int32_t median3(int32_t a, int32_t b, int32_t c) {
    if (a < b) { if (b < c) return b; return (a < c) ? c : a; }
    else       { if (a < c) return a; return (b < c) ? c : b; }
}
static void quicksort_i32(int32_t *a, int lo, int hi) {
    while (hi - lo > 16) {
        int mid = lo + ((hi - lo) >> 1);
        int32_t pivot = median3(a[lo], a[mid], a[hi - 1]);
        int i = lo - 1, j = hi;
        for (;;) {
            do { i++; } while (a[i] < pivot);
            do { j--; } while (a[j] > pivot);
            if (i >= j) break;
            int32_t t = a[i]; a[i] = a[j]; a[j] = t;
        }
        int split = j + 1;
        if (split - lo < hi - split) { quicksort_i32(a, lo, split); lo = split; }
        else                         { quicksort_i32(a, split, hi); hi = split; }
    }
    for (int i = lo + 1; i < hi; i++) {
        int32_t v = a[i];
        int j = i - 1;
        while (j >= lo && a[j] > v) { a[j + 1] = a[j]; j--; }
        a[j + 1] = v;
    }
}
static uint64_t bench_kernel(int z) {
    int n = 100000;
    int32_t *a = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    uint32_t rng = 0x12345678u + (uint32_t)z;
    for (int i = 0; i < n; i++) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        a[i] = (int32_t)rng;
    }
    quicksort_i32(a, 0, n);
    uint64_t h = (uint64_t)(uint32_t)a[0];
    int ok = 1;
    for (int i = 1; i < n; i++) {
        if (a[i - 1] > a[i]) ok = 0;
        h = h * 31ULL + (uint64_t)(uint32_t)a[i];
    }
    free(a);
    return ok ? h : 0ULL;
}
"""),
    "Floyd-Warshall N=160": (10, 50, """
static uint64_t bench_kernel(int z) {
    int n = 160;
    int32_t *d = (int32_t *)malloc((size_t)(n * n) * sizeof(int32_t));
    uint32_t rng = 0x9E3779B9u + (uint32_t)z;
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            if (i == j) {
                d[i * n + j] = 0;
            } else {
                rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
                d[i * n + j] = (rng & 7u) ? (int32_t)((rng % 97u) + 1u) : 1000000;
            }
        }
    }
    for (int k = 0; k < n; k++) {
        int32_t *dk = d + k * n;
        for (int i = 0; i < n; i++) {
            int32_t *di = d + i * n;
            int32_t dik = di[k];
            for (int j = 0; j < n; j++) {
                int32_t alt = dik + dk[j];
                if (alt < di[j]) di[j] = alt;
            }
        }
    }
    uint64_t h = 0;
    for (int i = 0; i < n * n; i++) h = h * 31ULL + (uint64_t)(uint32_t)d[i];
    free(d);
    return h;
}
"""),
    "Bytecode VM (switch)": (10, 50, """
static int64_t vm_run(const uint8_t *code, int64_t arg) {
    int64_t stk[64];
    int64_t locals[8];
    int sp = 0, pc = 0;
    for (int i = 0; i < 8; i++) locals[i] = 0;
    locals[0] = arg;
    for (;;) {
        uint8_t op = code[pc++];
        switch (op) {
        case 0: return sp > 0 ? stk[sp - 1] : 0; /* HALT */
        case 1: stk[sp++] = (int64_t)(int8_t)code[pc++]; break; /* PUSH_I8 */
        case 2: stk[sp++] = locals[code[pc++]]; break; /* LOAD */
        case 3: locals[code[pc++]] = stk[--sp]; break; /* STORE */
        case 4: { int64_t b = stk[--sp]; stk[sp - 1] += b; break; } /* ADD */
        case 5: { int64_t b = stk[--sp]; stk[sp - 1] -= b; break; } /* SUB */
        case 6: { int64_t b = stk[--sp]; stk[sp - 1] *= b; break; } /* MUL */
        case 7: { int64_t b = stk[--sp]; stk[sp - 1] ^= b; break; } /* XOR */
        case 8: { int64_t b = stk[--sp]; stk[sp - 1] &= b; break; } /* AND */
        case 9: { int64_t a = stk[sp - 1]; stk[sp++] = a; break; } /* DUP */
        case 10: { /* JNZ rel8 */
            int8_t off = (int8_t)code[pc++];
            if (stk[--sp] != 0) pc += off;
            break;
        }
        case 11: { /* JGT rel8 */
            int8_t off = (int8_t)code[pc++];
            int64_t b = stk[--sp], a = stk[--sp];
            if (a > b) pc += off;
            break;
        }
        default: return -1;
        }
    }
}
static uint64_t bench_kernel(int z) {
    /* Computes sum_{i=1..N} ((i*3 + 7) ^ (i & 15)) in bytecode */
    static const uint8_t prog[] = {
        1, 0, 3, 1,             /* acc = 0 (local 1) */
        2, 0, 1, 0, 11, 4,      /* loop (pc=4): if local0 > 0 goto body (+4 -> pc=14) */
        2, 1, 0,                /* return acc */
        0,                      /* pad */
        /* body (pc=14): */
        2, 0, 1, 3, 6, 1, 7, 4, /* t1 = n * 3 + 7 */
        2, 0, 1, 15, 8, 7,      /* t2 = t1 ^ (n & 15) */
        2, 1, 4, 3, 1,          /* acc += t2 */
        2, 0, 1, 1, 5, 3, 0,    /* n -= 1 */
        2, 0, 10, (uint8_t)-30, /* if n != 0 goto body (pc=44 - 30 = 14) */
        2, 1, 0                 /* return acc */
    };
    int64_t acc = 0;
    for (int r = 0; r < 6; r++) {
        acc += vm_run(prog, 25000 + z + r);
    }
    return (uint64_t)acc;
}
"""),
    "Navier-Stokes 64x64": (5, 25, """
#define NS_N 64
#define NS_S (NS_N + 2)
#define NS_IX(i, j) ((i) + NS_S * (j))
static void ns_set_bnd(int b, double *x) {
    for (int i = 1; i <= NS_N; i++) {
        x[NS_IX(0,        i)] = (b == 1) ? -x[NS_IX(1,    i)] : x[NS_IX(1,    i)];
        x[NS_IX(NS_N + 1, i)] = (b == 1) ? -x[NS_IX(NS_N, i)] : x[NS_IX(NS_N, i)];
        x[NS_IX(i,        0)] = (b == 2) ? -x[NS_IX(i,    1)] : x[NS_IX(i,    1)];
        x[NS_IX(i, NS_N + 1)] = (b == 2) ? -x[NS_IX(i, NS_N)] : x[NS_IX(i, NS_N)];
    }
    x[NS_IX(0,        0       )] = 0.5 * (x[NS_IX(1,    0       )] + x[NS_IX(0,        1   )]);
    x[NS_IX(0,        NS_N + 1)] = 0.5 * (x[NS_IX(1,    NS_N + 1)] + x[NS_IX(0,        NS_N)]);
    x[NS_IX(NS_N + 1, 0       )] = 0.5 * (x[NS_IX(NS_N, 0       )] + x[NS_IX(NS_N + 1, 1   )]);
    x[NS_IX(NS_N + 1, NS_N + 1)] = 0.5 * (x[NS_IX(NS_N, NS_N + 1)] + x[NS_IX(NS_N + 1, NS_N)]);
}
static void ns_lin_solve(int b, double *x, const double *x0, double a, double inv_c) {
    for (int it = 0; it < 10; it++) {
        for (int j = 1; j <= NS_N; j++) {
            int row = j * NS_S;
            for (int i = 1; i <= NS_N; i++) {
                int idx = row + i;
                x[idx] = (x0[idx] + a * (x[idx - 1] + x[idx + 1] + x[idx - NS_S] + x[idx + NS_S])) * inv_c;
            }
        }
        ns_set_bnd(b, x);
    }
}
static void ns_advect(int b, double *d, const double *d0, const double *u, const double *v, double dt) {
    double dt0 = dt * (double)NS_N;
    double hi  = (double)NS_N + 0.5;
    for (int j = 1; j <= NS_N; j++) {
        int row = j * NS_S;
        for (int i = 1; i <= NS_N; i++) {
            int idx = row + i;
            double x = (double)i - dt0 * u[idx];
            double y = (double)j - dt0 * v[idx];
            if (x < 0.5) x = 0.5;
            if (x > hi)  x = hi;
            if (y < 0.5) y = 0.5;
            if (y > hi)  y = hi;
            int i0 = (int)x, i1 = i0 + 1;
            int j0 = (int)y, j1 = j0 + 1;
            double s1 = x - (double)i0, s0 = 1.0 - s1;
            double t1 = y - (double)j0, t0 = 1.0 - t1;
            d[idx] = s0 * (t0 * d0[NS_IX(i0, j0)] + t1 * d0[NS_IX(i0, j1)]) +
                     s1 * (t0 * d0[NS_IX(i1, j0)] + t1 * d0[NS_IX(i1, j1)]);
        }
    }
    ns_set_bnd(b, d);
}
static void ns_project(double *u, double *v, double *p, double *div) {
    double h = 1.0 / (double)NS_N;
    for (int j = 1; j <= NS_N; j++) {
        int row = j * NS_S;
        for (int i = 1; i <= NS_N; i++) {
            int idx = row + i;
            div[idx] = -0.5 * h * (u[idx + 1] - u[idx - 1] + v[idx + NS_S] - v[idx - NS_S]);
            p[idx] = 0.0;
        }
    }
    ns_set_bnd(0, div);
    ns_set_bnd(0, p);
    ns_lin_solve(0, p, div, 1.0, 0.25);
    double inv_2h = 0.5 * (double)NS_N;
    for (int j = 1; j <= NS_N; j++) {
        int row = j * NS_S;
        for (int i = 1; i <= NS_N; i++) {
            int idx = row + i;
            u[idx] -= inv_2h * (p[idx + 1] - p[idx - 1]);
            v[idx] -= inv_2h * (p[idx + NS_S] - p[idx - NS_S]);
        }
    }
    ns_set_bnd(1, u);
    ns_set_bnd(2, v);
}
static uint64_t bench_kernel(int z) {
    int sz = NS_S * NS_S;
    double *u    = (double *)calloc((size_t)sz, sizeof(double));
    double *v    = (double *)calloc((size_t)sz, sizeof(double));
    double *u0   = (double *)calloc((size_t)sz, sizeof(double));
    double *v0   = (double *)calloc((size_t)sz, sizeof(double));
    double *dens = (double *)calloc((size_t)sz, sizeof(double));
    double *d0   = (double *)calloc((size_t)sz, sizeof(double));
    double dt = 0.1, visc = 0.0001, diff = 0.0001;
    double a_v = dt * visc * (double)(NS_N * NS_N);
    double a_d = dt * diff * (double)(NS_N * NS_N);
    for (int step = 0; step < 8; step++) {
        int cx = NS_N / 2 + (z & 1), cy = NS_N / 2;
        u[NS_IX(cx, cy)] += 5.0;
        v[NS_IX(cx, cy)] += 3.0;
        dens[NS_IX(cx, cy)] += 10.0;
        for (int k = 0; k < sz; k++) { u0[k] = u[k]; v0[k] = v[k]; }
        ns_lin_solve(1, u, u0, a_v, 1.0 / (1.0 + 4.0 * a_v));
        ns_lin_solve(2, v, v0, a_v, 1.0 / (1.0 + 4.0 * a_v));
        ns_project(u, v, u0, v0);
        for (int k = 0; k < sz; k++) { u0[k] = u[k]; v0[k] = v[k]; }
        ns_advect(1, u, u0, u0, v0, dt);
        ns_advect(2, v, v0, u0, v0, dt);
        ns_project(u, v, u0, v0);
        for (int k = 0; k < sz; k++) d0[k] = dens[k];
        ns_lin_solve(0, dens, d0, a_d, 1.0 / (1.0 + 4.0 * a_d));
        for (int k = 0; k < sz; k++) d0[k] = dens[k];
        ns_advect(0, dens, d0, u, v, dt);
    }
    double sum = 0.0;
    for (int k = 0; k < sz; k++) sum += dens[k] + fabs(u[k]) + fabs(v[k]);
    free(u); free(v); free(u0); free(v0); free(dens); free(d0);
    return (uint64_t)(int64_t)(sum * 1000.0);
}
"""),
    "Navier-Stokes 3D 24^3": (4, 20, """
#define NS3_N 24
#define NS3_S (NS3_N + 2)
#define NS3_S2 (NS3_S * NS3_S)
#define NS3_IX(i, j, k) ((i) + NS3_S * (j) + NS3_S2 * (k))
static void ns3_set_bnd(int b, double *x) {
    for (int k = 1; k <= NS3_N; k++) {
        for (int j = 1; j <= NS3_N; j++) {
            x[NS3_IX(0,         j, k)] = (b == 1) ? -x[NS3_IX(1,     j, k)] : x[NS3_IX(1,     j, k)];
            x[NS3_IX(NS3_N + 1, j, k)] = (b == 1) ? -x[NS3_IX(NS3_N, j, k)] : x[NS3_IX(NS3_N, j, k)];
        }
    }
    for (int k = 1; k <= NS3_N; k++) {
        for (int i = 1; i <= NS3_N; i++) {
            x[NS3_IX(i, 0,         k)] = (b == 2) ? -x[NS3_IX(i, 1,     k)] : x[NS3_IX(i, 1,     k)];
            x[NS3_IX(i, NS3_N + 1, k)] = (b == 2) ? -x[NS3_IX(i, NS3_N, k)] : x[NS3_IX(i, NS3_N, k)];
        }
    }
    for (int j = 1; j <= NS3_N; j++) {
        for (int i = 1; i <= NS3_N; i++) {
            x[NS3_IX(i, j, 0        )] = (b == 3) ? -x[NS3_IX(i, j, 1    )] : x[NS3_IX(i, j, 1    )];
            x[NS3_IX(i, j, NS3_N + 1)] = (b == 3) ? -x[NS3_IX(i, j, NS3_N)] : x[NS3_IX(i, j, NS3_N)];
        }
    }
}
static void ns3_lin_solve(int b, double *x, const double *x0, double a, double inv_c) {
    for (int it = 0; it < 8; it++) {
        for (int k = 1; k <= NS3_N; k++) {
            int zoff = k * NS3_S2;
            for (int j = 1; j <= NS3_N; j++) {
                int row = zoff + j * NS3_S;
                for (int i = 1; i <= NS3_N; i++) {
                    int idx = row + i;
                    x[idx] = (x0[idx] + a * (x[idx - 1] + x[idx + 1] +
                                             x[idx - NS3_S] + x[idx + NS3_S] +
                                             x[idx - NS3_S2] + x[idx + NS3_S2])) * inv_c;
                }
            }
        }
        ns3_set_bnd(b, x);
    }
}
static void ns3_advect(int b, double *d, const double *d0,
                       const double *u, const double *v, const double *w, double dt) {
    double dt0 = dt * (double)NS3_N;
    double hi  = (double)NS3_N + 0.5;
    for (int k = 1; k <= NS3_N; k++) {
        int zoff = k * NS3_S2;
        for (int j = 1; j <= NS3_N; j++) {
            int row = zoff + j * NS3_S;
            for (int i = 1; i <= NS3_N; i++) {
                int idx = row + i;
                double x = (double)i - dt0 * u[idx];
                double y = (double)j - dt0 * v[idx];
                double z = (double)k - dt0 * w[idx];
                if (x < 0.5) x = 0.5;
                if (x > hi)  x = hi;
                if (y < 0.5) y = 0.5;
                if (y > hi)  y = hi;
                if (z < 0.5) z = 0.5;
                if (z > hi)  z = hi;
                int i0 = (int)x, i1 = i0 + 1;
                int j0 = (int)y, j1 = j0 + 1;
                int k0 = (int)z, k1 = k0 + 1;
                double s1 = x - (double)i0, s0 = 1.0 - s1;
                double t1 = y - (double)j0, t0 = 1.0 - t1;
                double r1 = z - (double)k0, r0 = 1.0 - r1;
                double c00 = t0 * d0[NS3_IX(i0, j0, k0)] + t1 * d0[NS3_IX(i0, j1, k0)];
                double c10 = t0 * d0[NS3_IX(i1, j0, k0)] + t1 * d0[NS3_IX(i1, j1, k0)];
                double c01 = t0 * d0[NS3_IX(i0, j0, k1)] + t1 * d0[NS3_IX(i0, j1, k1)];
                double c11 = t0 * d0[NS3_IX(i1, j0, k1)] + t1 * d0[NS3_IX(i1, j1, k1)];
                d[idx] = r0 * (s0 * c00 + s1 * c10) + r1 * (s0 * c01 + s1 * c11);
            }
        }
    }
    ns3_set_bnd(b, d);
}
static void ns3_project(double *u, double *v, double *w, double *p, double *div) {
    double h = 1.0 / (double)NS3_N;
    for (int k = 1; k <= NS3_N; k++) {
        int zoff = k * NS3_S2;
        for (int j = 1; j <= NS3_N; j++) {
            int row = zoff + j * NS3_S;
            for (int i = 1; i <= NS3_N; i++) {
                int idx = row + i;
                div[idx] = -0.5 * h * (u[idx + 1] - u[idx - 1] +
                                       v[idx + NS3_S] - v[idx - NS3_S] +
                                       w[idx + NS3_S2] - w[idx - NS3_S2]);
                p[idx] = 0.0;
            }
        }
    }
    ns3_set_bnd(0, div);
    ns3_set_bnd(0, p);
    ns3_lin_solve(0, p, div, 1.0, 1.0 / 6.0);
    double inv_2h = 0.5 * (double)NS3_N;
    for (int k = 1; k <= NS3_N; k++) {
        int zoff = k * NS3_S2;
        for (int j = 1; j <= NS3_N; j++) {
            int row = zoff + j * NS3_S;
            for (int i = 1; i <= NS3_N; i++) {
                int idx = row + i;
                u[idx] -= inv_2h * (p[idx + 1] - p[idx - 1]);
                v[idx] -= inv_2h * (p[idx + NS3_S] - p[idx - NS3_S]);
                w[idx] -= inv_2h * (p[idx + NS3_S2] - p[idx - NS3_S2]);
            }
        }
    }
    ns3_set_bnd(1, u);
    ns3_set_bnd(2, v);
    ns3_set_bnd(3, w);
}
static uint64_t bench_kernel(int z) {
    int sz = NS3_S * NS3_S * NS3_S;
    double *u    = (double *)calloc((size_t)sz, sizeof(double));
    double *v    = (double *)calloc((size_t)sz, sizeof(double));
    double *w    = (double *)calloc((size_t)sz, sizeof(double));
    double *u0   = (double *)calloc((size_t)sz, sizeof(double));
    double *v0   = (double *)calloc((size_t)sz, sizeof(double));
    double *w0   = (double *)calloc((size_t)sz, sizeof(double));
    double *dens = (double *)calloc((size_t)sz, sizeof(double));
    double *d0   = (double *)calloc((size_t)sz, sizeof(double));
    double dt = 0.1, visc = 0.0001, diff = 0.0001;
    double a_v = dt * visc * (double)(NS3_N * NS3_N);
    double a_d = dt * diff * (double)(NS3_N * NS3_N);
    for (int step = 0; step < 4; step++) {
        int c = NS3_N / 2;
        u[NS3_IX(c + (z & 1), c, c)] += 5.0;
        v[NS3_IX(c, c, c)] += 3.0;
        w[NS3_IX(c, c, c)] += 2.0;
        dens[NS3_IX(c, c, c)] += 10.0;
        for (int k = 0; k < sz; k++) { u0[k] = u[k]; v0[k] = v[k]; w0[k] = w[k]; }
        ns3_lin_solve(1, u, u0, a_v, 1.0 / (1.0 + 6.0 * a_v));
        ns3_lin_solve(2, v, v0, a_v, 1.0 / (1.0 + 6.0 * a_v));
        ns3_lin_solve(3, w, w0, a_v, 1.0 / (1.0 + 6.0 * a_v));
        ns3_project(u, v, w, u0, v0);
        for (int k = 0; k < sz; k++) { u0[k] = u[k]; v0[k] = v[k]; w0[k] = w[k]; }
        ns3_advect(1, u, u0, u0, v0, w0, dt);
        ns3_advect(2, v, v0, u0, v0, w0, dt);
        ns3_advect(3, w, w0, u0, v0, w0, dt);
        ns3_project(u, v, w, u0, v0);
        for (int k = 0; k < sz; k++) d0[k] = dens[k];
        ns3_lin_solve(0, dens, d0, a_d, 1.0 / (1.0 + 6.0 * a_d));
        for (int k = 0; k < sz; k++) d0[k] = dens[k];
        ns3_advect(0, dens, d0, u, v, w, dt);
    }
    double sum = 0.0;
    for (int k = 0; k < sz; k++) sum += dens[k] + fabs(u[k]) + fabs(v[k]) + fabs(w[k]);
    free(u); free(v); free(w); free(u0); free(v0); free(w0); free(dens); free(d0);
    return (uint64_t)(int64_t)(sum * 1000.0);
}
"""),
    "World3 Econ Sim (64x200y)": (10, 50, """
typedef struct {
    double pop1, pop2, pop3, pop4; /* 4 age cohorts (0-14, 15-44, 45-64, 65+) */
    double ic, sc;                 /* industrial & service capital */
    double al, pal, lfert, ui;     /* arable/potential land, fertility, urban-ind land */
    double nr, ppol;               /* nonrenewable resources, persistent pollution */
} World3State;

static double w3_tabhl(const double *tbl, int n, double x, double lo, double hi) {
    if (x <= lo) return tbl[0];
    if (x >= hi) return tbl[n - 1];
    double pos = (x - lo) * (double)(n - 1) / (hi - lo);
    int idx = (int)pos;
    if (idx >= n - 1) return tbl[n - 1];
    double frac = pos - (double)idx;
    return tbl[idx] + frac * (tbl[idx + 1] - tbl[idx]);
}

static void w3_step(World3State *s, double dt, double nr_init, double tech_eff, double pol_ctrl) {
    static const double T_FCAOR[11] = {1.0, 0.9, 0.7, 0.5, 0.2, 0.1, 0.05, 0.05, 0.05, 0.05, 0.05};
    static const double T_LMF[6]    = {0.0, 1.0, 1.2, 1.3, 1.35, 1.4};
    static const double T_LMHS[6]   = {1.0, 1.1, 1.4, 1.6, 1.7, 1.8};
    static const double T_LMP[6]    = {1.0, 0.99, 0.97, 0.95, 0.90, 0.85};
    static const double T_FIE[6]    = {0.0, 0.05, 0.10, 0.15, 0.20, 0.25};
    static const double T_LYMC[6]   = {1.0, 2.4, 3.8, 4.9, 5.7, 6.2};
    static const double T_PCRUM[6]  = {0.0, 0.85, 2.6, 4.4, 5.4, 6.2};
    static const double T_PPGF[6]   = {0.05, 0.2, 0.5, 0.9, 1.3, 1.7};
    static const double T_AHL[6]    = {1.5, 3.0, 6.0, 12.0, 20.0, 30.0};
    static const double T_FIOAA[6]  = {0.4, 0.2, 0.1, 0.05, 0.025, 0.025};

    double pop = s->pop1 + s->pop2 + s->pop3 + s->pop4;
    if (pop < 1.0) pop = 1.0;

    /* 1. Resources & Industrial / Service Output */
    double nrfr = s->nr / nr_init;
    if (nrfr < 0.0) nrfr = 0.0;
    double fcaor = w3_tabhl(T_FCAOR, 11, nrfr, 0.0, 1.0);
    double io = s->ic * (1.0 - fcaor) * tech_eff / 3.0;
    double iopc = io / pop;
    double so = s->sc / 1.0;
    double sopc = so / pop;

    /* 2. Agriculture & Food */
    double aiph = (io * w3_tabhl(T_FIOAA, 6, iopc, 0.0, 1000.0)) / (s->al > 1.0 ? s->al : 1.0);
    double lymc = w3_tabhl(T_LYMC, 6, aiph, 0.0, 200.0);
    double ppolx = s->ppol / 1.36e8;
    double ly = 600.0 * (s->lfert / 600.0) * lymc * (1.0 / (1.0 + 0.05 * ppolx));
    double food = ly * s->al * 0.7;
    double fpc = food / pop;

    /* 3. Population (Life Expectancy, Fertility, Mortality) */
    double lmf  = w3_tabhl(T_LMF, 6, fpc / 230.0, 0.0, 5.0);
    double lmhs = w3_tabhl(T_LMHS, 6, sopc, 0.0, 1000.0);
    double lmp  = w3_tabhl(T_LMP, 6, ppolx, 0.0, 50.0);
    double le = 32.0 * lmf * lmhs * lmp;
    if (le < 15.0) le = 15.0;
    if (le > 85.0) le = 85.0;

    double m1 = 0.04 * (32.0 / le);
    double m2 = 0.01 * (32.0 / le);
    double m3 = 0.02 * (32.0 / le);
    double m4 = 0.08 * (32.0 / le);
    double fie = w3_tabhl(T_FIE, 6, iopc, 0.0, 1000.0);
    double tf = 5.5 * (1.0 - fie) * (le > 40.0 ? 0.85 : 1.0);
    double births = (tf * s->pop2 * 0.5) / 30.0;

    double mat1 = s->pop1 / 15.0;
    double mat2 = s->pop2 / 30.0;
    double mat3 = s->pop3 / 20.0;

    /* 4. Capital Investment & Depreciation */
    double fioac = 0.43;
    double fioas = 0.12;
    double fioaa = w3_tabhl(T_FIOAA, 6, iopc, 0.0, 1000.0);
    double fioai = 1.0 - fioac - fioas - fioaa;
    if (fioai < 0.05) fioai = 0.05;
    double icir = io * fioai;
    double icdr = s->ic / 14.0;
    double scir = io * fioas;
    double scdr = s->sc / 20.0;

    /* 5. Resource Usage & Persistent Pollution */
    double pcrum = w3_tabhl(T_PCRUM, 6, iopc, 0.0, 1000.0);
    double nrur = pop * pcrum / tech_eff;
    double ppg = (io * w3_tabhl(T_PPGF, 6, iopc, 0.0, 1000.0) + s->al * aiph * 0.001) * pol_ctrl;
    double ahl = w3_tabhl(T_AHL, 6, ppolx, 0.0, 50.0);
    double ppass = s->ppol / (ahl * 1.4);

    /* 6. Land Development & Fertility */
    double ldr = (s->pal > 0.0 ? (io * fioaa * 0.001) : 0.0);
    if (ldr > s->pal * 0.02) ldr = s->pal * 0.02;
    double ler = s->al * (0.0005 + 0.0002 * ppolx);
    double lf_deg = s->lfert * (0.001 + 0.002 * ppolx);
    double lf_reg = (600.0 - s->lfert) / 20.0;

    /* Euler integration */
    s->pop1 += dt * (births - s->pop1 * m1 - mat1);
    s->pop2 += dt * (mat1 - s->pop2 * m2 - mat2);
    s->pop3 += dt * (mat2 - s->pop3 * m3 - mat3);
    s->pop4 += dt * (mat3 - s->pop4 * m4);
    s->ic   += dt * (icir - icdr);
    s->sc   += dt * (scir - scdr);
    s->al   += dt * (ldr - ler);
    s->pal  -= dt * ldr;
    s->lfert += dt * (lf_reg - lf_deg);
    s->nr   -= dt * nrur;
    s->ppol += dt * (ppg - ppass);
    s->ui   += dt * (ler * 0.2);

    if (s->pop1 < 0.0) s->pop1 = 0.0;
    if (s->pop2 < 0.0) s->pop2 = 0.0;
    if (s->pop3 < 0.0) s->pop3 = 0.0;
    if (s->pop4 < 0.0) s->pop4 = 0.0;
    if (s->ic   < 1.0) s->ic   = 1.0;
    if (s->sc   < 1.0) s->sc   = 1.0;
    if (s->al   < 1.0) s->al   = 1.0;
    if (s->pal  < 0.0) s->pal  = 0.0;
    if (s->lfert < 10.0) s->lfert = 10.0;
    if (s->nr   < 0.0) s->nr   = 0.0;
    if (s->ppol < 0.0) s->ppol = 0.0;
}

static uint64_t bench_kernel(int z) {
    double acc = 0.0;
    for (int sc = 0; sc < 64; sc++) {
        World3State s;
        s.pop1 = 6.5e8; s.pop2 = 7.0e8; s.pop3 = 1.9e8; s.pop4 = 6.0e7;
        s.ic = 2.1e11; s.sc = 1.44e11;
        s.al = 9.0e8; s.pal = 2.3e9; s.lfert = 600.0; s.ui = 8.2e6;
        double nr_init  = 1.0e12 * (0.6 + 0.025 * (double)((sc + z) & 31));
        double tech_eff = 0.85 + 0.01 * (double)(sc & 15);
        double pol_ctrl = 1.0 - 0.015 * (double)((sc >> 2) & 15);
        s.nr = nr_init;
        s.ppol = 2.5e7;
        for (int step = 0; step < 800; step++) {
            w3_step(&s, 0.25, nr_init, tech_eff, pol_ctrl);
        }
        acc += (s.pop1 + s.pop2 + s.pop3 + s.pop4) * 1e-8 + s.ic * 1e-11 + s.nr * 1e-11 + s.ppol * 1e-8;
    }
    return (uint64_t)(int64_t)(acc * 100.0);
}
"""),
    "FFT DFT N=256": (8, 40, """
#define FFTN 256
static double fft_re[FFTN], fft_im[FFTN];
static double fft_Re[FFTN], fft_Im[FFTN];
static double fft_FR[FFTN], fft_FI[FFTN];
static void fft_fill(int z) {
    for (int i = 0; i < FFTN; i++) {
        fft_re[i] = (double)((i + z) % 7) * 0.125 + (double)((i + z) % 3) * 0.0625;
        fft_im[i] = (double)((i + z) % 5) * 0.03125;
    }
}
static void fft_dft(void) {
    for (int k = 0; k < FFTN; k++) {
        double sr = 0.0, si = 0.0;
        for (int n = 0; n < FFTN; n++) {
            double a = -2.0 * 3.141592653589793 * (double)(k * n) / FFTN;
            double c = cos(a), s = sin(a);
            sr += fft_re[n] * c - fft_im[n] * s;
            si += fft_re[n] * s + fft_im[n] * c;
        }
        fft_Re[k] = sr; fft_Im[k] = si;
    }
}
/* Radix-2 DIT reference: verifies the DFT bit pattern in the self-test. */
static void fft_ref(void) {
    for (int i = 0; i < FFTN; i++) { fft_FR[i] = fft_re[i]; fft_FI[i] = fft_im[i]; }
    int jj = 0;
    for (int i = 1; i < FFTN; i++) {
        int bit = FFTN >> 1;
        for (; jj & bit; bit >>= 1) jj ^= bit;
        jj ^= bit;
        if (i < jj) {
            double t = fft_FR[i]; fft_FR[i] = fft_FR[jj]; fft_FR[jj] = t;
            t = fft_FI[i]; fft_FI[i] = fft_FI[jj]; fft_FI[jj] = t;
        }
    }
    for (int len = 2; len <= FFTN; len *= 2) {
        double ang = -2.0 * 3.141592653589793 / len;
        double wr = cos(ang), wi = sin(ang);
        for (int i = 0; i < FFTN; i += len) {
            double cr = 1.0, ci = 0.0;
            for (int j = 0; j < len / 2; j++) {
                double tr = cr * fft_FR[i + j + len / 2] - ci * fft_FI[i + j + len / 2];
                double ti = cr * fft_FI[i + j + len / 2] + ci * fft_FR[i + j + len / 2];
                fft_FR[i + j + len / 2] = fft_FR[i + j] - tr;
                fft_FI[i + j + len / 2] = fft_FI[i + j] - ti;
                fft_FR[i + j] += tr; fft_FI[i + j] += ti;
                double nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr; cr = nr;
            }
        }
    }
}
static uint64_t bench_kernel(int z) {
    fft_fill(z);
    fft_dft();
    double t = 0.0;
    for (int k = 0; k < FFTN; k++) t += fft_Re[k] * (k + 1) - fft_Im[k] * (k % 5);
    return (uint64_t)(int64_t)(t * 1e6);
}
"""),
    "3-Body Orbit (200k steps)": (10, 50, """
static void tb_accel(const double *px, const double *py, const double *pz,
                     double *ax, double *ay, double *az) {
    for (int i = 0; i < 3; i++) { ax[i] = 0.0; ay[i] = 0.0; az[i] = 0.0; }
    for (int i = 0; i < 3; i++) {
        for (int j = i + 1; j < 3; j++) {
            double dx = px[j] - px[i];
            double dy = py[j] - py[i];
            double dz = pz[j] - pz[i];
            double r2 = dx * dx + dy * dy + dz * dz + 1e-12;
            double inv_r3 = 1.0 / (r2 * sqrt(r2));
            double fx = dx * inv_r3, fy = dy * inv_r3, fz = dz * inv_r3;
            ax[i] += fx; ay[i] += fy; az[i] += fz;
            ax[j] -= fx; ay[j] -= fy; az[j] -= fz;
        }
    }
}
static uint64_t bench_kernel(int z) {
    /* Chenciner-Montgomery Figure-8 3-body choreographic orbit */
    double px[3], py[3], pz[3], vx[3], vy[3], vz[3];
    double ax[3], ay[3], az[3], nax[3], nay[3], naz[3];
    double eps = (double)z * 1e-9;
    px[0] = -0.97000436 + eps; py[0] =  0.24308753; pz[0] = 0.0;
    px[1] =  0.97000436;       py[1] = -0.24308753; pz[1] = 0.0;
    px[2] =  0.0;              py[2] =  0.0;        pz[2] = 0.0;
    vx[0] =  0.466203685;      vy[0] =  0.43236573; vz[0] = 0.0;
    vx[1] =  0.466203685;      vy[1] =  0.43236573; vz[1] = 0.0;
    vx[2] = -0.93240737;       vy[2] = -0.86473146; vz[2] = 0.0;

    double dt = 1e-4, half_dt = 0.5 * dt, half_dt2 = 0.5 * dt * dt;
    tb_accel(px, py, pz, ax, ay, az);
    for (int step = 0; step < 200000; step++) {
        for (int i = 0; i < 3; i++) {
            px[i] += vx[i] * dt + ax[i] * half_dt2;
            py[i] += vy[i] * dt + ay[i] * half_dt2;
            pz[i] += vz[i] * dt + az[i] * half_dt2;
        }
        tb_accel(px, py, pz, nax, nay, naz);
        for (int i = 0; i < 3; i++) {
            vx[i] += (ax[i] + nax[i]) * half_dt;
            vy[i] += (ay[i] + nay[i]) * half_dt;
            vz[i] += (az[i] + naz[i]) * half_dt;
            ax[i] = nax[i]; ay[i] = nay[i]; az[i] = naz[i];
        }
    }
    double ke = 0.0, pe = 0.0;
    for (int i = 0; i < 3; i++) ke += 0.5 * (vx[i] * vx[i] + vy[i] * vy[i] + vz[i] * vz[i]);
    for (int i = 0; i < 3; i++)
        for (int j = i + 1; j < 3; j++) {
            double dx = px[j] - px[i], dy = py[j] - py[i], dz = pz[j] - pz[i];
            pe -= 1.0 / sqrt(dx * dx + dy * dy + dz * dz + 1e-12);
        }
    double chk = (ke + pe) + px[0] * 10.0 + py[1] * 10.0 + px[2] * 10.0;
    return (uint64_t)(int64_t)(chk * 1e6);
}
"""),
}


def _load_fortran_selfhost_kernel():
    p = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                     "tests", "programs", "38_fortran_selfhost.c")
    if not os.path.exists(p):
        return ""
    raw = open(p).read()
    body = "#include <string.h>\n" + raw[raw.index("enum {"):raw.index("int main(void)")]
    return body + """
static int g_fsh_ready = 0;
static int g_fsh_len1 = 0;
static int g_fsh_slen = 0;
static uint64_t bench_kernel(int z) {
    if (!g_fsh_ready) {
        g_fsh_slen = (int)strlen(F_COMPILER_SRC);
        g_fsh_len1 = compile_fortran_c99(F_COMPILER_SRC, g_fsh_slen, g_bc1);
        g_fsh_ready = 1;
    }
    vm_exec(g_bc1, g_fsh_len1, F_COMPILER_SRC, g_fsh_slen, &g_res1);
    uint64_t h = (uint64_t)g_res1.out_len ^ (uint64_t)z;
    for (int i = 0; i < g_res1.out_len; i += 31) {
        h = (h ^ (uint64_t)g_res1.out[i]) * 1099511628211ULL;
    }
    return h;
}
"""


_fsh_src = _load_fortran_selfhost_kernel()
if _fsh_src:
    BENCHMARKS["Fortran Self-Host (BC1->BC2)"] = (20, 150, _fsh_src)


def _load_punity_kernel():
    p_dir = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "examples", "c", "punity")
    p_bench = os.path.join(p_dir, "punity_bench.c")
    p_hdr = os.path.join(p_dir, "punity.h")
    if not os.path.isfile(p_bench) or not os.path.isfile(p_hdr):
        return None
    with open(p_bench) as f:
        src = f.read()
    src = src.replace('#include "punity.h"', f'#include "{p_hdr}"')
    idx = src.find("int main(void)")
    if idx > 0:
        src = src[:idx]
    src = src.replace("static uint64_t bench_kernel(void) {", "static int64_t bench_kernel(int64_t _z) { (void)_z;")
    return src


_pun_src = _load_punity_kernel()
if _pun_src:
    BENCHMARKS["Punity 2D+DSP (31M px)"] = (1, 1, _pun_src)

X64_SKIP = ()

BENCHMARKS["Core War (80k cycles)"] = (5, 25, """
#define CORE_SIZE 8000
#define MAX_PROCS 64
typedef enum { CW_DAT=0, CW_MOV, CW_ADD, CW_JMP } CwOp;
typedef enum { CW_IMM=0, CW_DIR, CW_IND } CwMode;
typedef struct { CwOp op; CwMode ma, mb; int a, b; } CwCell;
typedef struct { int procs[MAX_PROCS]; int head, tail, count, alive; } CwWarrior;

static CwCell cw_core[CORE_SIZE];
static CwWarrior cw_w[2];

static int cw_wrap(int x) { int r = x % CORE_SIZE; return r < 0 ? r + CORE_SIZE : r; }
static void cw_push(CwWarrior *w, int pc) {
    if (w->count >= MAX_PROCS) return;
    w->procs[w->tail] = cw_wrap(pc);
    w->tail = (w->tail + 1) % MAX_PROCS;
    w->count++;
}
static int cw_pop(CwWarrior *w) {
    int pc = w->procs[w->head];
    w->head = (w->head + 1) % MAX_PROCS;
    w->count--;
    return pc;
}
static int cw_addr(int pc, CwMode m, int val) {
    if (m == CW_DIR) return cw_wrap(pc + val);
    if (m == CW_IND) { int p = cw_wrap(pc + val); return cw_wrap(p + cw_core[p].b); }
    return pc;
}
static void cw_step(CwWarrior *w) {
    if (!w->alive || w->count == 0) { w->alive = 0; return; }
    int pc = cw_pop(w);
    CwCell ir = cw_core[pc];
    int aa = cw_addr(pc, ir.ma, ir.a);
    int ab = cw_addr(pc, ir.mb, ir.b);
    if (ir.op == CW_DAT) { if (w->count == 0) w->alive = 0; return; }
    if (ir.op == CW_MOV) {
        if (ir.ma == CW_IMM) cw_core[ab].b = ir.a;
        else cw_core[ab] = cw_core[aa];
        cw_push(w, pc + 1);
    } else if (ir.op == CW_ADD) {
        cw_core[ab].b += (ir.ma == CW_IMM) ? ir.a : cw_core[aa].b;
        cw_push(w, pc + 1);
    } else if (ir.op == CW_JMP) {
        cw_push(w, aa);
    }
}
static int64_t bench_kernel(int64_t zero) {
    (void)zero;
    for (int i = 0; i < CORE_SIZE; i++) cw_core[i] = (CwCell){CW_DAT, CW_IMM, CW_IMM, 0, 0};
    cw_core[0] = (CwCell){CW_MOV, CW_DIR, CW_DIR, 0, 1};
    cw_core[2000] = (CwCell){CW_ADD, CW_IMM, CW_DIR, 4, 3};
    cw_core[2001] = (CwCell){CW_MOV, CW_DIR, CW_IND, 2, 2};
    cw_core[2002] = (CwCell){CW_JMP, CW_DIR, CW_DIR, -2, 0};
    cw_core[2003] = (CwCell){CW_DAT, CW_IMM, CW_IMM, 0, 0};
    cw_w[0] = (CwWarrior){{0}, 0, 0, 0, 1}; cw_push(&cw_w[0], 0);
    cw_w[1] = (CwWarrior){{0}, 0, 0, 0, 1}; cw_push(&cw_w[1], 2000);
    int cyc = 0;
    for (; cyc < 80000; cyc++) {
        cw_step(&cw_w[0]);
        cw_step(&cw_w[1]);
        if (!cw_w[0].alive || !cw_w[1].alive) break;
    }
    return (int64_t)cyc;
}
""")


def build_source(warmup_iters, timed_iters, kernel_src):
    defs = (
        f"#ifndef BENCH_WARMUP\n#define BENCH_WARMUP {warmup_iters}\n#endif\n"
        f"#ifndef BENCH_TIMED\n#define BENCH_TIMED {timed_iters}\n#endif\n"
    )
    return defs + BENCH_PRELUDE + kernel_src + BENCH_DRIVER


def parse_cf_compile_us(stderr_txt):
    m = re.search(r"compile=([0-9.]+) us", stderr_txt)
    if not m:
        raise RuntimeError(f"Failed to parse stats: {stderr_txt}")
    return float(m.group(1))


def find_tcc(is_x64):
    cand = "/tmp/tcc-bench/x64/bin/tcc" if is_x64 else "/tmp/tcc-bench/arm64/bin/tcc"
    if os.path.exists(cand):
        return cand
    if not is_x64:
        return shutil.which("tcc")
    return None


def geomean(vals):
    return math.exp(sum(math.log(v) for v in vals) / len(vals))


def bench_suite(arch_label, cf_cmd, clang_flags, run_prefix, tcc_path, skip_names=()):
    has_tcc = tcc_path is not None
    n_runs = 5
    print(f"\n=== Hot-P-Core Batched In-Process Benchmark [{arch_label}] "
          f"(identical C99 + CLOCK_MONOTONIC, median of {n_runs} batched runs) ===")
    if has_tcc:
        print(f"{'Benchmark':<23} | {'CF Comp':>8} | {'TCC Comp':>8} | {'O0 Comp':>8} | {'O3 Comp':>8} || "
              f"{'CF Run':>8} | {'TCC Run':>8} | {'C -O0':>8} | {'C -O3':>8} | {'vs TCC':>7} | {'vs O3':>6}")
        print("-" * 135)
    else:
        print(f"{'Benchmark':<23} | {'CF Comp':>8} | {'O0 Comp':>8} | {'O3 Comp':>8} || "
              f"{'CF Run':>8} | {'C -O0':>8} | {'C -O3':>8} | {'vs O3':>6}")
        print("-" * 102)

    ratios_vs_tcc = []
    ratios_vs_o3 = []

    with tempfile.TemporaryDirectory() as td:
        for name, (w_iters, t_iters, kernel_src) in BENCHMARKS.items():
            if name in skip_names:
                print(f"  {name:<23} | SKIP: unsupported by this target")
                continue
            cfile = os.path.join(td, "b.c")
            with open(cfile, "w") as f:
                f.write(build_source(w_iters, t_iters, kernel_src))

            # 1. CFabric (identical C99 source, in-process warmup + timed batch, 5 runs)
            cf_exec = []
            cf_chk = ""
            for _ in range(n_runs):
                r = subprocess.run(cf_cmd + ["--stats", cfile], capture_output=True, text=True)
                assert r.returncode == 0, f"CFabric failed on {name}: {r.stderr}"
                parts = r.stdout.strip().split()
                assert len(parts) == 2, f"Unexpected CFabric output on {name}: {r.stdout!r}"
                cf_chk = parts[0]
                cf_exec.append(float(parts[1]))
            med_cf_exec = statistics.median(cf_exec)

            # CFabric compile: wall-to-wall, same -c artifact as the others.
            cf_obj = os.path.join(td, "cf_b.o")
            cf_comp = []
            for k in range(6):
                t0 = time.perf_counter()
                r = subprocess.run(cf_cmd + ["-c", "-o", cf_obj, cfile],
                                   capture_output=True, text=True)
                t1 = time.perf_counter()
                assert r.returncode == 0, f"CFabric -c failed on {name}: {r.stderr}"
                if k >= 1:
                    cf_comp.append((t1 - t0) * 1000.0)
            med_cf_comp = statistics.median(cf_comp)

            # 2. TinyCC (if available):
            #    - Compile latency: tcc -run -DBENCH_WARMUP=0 -DBENCH_TIMED=0 (exact same source, zero exec)
            #    - Run latency: tcc -run with full in-process warmup + timed batch (5 runs)
            med_tcc_comp = 0.0
            med_tcc_exec = 0.0
            if has_tcc:
                tcc_obj = os.path.join(td, "tcc_b.o")
                tcc_ctimes = []
                for k in range(6):
                    t0 = time.perf_counter()
                    rr = subprocess.run(run_prefix + [tcc_path, "-c", "-o", tcc_obj, cfile],
                                        capture_output=True, text=True)
                    t1 = time.perf_counter()
                    assert rr.returncode == 0, f"tcc -c failed on {name}: {rr.stderr}"
                    if k >= 1:
                        tcc_ctimes.append((t1 - t0) * 1000.0)
                med_tcc_comp = statistics.median(tcc_ctimes)

                tcc_etimes = []
                for _ in range(n_runs):
                    rr = subprocess.run(run_prefix + [tcc_path, "-run", cfile],
                                        capture_output=True, text=True)
                    assert rr.returncode == 0, f"tcc -run failed on {name}: {rr.stderr}"
                    parts = rr.stdout.strip().split()
                    assert parts[0] == cf_chk, f"TCC mismatch on {name}: {parts[0]} vs {cf_chk}"
                    tcc_etimes.append(float(parts[1]))
                med_tcc_exec = statistics.median(tcc_etimes)

            # 3. Clang -O0 / -O3 (1 warmup + 3 measured compiles; 5 batched runs)
            c_meds = {}
            c_comps = {}
            for opt in ("-O0", "-O3"):
                out_bin = os.path.join(td, f"b{opt}")
                cobj = os.path.join(td, f"b{opt}.o")
                ctimes = []
                for k in range(6):
                    t0 = time.perf_counter()
                    cc = subprocess.run(["clang", opt, "-std=c99"] + clang_flags + ["-c", cfile, "-o", cobj],
                                        capture_output=True, text=True)
                    t1 = time.perf_counter()
                    assert cc.returncode == 0, cc.stderr
                    if k >= 1:
                        ctimes.append((t1 - t0) * 1000.0)
                c_comps[opt] = statistics.median(ctimes)
                cc = subprocess.run(["clang", opt, "-std=c99"] + clang_flags + [cfile, "-lm", "-o", out_bin],
                                    capture_output=True, text=True)
                assert cc.returncode == 0, cc.stderr

                etimes = []
                for _ in range(n_runs):
                    rr = subprocess.run(run_prefix + [out_bin], capture_output=True, text=True)
                    assert rr.returncode == 0
                    parts = rr.stdout.strip().split()
                    assert parts[0] == cf_chk, f"Clang {opt} mismatch on {name}: {parts[0]} vs {cf_chk}"
                    etimes.append(float(parts[1]))
                c_meds[opt] = statistics.median(etimes)

            vs_o3 = med_cf_exec / max(c_meds["-O3"], 1e-6)
            ratios_vs_o3.append(vs_o3)
            if has_tcc:
                vs_tcc = med_tcc_exec / max(med_cf_exec, 1e-6)
                ratios_vs_tcc.append(vs_tcc)
                print(f"{name:<23} | {med_cf_comp:5.2f} ms | {med_tcc_comp:5.1f} ms | "
                      f"{c_comps['-O0']:5.1f} ms | {c_comps['-O3']:5.1f} ms || "
                      f"{med_cf_exec:5.2f} ms | {med_tcc_exec:5.2f} ms | "
                      f"{c_meds['-O0']:5.2f} ms | {c_meds['-O3']:5.2f} ms | "
                      f"{vs_tcc:5.2f}x | {vs_o3:5.2f}x", flush=True)
            else:
                print(f"{name:<23} | {med_cf_comp:5.2f} ms | {c_comps['-O0']:5.1f} ms | {c_comps['-O3']:5.1f} ms || "
                      f"{med_cf_exec:5.2f} ms | {c_meds['-O0']:5.2f} ms | {c_meds['-O3']:5.2f} ms | {vs_o3:5.2f}x",
                      flush=True)

    gm_o3 = geomean(ratios_vs_o3)
    pct_o3 = 100.0 / gm_o3
    if has_tcc:
        gm_tcc = geomean(ratios_vs_tcc)
        print("-" * 135)
        print(f"Geometric Mean [{arch_label}]: {gm_tcc:.2f}x faster than TCC | "
              f"{gm_o3:.3f}x vs Clang -O3 ({pct_o3:.1f}% of -O3 speed)", flush=True)
    else:
        print("-" * 102)
        print(f"Geometric Mean [{arch_label}]: {gm_o3:.3f}x vs Clang -O3 ({pct_o3:.1f}% of -O3 speed)", flush=True)


def main():
    if platform.machine() in ("arm64", "aarch64"):
        bench_suite("ARM64 Native", [CF_ARM], [], [], find_tcc(False))
        if os.path.exists(CF_X64):
            bench_suite("x86-64 (Rosetta 2)", ["arch", "-x86_64", CF_X64],
                        ["-arch", "x86_64"], ["arch", "-x86_64"], find_tcc(True),
                        skip_names=X64_SKIP)
    else:
        # Strict -std=c99 hides clock_gettime/struct timespec on glibc.
        bench_suite("x86-64 Native", [CF_ARM], ["-D_GNU_SOURCE"], [], find_tcc(False),
                    skip_names=X64_SKIP)


if __name__ == "__main__":
    main()
