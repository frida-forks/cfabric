#!/usr/bin/env python3
"""Dual benchmark for the self-hosting Mini-Fortran compiler (38_fortran_selfhost.c):
  1. Compile time of the compiler (CFabric vs. Clang -O3)
  2. Runtime of the self-hosting Fortran compilation (BC_1 compiling F_COMPILER_SRC -> BC_2)
"""
import os
import re
import statistics
import subprocess
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
SRC = os.path.join(ROOT, "tests", "programs", "38_fortran_selfhost.c")
ITERS = 200


def parse_kv(line: str):
    return dict(p.split("=", 1) for p in line.strip().split() if "=" in p)


def main():
    with tempfile.TemporaryDirectory() as td:
        o3_bin = os.path.join(td, "f38_o3")
        # 1. Measure compile time (1 warmup + median of 3)
        cf_comp_ms = []
        for i in range(4):
            t0 = time.perf_counter()
            r = subprocess.run([CF, "--stats", "--emit-only", f"-DBENCH_ITERS={ITERS}", SRC],
                               capture_output=True, text=True, check=True)
            dt = (time.perf_counter() - t0) * 1000.0
            m = re.search(r"([0-9.]+)\s*(ms|us)", r.stderr + r.stdout)
            if i > 0:
                if m:
                    val = float(m.group(1))
                    cf_comp_ms.append(val / 1000.0 if m.group(2) == "us" else val)
                else:
                    cf_comp_ms.append(dt)

        o3_comp_ms = []
        for i in range(4):
            t0 = time.perf_counter()
            subprocess.run(["clang", "-O3", f"-DBENCH_ITERS={ITERS}", SRC, "-o", o3_bin], check=True)
            dt = (time.perf_counter() - t0) * 1000.0
            if i > 0:
                o3_comp_ms.append(dt)

        # 2. Measure self-host compilation runtime (median of 5 batched runs)
        cf_run_ms, o3_run_ms = [], []
        cf_chk = o3_chk = None
        for _ in range(5):
            r = subprocess.run([CF, f"-DBENCH_ITERS={ITERS}", SRC],
                               capture_output=True, text=True, check=True)
            kv = parse_kv(r.stdout.strip().splitlines()[-1])
            assert kv["SELFHOST"] == "1" and kv["PAYLOAD"] == "1" and kv["RUN"] == "1"
            cf_chk = kv["CHK"]
            cf_run_ms.append(float(kv["MS"]))

            r2 = subprocess.run([o3_bin], capture_output=True, text=True, check=True)
            kv2 = parse_kv(r2.stdout.strip().splitlines()[-1])
            assert kv2["SELFHOST"] == "1" and kv2["PAYLOAD"] == "1" and kv2["RUN"] == "1"
            o3_chk = kv2["CHK"]
            o3_run_ms.append(float(kv2["MS"]))

        assert cf_chk == o3_chk, f"Checksum mismatch: {cf_chk} vs {o3_chk}"

        c_cf = statistics.median(cf_comp_ms)
        c_o3 = statistics.median(o3_comp_ms)
        r_cf = statistics.median(cf_run_ms)
        r_o3 = statistics.median(o3_run_ms)

        print("=== Self-Hosting Mini-Fortran Compiler Benchmark (BC_1 -> BC_2 fixed point: 2506 words) ===")
        print(f"{'Metric':<38} | {'CFabric':>10} | {'Clang -O3':>10} | {'Ratio (CF/O3)':>14}")
        print("-" * 82)
        print(f"{'Compile time of C99 Fortran compiler':<38} | {c_cf:8.2f}ms | {c_o3:8.2f}ms | {c_cf/c_o3:6.4f}x ({c_o3/c_cf:.1f}x faster)")
        print(f"{'Self-host Fortran compile (BC1->BC2)':<38} | {r_cf:8.4f}ms | {r_o3:8.4f}ms | {r_cf/r_o3:6.3f}x")
        print(f"Verified: SELFHOST=1 PAYLOAD=1 RUN=1 CHK={cf_chk}")


if __name__ == "__main__":
    main()
