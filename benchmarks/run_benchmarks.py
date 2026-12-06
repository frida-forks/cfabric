#!/usr/bin/env python3
"""
CFabric Milestone 8: Reproducible Performance Benchmark Suite.

Measures:
  - Hardware & toolchain specifications
  - Compiler startup time
  - Compilation time (CFabric -O0/-O2, Clang -O2, GCC -O2, TinyCC if available)
  - Generated executable size
  - Native execution performance (median of 3 runs, verifying identical stdout)
  - Verilog generation time, file size, line count, and Verilator lint status
  - FPGA synthesis/timing (if yosys is available; otherwise explicitly reported as unavailable)

Outputs machine-readable JSON to benchmarks/results.json.
"""
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

CFABRIC = os.path.abspath("./cfabric")
OUT_JSON = os.path.abspath("benchmarks/results.json")

WORKLOADS = {
    "loop_licm_dsp": r"""
#include <stdio.h>
int main(void) {
    int sum = 0;
    int a = 13, b = 29;
    for (int outer = 0; outer < 200; outer++) {
        for (int i = 0; i < 50000; i++) {
            int inv = (a * b) + (a ^ b);
            sum += (i & 255) + inv;
        }
    }
    printf("%d\n", sum);
    return 0;
}
""",
    "prime_sieve": r"""
#include <stdio.h>
#define N 50000
int main(void) {
    static char is_p[N];
    for (int i = 2; i < N; i++) is_p[i] = 1;
    for (int p = 2; p * p < N; p++) {
        if (is_p[p]) {
            for (int m = p * p; m < N; m += p) is_p[m] = 0;
        }
    }
    int count = 0;
    for (int i = 2; i < N; i++) count += is_p[i];
    printf("%d\n", count);
    return 0;
}
""",
    "matrix_mul_int": r"""
#include <stdio.h>
#define M 48
int main(void) {
    static int A[M * M], B[M * M], C[M * M];
    for (int i = 0; i < M * M; i++) {
        A[i] = (i * 7 + 3) & 255;
        B[i] = (i * 11 + 5) & 255;
    }
    for (int i = 0; i < M; i++) {
        for (int j = 0; j < M; j++) {
            int acc = 0;
            for (int k = 0; k < M; k++) {
                acc += A[i * M + k] * B[k * M + j];
            }
            C[i * M + j] = acc;
        }
    }
    printf("%d\n", C[0] + C[M * M - 1]);
    return 0;
}
""",
}

VERILOG_KERNELS = {
    "fir_4tap": r"""
int fir_4tap(int x0, int x1, int x2, int x3) {
    return x0 * 1 + x1 * 2 + x2 * 3 + x3 * 4;
}
int main(void) { return fir_4tap(1, 2, 3, 4); }
""",
    "gcd_iter": r"""
int gcd(int a, int b) {
    while (b != 0) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}
int main(void) { return gcd(48, 18); }
""",
}

def cmd_version(cmd):
    if not shutil.which(cmd[0]):
        return None
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=10)
        out = (r.stdout or r.stderr).strip().splitlines()
        return out[0] if out else "unknown"
    except Exception:
        return None

def time_cmd(cmd, runs=3, env=None):
    times_ms = []
    last = None
    for _ in range(runs):
        t0 = time.perf_counter()
        last = subprocess.run(cmd, capture_output=True, text=True, timeout=60, env=env)
        dt = (time.perf_counter() - t0) * 1000.0
        if last.returncode != 0 and cmd[0] != CFABRIC:
            raise RuntimeError(f"Command failed: {' '.join(cmd)}\n{last.stderr}")
        times_ms.append(dt)
    return round(statistics.median(times_ms), 3), last

