#!/usr/bin/env python3
"""RISC-V 64-bit (RV64IMAFD) benchmark: CFabric vs GCC vs Clang.

Why bare metal: there is no RISC-V hardware and no qemu-riscv64 user-mode
emulator on this host, so every candidate is compiled to a freestanding RV64
image and booted on `qemu-system-riscv64 -M virt`. Instruction counts are
measured *inside the guest* by reading the `mtime` MMIO register around the
kernel, with QEMU running under `-icount shift=0`. In that mode virtual time
advances by 1 ns per executed instruction and QEMU virt's 10 MHz timebase makes
one `mtime` tick exactly 100 retired instructions, which gives a deterministic,
host-independent work metric (verified by repeating runs).

Competitors:
  CFabric  ./cfabric --bare-metal --arch=rv64         (its own M-mode stub)
  GCC      riscv64-elf-gcc      -march=rv64gc -mabi=lp64d -O2 / -O3
  Clang    clang --target=riscv64-unknown-elf           -O2 / -O3
TinyCC is omitted: it has no RISC-V backend.

The benchmark kernels are reused verbatim from benchmark_vs_clang.py; only the
harness around them differs:
  - malloc/free are mapped onto a static bump arena (no libc on bare metal)
  - sqrt maps to fsqrt.d on all three (CFabric builtin, __builtin_sqrt)
  - floor maps to a plain-C helper on all three (GCC's riscv64 backend lowers
    __builtin_floor to a libm call, and this toolchain ships no newlib, so a
    shared helper is the only symmetric option)
  - the timed region is one kernel invocation; workload size comes from the
    kernel's own `z` parameter (see Z_OVERRIDE)
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
CF = os.path.join(ROOT, "cfabric")
LINK_LD = os.path.join(HERE, "link.ld")
START_S = os.path.join(HERE, "start.S")
BUILD = os.path.join(HERE, "build")

sys.path.insert(0, os.path.join(ROOT, "bench"))
from benchmark_vs_clang import BENCHMARKS  # noqa: E402

GCC = shutil.which("riscv64-elf-gcc")
QEMU = shutil.which("qemu-system-riscv64")


def find_riscv_clang():
    """Apple clang has no RISC-V target, so probe candidates until one works."""
    cands = ["/opt/homebrew/opt/llvm/bin/clang", "/usr/local/opt/llvm/bin/clang",
             shutil.which("clang"), shutil.which("clang-23"), shutil.which("clang-22")]
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "p.c")
        with open(src, "w") as f:
            f.write("int f(int x){return x+1;}\n")
        for c in cands:
            if not c or not os.path.exists(c):
                continue
            r = subprocess.run([c, "--target=riscv64-unknown-elf", "-march=rv64gc",
                                "-mabi=lp64d", "-c", src, "-o", os.path.join(td, "p.o")],
                               capture_output=True, text=True)
            if r.returncode == 0:
                return c
    return None


CLANG = find_riscv_clang()

# Per-benchmark workload tweak (kernel `z` argument). Only fib is scaled down:
# fib(35) is ~300M instructions per invocation, which makes the whole run slow.
Z_OVERRIDE = {
    "fib(35)": -5,          # -> fib(30)
}
DISPLAY = {
    "fib(35)": "fib(30)",
}

PRELUDE = r"""
#include <stdint.h>
#include <stddef.h>

#define UART0 0x10000000ULL
#define MTIME 0x200BFF8ULL

