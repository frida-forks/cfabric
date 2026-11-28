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
    "Sudoku MRV (3 hard)": TIMER_PRELUDE + """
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
int main(void) {
    bench_start();
    uint64_t chk = 0;
    reset_board();
    set_row(0, 1530070000LL); set_row(1, 1600195000LL); set_row(2, 1098000060LL);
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
    bench_end(chk);
    return 0;
}
""",
    "Sudoku DLX+FC (4 hard)": TIMER_PRELUDE + """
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
int main(void) {
    bench_start();
    init_topology();
    int64_t sum_nodes = 0, sum_fc = 0, ok = 1;
    reset_puzzle();
    set_row(0, 1800000000LL); set_row(1, 1003600000LL); set_row(2, 1070090200LL);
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
    bench_end((uint64_t)(ok * (sum_nodes * 1000 + sum_fc)));
    return 0;
}
""",
    "Merge Sort N=100k": TIMER_PRELUDE + """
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
int main(void) {
    bench_start();
    int n = 100000;
    int32_t *a   = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    int32_t *tmp = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    uint32_t rng = 0x12345678u;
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
    bench_end(ok ? h : 0ULL);
    return 0;
}
""",
    "Quick Sort N=100k": TIMER_PRELUDE + """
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
int main(void) {
    bench_start();
    int n = 100000;
    int32_t *a = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    uint32_t rng = 0x12345678u;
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
    bench_end(ok ? h : 0ULL);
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
