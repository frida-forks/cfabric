#!/usr/bin/env python3
"""Benchmark & gap-analysis harness for bench/waveform_tool.c.

Compares cfabric vs clang -O2 vs clang -O3 on:
  - Compile time (ms)
  - Binary size & __TEXT size (bytes)
  - Runtime (ms/iter)
  - Checksum equivalence (correctness)
  - ARM64 machine-code gap analysis via tools/gap_diff.py
"""
import os
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
SRC = os.path.join(ROOT, "bench", "waveform_tool.c")
GAP_DIFF = os.path.join(ROOT, "tools", "gap_diff.py")


def get_text_size(bin_path: str) -> int:
    try:
        out = subprocess.check_output(["size", bin_path], text=True, stderr=subprocess.DEVNULL)
        lines = out.strip().splitlines()
        if len(lines) >= 2:
            return int(lines[1].split()[0])
    except Exception:
        pass
    return 0


def compile_and_run(name: str, cmd_builder, tmpdir: str):
    out_bin = os.path.join(tmpdir, f"waveform_{name.replace(' ', '_')}")
    cmd = cmd_builder(SRC, out_bin)

    t0 = time.perf_counter()
    res = subprocess.run(cmd, capture_output=True, text=True)
    compile_ms = (time.perf_counter() - t0) * 1000.0
    if res.returncode != 0:
        print(f"[{name}] COMPILE FAILED:\n{res.stderr}", file=sys.stderr)
        return None

    bin_size = os.path.getsize(out_bin)
    text_size = get_text_size(out_bin)

    run_res = subprocess.run([out_bin], capture_output=True, text=True)
    if run_res.returncode != 0:
        print(f"[{name}] RUN FAILED (rc={run_res.returncode}):\n{run_res.stderr}", file=sys.stderr)
        return None

    parts = run_res.stdout.strip().split()
    if len(parts) != 2:
        print(f"[{name}] UNEXPECTED OUTPUT: {run_res.stdout!r}", file=sys.stderr)
        return None

    chk = int(parts[0])
    ms_per_iter = float(parts[1])
    return {
        "name": name,
        "compile_ms": compile_ms,
        "bin_bytes": bin_size,
        "text_bytes": text_size,
        "checksum": chk,
        "ms_per_iter": ms_per_iter,
    }


def run_cfabric_jit(src_path: str):
    t0 = time.perf_counter()
    res = subprocess.run([CF, src_path], capture_output=True, text=True)
    total_ms = (time.perf_counter() - t0) * 1000.0
    if res.returncode != 0:
        print(f"[cfabric] JIT FAILED (rc={res.returncode}):\n{res.stderr}", file=sys.stderr)
        return None
    parts = res.stdout.strip().split()
    if len(parts) != 2:
        print(f"[cfabric] UNEXPECTED OUTPUT: {res.stdout!r}", file=sys.stderr)
        return None
    return {
        "name": "cfabric (JIT)",
        "compile_ms": total_ms,
        "bin_bytes": 0,
        "text_bytes": 0,
        "checksum": int(parts[0]),
        "ms_per_iter": float(parts[1]),
    }


def main():
    engines = [
        ("clang -O2", lambda src, out: ["clang", "-O2", src, "-o", out]),
        ("clang -O3", lambda src, out: ["clang", "-O3", src, "-o", out]),
    ]

    results = []
    cf_res = run_cfabric_jit(SRC)
    if cf_res:
        results.append(cf_res)

    with tempfile.TemporaryDirectory() as tmpdir:
        for name, builder in engines:
            r = compile_and_run(name, builder, tmpdir)
            if r:
                results.append(r)

    if not results:
        sys.exit(1)

    print("\n=== Waveform Tool Benchmark (VCD Parser & Signal Analyzer) ===")
    print(f"{'Engine':<12} {'Compile(ms)':>12} {'Run(ms/it)':>12} {'Bin(B)':>10} {'__TEXT(B)':>10} {'Checksum':>22}")
    print("-" * 82)
    for r in results:
        print(
            f"{r['name']:<12} {r['compile_ms']:>12.2f} {r['ms_per_iter']:>12.4f} "
            f"{r['bin_bytes']:>10d} {r['text_bytes']:>10d} {r['checksum']:>22d}"
        )

    checksums = {r["checksum"] for r in results}
    if len(checksums) != 1:
        print("\nERROR: Checksum mismatch detected across compilers!", file=sys.stderr)
        sys.exit(1)
    else:
        print(f"\nChecksum verified identical across all engines: {next(iter(checksums))}")

    cf_res = next((r for r in results if r["name"].startswith("cfabric")), None)
    c3_res = next((r for r in results if r["name"] == "clang -O3"), None)
    if cf_res and c3_res and c3_res["ms_per_iter"] > 0:
        ratio = cf_res["ms_per_iter"] / c3_res["ms_per_iter"]
        print(f"Runtime ratio (cfabric / clang -O3): {ratio:.2f}x")

    if os.path.exists(GAP_DIFF):
        print("\n=== Running tools/gap_diff.py on bench/waveform_tool.c ===")
        subprocess.run([sys.executable, GAP_DIFF, SRC], check=False)


if __name__ == "__main__":
    main()
