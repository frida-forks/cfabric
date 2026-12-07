#!/usr/bin/env python3
"""Verify the checked CFG fixture, execute its native code and simulate its RTL."""
import argparse
import math
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import tempfile


TESTBENCH = """\
module testbench;
    reg clk = 0;
    reg rst_n = 0;
    reg start = 0;
    reg [63:0] arg = 0;
    wire [63:0] result;
    wire done;
    always #5 clk = ~clk;
    checked_join dut(.clk(clk), .rst_n(rst_n), .start(start),
                     .arg0(arg), .result(result), .done(done));

    task check;
        input [63:0] choice, expected;
        integer cycles;
        begin
            @(negedge clk);
            arg = choice;
            start = 1;
            @(posedge clk);
            #1;
            if (done) $fatal(1, "completed before executing");
            @(negedge clk);
            start = 0;
            cycles = 0;
            while (!done && cycles < 8) begin
                @(posedge clk);
                #1;
                cycles = cycles + 1;
            end
            if (!done || result !== expected)
                $fatal(1, "choice %0d produced %0d, expected %0d", choice, result, expected);
            $display("choice %0d took %0d cycles", choice, cycles);
            @(posedge clk);
            #1;
        end
    endtask

    initial begin
        repeat (2) @(negedge clk);
        rst_n = 1;
        check(64'd0, 64'd19);
        check(64'd1, 64'd23);
        $finish;
    end
endmodule
"""

DIAGNOSTIC = "checked_join:8:12: read of possibly uninitialized place 'x'\n"


def run(*cmd, env=None, cwd=None, check=True):
    result = subprocess.run(cmd, env=env, cwd=cwd, text=True, capture_output=True, timeout=90)
    if check and result.returncode:
        raise AssertionError(f"{cmd}: exit {result.returncode}\n{result.stdout}{result.stderr}")
    return result


def mode_env(optimized):
    env = dict(os.environ)
    if optimized:
        env.pop("CF_NO_OPT", None)
    else:
        env["CF_NO_OPT"] = "1"
    return env


def simulate(rtl):
    iverilog, vvp = shutil.which("iverilog"), shutil.which("vvp")
    verilator = shutil.which("verilator")
    if not ((iverilog and vvp) or verilator):
        return None
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / "join.v").write_text(rtl)
        (directory / "testbench.sv").write_text(TESTBENCH)
        if iverilog and vvp:
            run(iverilog, "-g2012", "-s", "testbench", "-o", "sim", "join.v", "testbench.sv", cwd=tmp)
            return run(vvp, "sim", cwd=tmp).stdout
        run(verilator, "--binary", "--timing", "--top-module", "testbench",
            "join.v", "testbench.sv", cwd=tmp)
        return run(directory / "obj_dir/Vtestbench", cwd=tmp).stdout


def test(binary):
    for optimized in (True, False):
        env = mode_env(optimized)
        run(binary, env=env)
        for target in ((), ("--verilog",)):
            rejected = run(binary, *target, "--reject", env=env, check=False)
            assert (rejected.returncode, rejected.stdout, rejected.stderr) == (1, "", DIAGNOSTIC), rejected
        rtl = run(binary, "--verilog", env=env).stdout
        assert "module checked_join (" in rtl and "UNSUPPORTED" not in rtl, rtl
        mode = "optimized" if optimized else "unoptimized"
        result = simulate(rtl)
        if result is None:
            print(f"{mode}: native, diagnostics and RTL emission passed (no Verilog simulator)")
        else:
            cycles = [line for line in result.splitlines() if line.startswith("choice ")]
            assert cycles == ["choice 0 took 3 cycles", "choice 1 took 3 cycles"], result
            print(f"{mode}: native and diagnostics passed, both RTL paths took 3 cycles")


def measure(binary):
    warmups, samples = 5, 25
    for optimized in (True, False):
        env = mode_env(optimized)
        readings = [[], []]
        for sample in range(warmups + samples):
            for kind in (sample % 2, 1 - sample % 2):
                flags = ["--legacy"] if kind == 0 else []
                data = tuple(map(int, run(binary, "--measure", *flags, env=env).stdout.split()))
                if sample >= warmups:
                    readings[kind].append(data)
        print("optimized" if optimized else "unoptimized")
        for label, rows in zip(("legacy C", "checked IR"), readings):
            compile_ns, exec_ns, emitted, scratch, verify_ns = map(sorted, zip(*rows))
            tail = math.ceil(samples * .95) - 1
            print(f"  {label}: compile {statistics.median(compile_ns) / 1000:.3f} us "
                  f"(p95 {compile_ns[tail] / 1000:.3f}), "
                  f"execute {statistics.median(exec_ns) / 1e6:.3f} ms "
                  f"(p95 {exec_ns[tail] / 1e6:.3f}), "
                  f"{emitted[0]} code bytes, {scratch[0]} verifier scratch bytes")
            if verify_ns[-1]:
                print(f"    verifier alone {statistics.median(verify_ns):.1f} ns "
                      f"(p95 {verify_ns[tail]})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("--bench", action="store_true")
    args = parser.parse_args()
    (measure if args.bench else test)(args.fixture.resolve())


if __name__ == "__main__":
    main()
