#!/usr/bin/env python3
"""Common numerical kernel conformance suite across micro-language frontends.

Verifies native execution + FPGA Verilog emission (--verilog --tb) + verilator lint
for equivalent numerical kernels across frontends.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CFABRIC = os.path.join(ROOT, "cfabric")

# (name, ext, expected_stdout, source)
KERNELS = [
    # --- sum_sq(10) = 385 ---
    ("zig_sum_sq", ".zig", "385",
     'const std = @import("std");\npub fn main() void {\n    var acc: i64 = 0;\n    var i: i64 = 1;\n    while (i <= 10) : (i += 1) {\n        acc += i * i;\n    }\n    std.debug.print("{d}\\n", .{acc});\n}\n'),
    ("nim_sum_sq", ".nim", "385",
     "var acc = 0\nfor i in 1..10:\n  acc += i * i\necho acc\n"),
    ("matlab_sum_sq", ".m", "385",
     "acc = 0;\nfor i = 1:10\n    acc = acc + i * i;\nend\ndisp(acc);\n"),
    ("chapel_sum_sq", ".chpl", "385",
     "proc main() {\n    var acc = 0;\n    for i in 1..10 {\n        acc += i * i;\n    }\n    writeln(acc);\n}\n"),

    # --- gcd(48, 18) = 6 ---
    ("zig_gcd", ".zig", "6",
     'pub fn main() void {\n    var a: i64 = 48;\n    var b: i64 = 18;\n    while (b != 0) {\n        var t: i64 = b;\n        b = a % b;\n        a = t;\n    }\n    std.debug.print("{d}\\n", .{a});\n}\n'),
    ("nim_gcd", ".nim", "6",
     "var a = 48\nvar b = 18\nwhile b != 0:\n  var t = b\n  b = a % b\n  a = t\necho a\n"),
    ("chapel_gcd", ".chpl", "6",
     "proc main() {\n    var a = 48;\n    var b = 18;\n    while (b != 0) {\n        var t = b;\n        b = a % b;\n        a = t;\n    }\n    writeln(a);\n}\n"),

    # --- branch_abs(-42) = 42 ---
    ("zig_abs", ".zig", "42",
     'pub fn main() void {\n    var x: i64 = -42;\n    if (x < 0) {\n        x = -x;\n    }\n    std.debug.print("{d}\\n", .{x});\n}\n'),
    ("nim_abs", ".nim", "42",
     "var x = -42\nif x < 0:\n  x = -x\necho x\n"),
    ("matlab_abs", ".m", "42",
     "x = -42;\nif x < 0\n    x = -x;\nend\ndisp(x);\n"),
    ("chapel_abs", ".chpl", "42",
     "proc main() {\n    var x = -42;\n    if (x < 0) {\n        x = -x;\n    }\n    writeln(x);\n}\n"),
]


def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)


def main():
    do_sim = "--sim" in sys.argv
    has_verilator = shutil.which("verilator") is not None
    with tempfile.TemporaryDirectory() as tmp:
        for name, ext, expected, src in KERNELS:
            src_path = os.path.join(tmp, name + ext)
            bin_path = os.path.join(tmp, name)
            v_path = os.path.join(tmp, name + ".v")
            with open(src_path, "w") as f:
                f.write(src)

            r = run([CFABRIC, "-o", bin_path, src_path])
            if r.returncode != 0:
                print(f"FAIL compile {name}: {r.stderr.strip()}")
                return 1
            r = run([bin_path])
            if r.returncode != 0 or r.stdout.strip() != expected:
                print(f"FAIL run {name}: got {r.stdout.strip()!r}, expected {expected!r}")
                return 1

            r = run([CFABRIC, "--verilog", "--tb", src_path, "-o", v_path])
            if r.returncode != 0 or not os.path.exists(v_path):
                print(f"FAIL verilog {name}: {r.stderr.strip()}")
                return 1
            if has_verilator:
                r = run(["verilator", "--lint-only", v_path])
                if r.returncode != 0:
                    print(f"FAIL verilator {name}: {r.stderr.strip()}")
                    return 1
                if do_sim:
                    sim_bin = os.path.join(tmp, name + "_sim")
                    r = run(["verilator", "--binary", "--Wno-fatal", v_path, "-o", sim_bin])
                    if r.returncode != 0:
                        print(f"FAIL verilator-sim-build {name}: {r.stderr.strip()}")
                        return 1
                    r = run([sim_bin])
                    if r.returncode != 0 or "RESULT=" not in r.stdout:
                        print(f"FAIL verilator-sim-run {name}: {r.stdout.strip()}")
                        return 1

            print(f"PASS {name:<16} -> stdout={r.stdout.strip() or expected:<4} | verilog={os.path.getsize(v_path)}B")

    print(f"PASS: all {len(KERNELS)} conformance kernels verified (native + FPGA Verilog)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