/* --- console ------------------------------------------------------------- */
static void bm_putc(char c) { *(volatile uint8_t *)UART0 = (uint8_t)c; }
static void bm_puts(const char *s) { while (*s) bm_putc(*s++); }
static void bm_put_u64(uint64_t v) {
    char buf[24];
    int n = 0;
    if (v == 0) { bm_putc('0'); return; }
    while (v > 0) { buf[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0) bm_putc(buf[--n]);
}
static void bm_put_hex(uint64_t v) {
    static const char d[] = "0123456789abcdef";
    bm_puts("0x");
    for (int i = 60; i >= 0; i -= 4) bm_putc(d[(v >> i) & 0xF]);
}

/* --- deterministic work metric: 1 tick == 100 instructions under
 *     `-icount shift=0` (QEMU virt mtime is a 10 MHz timebase) ------------ */
static uint64_t bm_ticks(void) { return *(volatile uint64_t *)MTIME; }

/* --- libc shims ---------------------------------------------------------- */
#define BM_ARENA_BYTES (4u * 1024u * 1024u)
static uint8_t bm_arena[BM_ARENA_BYTES];
static size_t  bm_arena_used = 0;

static void *bm_alloc(size_t n) {
    size_t base = (bm_arena_used + 15u) & ~(size_t)15u;
    if (base + n > BM_ARENA_BYTES) return (void *)0;
    bm_arena_used = base + n;
    return (void *)(bm_arena + base);
}
#define malloc(n) bm_alloc(n)
#define free(p)   ((void)(p))

/* floor(): identical plain-C definition on every compiler (see header). */
static double bm_floor(double x) {
    double t = (double)(int64_t)x;
    return (t > x) ? (t - 1.0) : t;
}
#define floor(x) bm_floor(x)

#ifdef __CFABRIC__
#define sqrt(x) sqrt(x)              /* CFabric: FSQRT.D */
#else
#define sqrt(x) __builtin_sqrt(x)    /* gcc/clang: fsqrt.d */
#endif
"""

DRIVER = r"""
/* A volatile zero defeats GCC/Clang interprocedural constant propagation on
 * `static uint64_t bench_kernel(int)`, which would otherwise precompute the
 * whole benchmark at compile time (measured: 0 instructions retired). */
static volatile int bm_zero = 0;

int main(void) {
    /* one warm, untimed invocation so page/branch state is comparable */
    volatile uint64_t sink = bench_kernel(bm_zero);
    uint64_t t0 = bm_ticks();
    uint64_t chk = bench_kernel(BM_Z + bm_zero);
    uint64_t t1 = bm_ticks();
    bm_put_hex(t1 - t0);
    bm_puts(" ");
    bm_put_hex(chk + (sink & 0u));
    bm_puts("\n");
    return 0;
}
"""

# FMA contraction is left at each compiler's default: CFabric always fuses
# a*b+c into fmadd, so the references must be allowed to as well. All engines
# still produce bit-identical checksums for every benchmark (verified).
# --zbb switches the whole run to the RV64GC+Zbb profile: CFabric gets --zbb, the
# references get -march=rv64gc_zbb, and QEMU is told the CPU has the extension.
ZBB = "--zbb" in sys.argv
MARCH = "rv64gc_zbb" if ZBB else "rv64gc"
CF_FLAGS = ["--bare-metal", "--arch=rv64"] + (["--zbb"] if ZBB else [])
QEMU_CPU = ["-cpu", "rv64,zbb=true"] if ZBB else []

GCC_FLAGS = ["-march=" + MARCH, "-mabi=lp64d", "-mcmodel=medany", "-ffreestanding",
             "-fno-math-errno", "-fno-common", "-nostdlib",
             "-Wl,--no-warn-rwx-segments", "-T", LINK_LD]
CLANG_FLAGS = ["--target=riscv64-unknown-elf", "-march=" + MARCH, "-mabi=lp64d",
               "-mcmodel=medany", "-ffreestanding", "-fno-math-errno",
               "-fno-common", "-nostdlib", "-fuse-ld=lld", "-T", LINK_LD]


def run(cmd, timeout=180):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def make_source(name, kernel_src):
    z = Z_OVERRIDE.get(name, 0)
    return PRELUDE + "\n#define BM_Z (%d)\n" % z + kernel_src + DRIVER


def build_all(name, kernel_src, td):
    src = os.path.join(td, "bench.c")
    with open(src, "w") as f:
        f.write(make_source(name, kernel_src))
    out = {}

    elf = os.path.join(td, "cf.elf")
    run([CF] + CF_FLAGS + ["-o", elf, src])   # warm-up
    times = []
    for _ in range(3):
        t0 = time.perf_counter()
        r = run([CF] + CF_FLAGS + ["-o", elf, src])
        times.append((time.perf_counter() - t0) * 1000.0)
    if r.returncode != 0:
        raise RuntimeError(f"CFabric build failed: {r.stderr}")
    out["CFabric"] = (elf, sorted(times)[1])

    if GCC:
        for opt in ("-O2", "-O3"):
            elf = os.path.join(td, "gcc%s.elf" % opt)
            run([GCC, opt] + GCC_FLAGS + ["-o", elf, START_S, src])   # warm-up
            times = []
            for _ in range(3):
                t0 = time.perf_counter()
                r = run([GCC, opt] + GCC_FLAGS + ["-o", elf, START_S, src])
                times.append((time.perf_counter() - t0) * 1000.0)
            if r.returncode != 0:
                raise RuntimeError(f"gcc {opt} build failed: {r.stderr}")
            out["GCC %s" % opt] = (elf, sorted(times)[1])

    if CLANG:
        for opt in ("-O2", "-O3"):
            elf = os.path.join(td, "clang%s.elf" % opt)
            run([CLANG, opt] + CLANG_FLAGS + ["-o", elf, START_S, src])  # warm-up
            times = []
            for _ in range(3):
                t0 = time.perf_counter()
                r = run([CLANG, opt] + CLANG_FLAGS + ["-o", elf, START_S, src])
                times.append((time.perf_counter() - t0) * 1000.0)
            if r.returncode != 0:
                raise RuntimeError(f"clang {opt} build failed: {r.stderr}")
            out["Clang %s" % opt] = (elf, sorted(times)[1])
    return out


def load_size(elf):
    """Sum of PT_LOAD file sizes: the bytes actually shipped in the image.

    Used instead of `size` because the CFabric bare-metal writer emits program
    headers only (no section table), so binutils size reports nothing for it.
    """
    data = open(elf, "rb").read()
    if data[0:4] != b"\x7fELF" or data[4] != 2:
        return 0
    phoff = int.from_bytes(data[0x20:0x28], "little")
    phentsize = int.from_bytes(data[0x36:0x38], "little")
    phnum = int.from_bytes(data[0x38:0x3A], "little")
    total = 0
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type = int.from_bytes(data[off:off + 4], "little")
        p_filesz = int.from_bytes(data[off + 32:off + 40], "little")
        if p_type == 1:                      # PT_LOAD
            total += p_filesz
    return total


def run_ticks(elf, repeat=2):
    vals = []
    for _ in range(repeat):
        r = run([QEMU, "-M", "virt", "-bios", "none", "-nographic",
                 "-icount", "shift=0"] + QEMU_CPU + ["-kernel", elf], timeout=300)
        m = re.search(r"^(0x[0-9a-f]+) (0x[0-9a-f]+)$", r.stdout, re.M)
        if not m:
            raise RuntimeError(f"no measurement from {os.path.basename(elf)}: "
                               f"stdout={r.stdout!r} stderr={r.stderr!r}")
        vals.append((int(m.group(1), 16), int(m.group(2), 16)))
    ticks = {v[0] for v in vals}
    if len(ticks) != 1:
        raise RuntimeError(f"non-deterministic tick count for {elf}: {vals}")
    return vals[0][0], vals[0][1]


def main():
    if not os.path.exists(CF):
        print("cfabric not built; run `make` first")
        return 1
    if not GCC or not CLANG or not QEMU:
        print("missing toolchain: need riscv64-elf-gcc, clang (with a riscv64 target) "
              "and qemu-system-riscv64")
        return 1

    os.makedirs(BUILD, exist_ok=True)
    print("profile: %s (CFabric %s)" % (MARCH, " ".join(CF_FLAGS)))
    engines = None
    rows = []
    agree = 0
    for name, (_wu, _ti, kernel) in BENCHMARKS.items():
        with tempfile.TemporaryDirectory(dir=BUILD) as td:
            built = build_all(name, kernel, td)
            engines = list(built.keys())
            res = {}
            checks = {}
            for eng, (elf, cms) in built.items():
                ticks, chk = run_ticks(elf)
                res[eng] = (ticks * 100, load_size(elf), cms)
                checks[eng] = chk
        rows.append((DISPLAY.get(name, name), res, checks))
        cf = res["CFabric"][0]
        print("  %-26s CFabric %12s insn   " % (DISPLAY.get(name, name), f"{cf:,}")
              + "  ".join("%s=%6s" % (e, f"{res[e][0]:,}")
                          for e in engines if e != "CFabric"))
        distinct = set(checks.values())
        if len(distinct) == 1:
            agree += 1
        else:
            print("    [note] checksum differs across engines (FP contraction):")
            for e in engines:
                print("           %-10s 0x%016x" % (e, checks[e]))

    # ---- tables ----
    print("\n### Instructions retired per kernel invocation (lower is better)\n")
    hdr = "| Benchmark | " + " | ".join(engines) + " | CFabric vs best |"
    print(hdr)
    print("| " + " | ".join([":---"] * (len(engines) + 2)) + " |")
    for name, res, _ in rows:
        cf = res["CFabric"][0]
        best = max(1, min(res[e][0] for e in engines))
        cells = []
        for e in engines:
            v = res[e][0]
            cells.append("**%s**" % f"{v:,}" if v == best else f"{v:,}")
        print("| %s | %s | %.3f |" % (name, " | ".join(cells), cf / best))

    print("\n### Loadable image size, bytes (lower is better)\n")
    print("| Benchmark | " + " | ".join(engines) + " |")
    print("| " + " | ".join([":---"] * (len(engines) + 1)) + " |")
    for name, res, _ in rows:
        print("| %s | %s |" % (name, " | ".join(f"{res[e][1]:,}" for e in engines)))

    print("\n### Compile time, ms (lower is better)\n")
    print("| Benchmark | " + " | ".join(engines) + " |")
    print("| " + " | ".join([":---"] * (len(engines) + 1)) + " |")
    for name, res, _ in rows:
        print("| %s | %s |" % (name, " | ".join("%.1f" % res[e][2] for e in engines)))

    # ---- geometric means ----
    import math

    def geo(idx):
        return {e: math.exp(sum(math.log(max(r[1][e][idx], 1e-9)) for r in rows) / len(rows))
                for e in engines}

    g_insn = geo(0)
    g_size = geo(1)
    g_time = geo(2)
    cf = g_insn["CFabric"]
    print("\n### Geometric mean\n")
    print("| Metric | " + " | ".join(engines) + " |")
    print("| " + " | ".join([":---"] * (len(engines) + 1)) + " |")
    print("| Instructions | " + " | ".join("%.0f" % g_insn[e] for e in engines) + " |")
    print("| Image bytes | " + " | ".join("%.0f" % g_size[e] for e in engines) + " |")
    print("| Compile ms | " + " | ".join("%.2f" % g_time[e] for e in engines) + " |")
    print("\nChecksums identical across all %d engines: %d/%d benchmarks"
          % (len(engines), agree, len(rows)))
    print("CFabric instructions vs GCC -O2: %.3fx; vs Clang -O2: %.3fx (1.000 = parity, "
          "<1 = CFabric needs fewer instructions)"
          % (cf / g_insn.get("GCC -O2", cf), cf / g_insn.get("Clang -O2", cf)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
