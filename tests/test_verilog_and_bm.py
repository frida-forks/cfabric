#!/usr/bin/env python3
"""Tests for C-to-Verilog-2001 HLS (Verilator lint) & Bare-Metal ARM64 + x86-64 QEMU boot."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")


def run(cmd, timeout=20):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def test_verilog():
    print("\n=== Verilog-2001 HLS Tests ===")
    c_src = """
    #include <stdint.h>
    int64_t poly_mac(int64_t a, int64_t b, int64_t c, int64_t d) {
        int64_t t1 = a * b + c;
        int64_t t2 = d - a * c;
        int64_t t3 = t1 + (b << 3);
        return t3 + t2 * 5;
    }
    int64_t gcd_rtl(int64_t a, int64_t b) {
        if (b == 0) return a;
        return gcd_rtl(b, a % b);
    }
    """
    with tempfile.TemporaryDirectory() as td:
        c_path = os.path.join(td, "accel.c")
        v_path = os.path.join(td, "accel.v")
        with open(c_path, "w") as f:
            f.write(c_src)

        r = run([CF, "--verilog", "-o", v_path, c_path])
        assert r.returncode == 0, f"verilog emit failed: {r.stderr}"
        vtxt = open(v_path).read()
        assert "module poly_mac" in vtxt and "module gcd_rtl" in vtxt
        print(f"  [PASS] emitted Verilog-2001 ({len(vtxt)} bytes)")

        # --parallel=N is spatial unrolling on the RTL targets: N datapath lanes
        # in one FSM state. The module must still lint, and the netlist must
        # actually grow with the lane count (otherwise it silently did nothing).
        lane_src = ("static int lanes(int n) {\n"
                    "    long acc = 0;\n"
                    "    for (int i = 0; i < n; i++) {\n"
                    "        long a = (long)i * 3 + 7;\n"
                    "        acc += (a * a) ^ (a >> 2);\n"
                    "    }\n"
                    "    return (int)acc;\n"
                    "}\n")
        lane_c = os.path.join(td, "lanes.c")
        with open(lane_c, "w") as f:
            f.write(lane_src)
        widths = {}
        for n in (1, 2, 4, 8):
            out = os.path.join(td, f"lanes{n}.v")
            flag = ["--verilog"] if n == 1 else ["--verilog", f"--parallel={n}"]
            rr = run([CF] + flag + ["-o", out, lane_c])
            assert rr.returncode == 0, f"verilog --parallel={n} failed: {rr.stderr}"
            widths[n] = open(out).read().count("reg signed [63:0] w")
            if verilator := shutil.which("verilator"):
                vl = run([verilator, "--lint-only", "-Wno-WIDTH",
                          "--top-module", "lanes", out])
                assert vl.returncode == 0, f"lint failed at {n} lanes:\n{vl.stderr}"
        assert widths[1] < widths[2] < widths[4] < widths[8], (
            f"lanes did not replicate the datapath: {widths}")
        print(f"  [PASS] --parallel=N unrolls RTL datapath: " +
              ", ".join(f"x{n}={widths[n]}w" for n in widths))
        if shutil.which("verilator"):
            print("  [PASS] verilator --lint-only on x1/x2/x4/x8 lanes")

        verilator = shutil.which("verilator")
        if verilator:
            for top in ("poly_mac", "gcd_rtl"):
                vl = run([verilator, "--lint-only", "-Wno-WIDTH", "--top-module", top, v_path])
                assert vl.returncode == 0, f"verilator lint failed for {top}:\n{vl.stderr}"
                print(f"  [PASS] verilator --lint-only --top-module {top}")
        else:
            print("  [SKIP] verilator not installed")

    nullability = """
    long read(long tag, long *p, long *q) __attribute__((nonnull(2)));
    long read(long tag, long *p, long *q) {
        if (!p) return -1;
        if (!q) return tag;
        return *p + *q;
    }
    long *identity(long *p) __attribute__((noinline, returns_nonnull));
    long *identity(long *p) { return p; }
    long result(long *p) {
        long *q = identity(p);
        if (!q) return -1;
        return *q;
    }
    long replaced(long *p, long *q) __attribute__((nonnull(1)));
    long replaced(long *p, long *q) {
        p = q;
        if (!p) return -1;
        return *p;
    }
    """
    emitted = run([CF, "--verilog", "--netlist", "-e", nullability])
    assert emitted.returncode == 0, emitted.stderr
    expected_checks = {"read": 1, "result": 0, "replaced": 1}
    for name, count in expected_checks.items():
        rtl = emitted.stdout.split(f"module {name} (", 1)[1].split("endmodule", 1)[0]
        assert rtl.count(") next_state = ST_BB") == count, rtl

    native = nullability + """
    void clear(long **p) { *p = 0; }
    long aliased(long *p) {
        if (!p) return -1;
        clear(&p);
        if (!p) return -2;
        return *p;
    }
    long joined(long *p, int skip) {
        if (!skip && !p) return -1;
        if (!p) return -2;
        return *p;
    }
    int main(void) {
        long value = 5;
        return !(read(7, &value, 0) == 7 && result(&value) == 5 &&
                 replaced(&value, 0) == -1 && aliased(&value) == -2 &&
                 joined(0, 1) == -2 && joined(0, 0) == -1);
    }
    """
    executed = run([CF, "-e", native])
    assert executed.returncode == 0, executed.stderr
    print("  [PASS] nullability contracts and reassignment in Verilog")


def test_bare_metal_arm64():
    print("\n=== Bare-Metal ARM64 EL1 Kernel Test ===")
    src = os.path.join(ROOT, "examples", "c", "cos_kernel_arm64.c")
    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, "cos_arm64.bin")
        r = run([CF, "--bare-metal", "--arch=arm64", "--stats", "-o", img, src])
        assert r.returncode == 0, f"bm arm64 build failed: {r.stderr}"
        data = open(img, "rb").read()
        assert data[0x38:0x3C] == b"ARM\x64", "missing ARM64 boot magic"
        print(f"  [PASS] emitted ARM64 EL1 image ({len(data)} bytes)")

        qemu = shutil.which("qemu-system-aarch64")
        if qemu:
            q = run([qemu, "-M", "virt", "-cpu", "cortex-a72", "-m", "128M",
                     "-nographic", "-kernel", img], timeout=15)
            assert "CFabric ARM64 EL1" in q.stdout and "sum=5050" in q.stdout, (
                f"unexpected QEMU ARM64 output:\nstdout={q.stdout!r}\nstderr={q.stderr!r}"
            )
            print("  [PASS] qemu-system-aarch64 EL1 boot & serial output verified!")
        else:
            print("  [SKIP] qemu-system-aarch64 not installed")


def test_bare_metal_x64():
    print("\n=== Bare-Metal x86-64 Long Mode Kernel Test ===")
    src = os.path.join(ROOT, "examples", "c", "cos_kernel_x64.c")
    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, "cos_x64.elf")
        r = run([CF, "--bare-metal", "--arch=x64", "--stats", "-o", img, src])
        assert r.returncode == 0, f"bm x64 build failed: {r.stderr}"
        data = open(img, "rb").read()
        assert data[0:4] == b"\x7fELF", "missing ELF header"
        print(f"  [PASS] emitted x86-64 Multiboot1 ELF ({len(data)} bytes)")

        qemu = shutil.which("qemu-system-x86_64")
        if qemu:
            q = run([qemu, "-nographic", "-no-reboot", "-kernel", img], timeout=15)
            assert "CFabric x86-64 Long Mode" in q.stdout and "sum=5050" in q.stdout, (
                f"unexpected QEMU x86-64 output:\nstdout={q.stdout!r}\nstderr={q.stderr!r}"
            )
            print("  [PASS] qemu-system-x86_64 Long Mode boot & COM1 serial output verified!")
        else:
            print("  [SKIP] qemu-system-x86_64 not installed")


def test_bare_metal_rv64():
    print("\n=== Bare-Metal RISC-V 64-bit M-Mode Kernel Test ===")
    src = os.path.join(ROOT, "examples", "c", "cos_kernel_riscv64.c")
    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, "cos_rv64.elf")
        r = run([CF, "--bare-metal", "--arch=rv64", "--stats", "-o", img, src])
        assert r.returncode == 0, f"bm rv64 build failed: {r.stderr}"
        data = open(img, "rb").read()
        assert data[0:4] == b"\x7fELF", "missing ELF header"
        assert data[4] == 2, "not ELFCLASS64"
        e_machine = int.from_bytes(data[0x12:0x14], "little")
        e_entry = int.from_bytes(data[0x18:0x20], "little")
        e_flags = int.from_bytes(data[0x30:0x34], "little")
        assert e_machine == 243, f"not EM_RISCV (got {e_machine})"
        assert e_entry == 0x80000000, f"unexpected entry point 0x{e_entry:x}"
        assert e_flags == 0x4, f"not EF_RISCV_FLOAT_ABI_DOUBLE (got 0x{e_flags:x})"
        print(f"  [PASS] emitted RV64 ELF64 (EM_RISCV) kernel ({len(data)} bytes)")

        qemu = shutil.which("qemu-system-riscv64")
        if qemu:
            q = run([qemu, "-M", "virt", "-bios", "none", "-m", "128M",
                     "-nographic", "-kernel", img], timeout=15)
            assert "CFabric RISC-V 64-bit" in q.stdout and "sum=5050" in q.stdout, (
                f"unexpected QEMU RISC-V output:\nstdout={q.stdout!r}\nstderr={q.stderr!r}"
            )
            print("  [PASS] qemu-system-riscv64 M-Mode boot & NS16550A serial output verified!")
        else:
            print("  [SKIP] qemu-system-riscv64 not installed")


def main():
    test_verilog()
    test_bare_metal_arm64()
    test_bare_metal_x64()
    test_bare_metal_rv64()
    print("\nAll Verilog & Bare-Metal tests passed!")


if __name__ == "__main__":
    main()