def main():
    if not os.path.exists(CFABRIC):
        print("Error: ./cfabric not found. Build first.", file=sys.stderr)
        sys.exit(1)

    tcc_bin = shutil.which("tcc") or ("/tmp/tcc" if os.path.exists("/tmp/tcc") else None)
    yosys_bin = shutil.which("yosys") or ("/opt/homebrew/bin/yosys" if os.path.exists("/opt/homebrew/bin/yosys") else None)

    results = {
        "environment": {
            "platform": platform.platform(),
            "machine": platform.machine(),
            "cpu_brand": cmd_version(["sysctl", "-n", "machdep.cpu.brand_string"]) or platform.processor(),
            "cpu_cores": os.cpu_count(),
            "tools": {
                "cfabric": cmd_version([CFABRIC, "--version"]),
                "clang": cmd_version(["clang", "--version"]),
                "gcc": cmd_version(["gcc", "--version"]),
                "tcc": cmd_version([tcc_bin, "-v"]) if tcc_bin else None,
                "verilator": cmd_version(["verilator", "--version"]),
                "yosys": cmd_version([yosys_bin, "-V"]) if yosys_bin else None,
            },
        },
        "startup_ms": None,
        "workloads": {},
        "verilog": {},
    }

    # 1. Compiler startup time (empty main)
    startup_ms, _ = time_cmd([CFABRIC, "-e", "int main(void){return 0;}"], runs=5)
    results["startup_ms"] = startup_ms
    print(f"[STARTUP] cfabric: {startup_ms} ms")

    compilers = [("cfabric_O0", [CFABRIC, "--stats", "--exe", "-O0"]),
                 ("cfabric_O2", [CFABRIC, "--stats", "--exe", "-O2"])]
    if shutil.which("clang"):
        compilers.append(("clang_O2", ["clang", "-O2"]))
    if shutil.which("gcc"):
        compilers.append(("gcc_O2", ["gcc", "-O2"]))
    if tcc_bin:
        compilers.append(("tcc", [tcc_bin]))

    with tempfile.TemporaryDirectory() as tmp:
        # 2. Native compile + execution benchmarks
        for wname, code in WORKLOADS.items():
            src = os.path.join(tmp, f"{wname}.c")
            with open(src, "w") as f:
                f.write(code)
            wres = {}
            ref_out = None
            for cname, base_cmd in compilers:
                bin_path = os.path.join(tmp, f"{wname}_{cname}")
                compile_ms, comp_res = time_cmd(base_cmd + [src, "-o", bin_path], runs=3)
                exec_ms, run_res = time_cmd([bin_path], runs=3)
                size_bytes = os.path.getsize(bin_path)
                if ref_out is None:
                    ref_out = run_res.stdout
                elif run_res.stdout != ref_out:
                    raise AssertionError(f"Output mismatch for {wname} on {cname}: {run_res.stdout!r} != {ref_out!r}")
                entry = {
                    "compile_ms": compile_ms,
                    "exec_ms": exec_ms,
                    "exe_bytes": size_bytes,
                }
                if cname.startswith("cfabric"):
                    stderr_txt = comp_res.stderr or comp_res.stdout or ""
                    m = re.search(r"compile=([\d.]+)\s*us", stderr_txt)
                    if m:
                        entry["internal_compile_ms"] = round(float(m.group(1)) / 1000.0, 3)
                    pm = re.search(
                        r"parse=([\d.]+)\s+ir=([\d.]+)\s+opt=([\d.]+)\s+codegen=([\d.]+)",
                        stderr_txt,
                    )
                    if pm:
                        entry["phases_ms"] = {
                            "parse": round(float(pm.group(1)) / 1000.0, 3),
                            "ir_gen": round(float(pm.group(2)) / 1000.0, 3),
                            "opt": round(float(pm.group(3)) / 1000.0, 3),
                            "codegen": round(float(pm.group(4)) / 1000.0, 3),
                        }
                wres[cname] = entry
                ic_str = f" (internal={entry['internal_compile_ms']:.2f} ms)" if "internal_compile_ms" in entry else ""
                print(f"[{wname}] {cname:10s}: compile={compile_ms:6.2f} ms{ic_str} | exec={exec_ms:6.2f} ms | size={size_bytes} B")
            results["workloads"][wname] = wres

        # 3. Verilog generation benchmarks
        for kname, code in VERILOG_KERNELS.items():
            src = os.path.join(tmp, f"{kname}.c")
            v_path = os.path.join(tmp, f"{kname}.v")
            with open(src, "w") as f:
                f.write(code)
            vgen_ms, _ = time_cmd([CFABRIC, "--verilog", src, "-o", v_path], runs=3)
            with open(v_path) as f:
                v_lines = len(f.readlines())
            v_bytes = os.path.getsize(v_path)
            lint_ok = None
            if shutil.which("verilator"):
                lint = subprocess.run(["verilator", "--lint-only", v_path], capture_output=True, text=True)
                lint_ok = (lint.returncode == 0)
            yosys_stats = "yosys_not_installed"
            if yosys_bin:
                ys = subprocess.run(
                    [yosys_bin, "-q", "-p", f"read_verilog {v_path}; synth; stat"],
                    capture_output=True, text=True, timeout=60
                )
                if ys.returncode == 0:
                    cells_m = re.search(r"Number of cells:\s+(\d+)", ys.stdout)
                    wires_m = re.search(r"Number of wires:\s+(\d+)", ys.stdout)
                    yosys_stats = {
                        "cells": int(cells_m.group(1)) if cells_m else None,
                        "wires": int(wires_m.group(1)) if wires_m else None,
                    }
                else:
                    yosys_stats = {"error": ys.stderr.strip()[:200]}
            nextpnr_bin = shutil.which("nextpnr-ice40") or (
                "/opt/homebrew/bin/nextpnr-ice40" if os.path.exists("/opt/homebrew/bin/nextpnr-ice40") else None
            )
            if yosys_bin and nextpnr_bin and isinstance(yosys_stats, dict) and "error" not in yosys_stats:
                json_path = os.path.join(tmp, f"{kname}.json")
                ys_ice = subprocess.run(
                    [yosys_bin, "-q", "-p", f"read_verilog {v_path}; synth_ice40 -json {json_path}"],
                    capture_output=True, text=True, timeout=60
                )
                if ys_ice.returncode == 0:
                    np = subprocess.run(
                        [nextpnr_bin, "--up5k", "--package", "sg48", "--json", json_path, "--quiet"],
                        capture_output=True, text=True, timeout=120
                    )
                    np_txt = (np.stdout or "") + "\n" + (np.stderr or "")
                    lc_m = re.search(r"ICESTORM_LC:\s+(\d+)/\s*\d+", np_txt)
                    ram_m = re.search(r"ICESTORM_RAM:\s+(\d+)/\s*\d+", np_txt)
                    dsp_m = re.search(r"ICESTORM_DSP:\s+(\d+)/\s*\d+", np_txt)
                    fmax_m = re.search(r"Max frequency for clock[^:]*:\s+([\d.]+)\s+MHz", np_txt)
                    if lc_m:
                        yosys_stats["ice40_lcs"] = int(lc_m.group(1))
                    if ram_m:
                        yosys_stats["ice40_brams"] = int(ram_m.group(1))
                    if dsp_m:
                        yosys_stats["ice40_dsps"] = int(dsp_m.group(1))
                    if fmax_m:
                        yosys_stats["fmax_mhz"] = float(fmax_m.group(1))
            results["verilog"][kname] = {
                "gen_ms": vgen_ms,
                "bytes": v_bytes,
                "lines": v_lines,
                "verilator_lint_ok": lint_ok,
                "fpga_synthesis": yosys_stats,
            }
            print(f"[VERILOG] {kname}: gen={vgen_ms:.2f} ms | {v_bytes} B | {v_lines} lines | lint={lint_ok} | yosys={yosys_stats}")

    os.makedirs(os.path.dirname(OUT_JSON), exist_ok=True)
    with open(OUT_JSON, "w") as f:
        json.dump(results, f, indent=2)
    print(f"Wrote {OUT_JSON}")

if __name__ == "__main__":
    main()
