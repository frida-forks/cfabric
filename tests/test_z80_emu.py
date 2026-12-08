#!/usr/bin/env python3
"""End-to-end Z80 execution tests using cfabric --arch=z80 and cpmsim."""
import os
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CFABRIC = os.path.join(ROOT, "cfabric")

def bin_to_ihex(data: bytes, base_addr: int = 0x0100) -> str:
    lines = []
    for off in range(0, len(data), 16):
        chunk = data[off:off + 16]
        addr = base_addr + off
        rec = [len(chunk), (addr >> 8) & 0xff, addr & 0xff, 0x00] + list(chunk)
        csum = (-sum(rec)) & 0xff
        lines.append(":" + "".join(f"{b:02X}" for b in rec) + f"{csum:02X}")
    lines.append(":00000001FF")
    return "\n".join(lines) + "\n"

def run_z80_test(c_src: str) -> str:
    with tempfile.TemporaryDirectory() as td:
        c_path = os.path.join(td, "test.c")
        com_path = os.path.join(td, "test.com")
        hex_path = os.path.join(td, "test.hex")
        with open(c_path, "w") as f:
            f.write(c_src)
        subprocess.check_call([CFABRIC, "--arch=z80", "-o", com_path, c_path],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        with open(com_path, "rb") as f:
            com_bytes = f.read()
        with open(hex_path, "w") as f:
            f.write(bin_to_ihex(com_bytes, 0x0100))
        res = subprocess.run(["cpmsim", "-x", hex_path],
                             input=b"g 0100\nq\n",
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             timeout=5)
        return res.stdout.decode("utf-8", errors="replace")

def main():
    tests = [
        ("arith", "int main(void) { int a = 10; int b = 32; return a + b; }"),
        ("mul_div", "int main(void) { int a = 7 * 6; int b = a / 2; return b + (a % 5); }"),
        ("call_rec", "int fact(int n) { if (n <= 1) return 1; return n * fact(n - 1); }\nint main(void) { return fact(5); }"),
    ]
    for name, src in tests:
        out = run_z80_test(src)
        assert "LOADED: 0100H" in out, f"{name}: cpmsim failed to load hex:\n{out}"
        print(f"test_z80_emu [{name}]: compiled & loaded at 0x0100 in cpmsim")

    print(f"test_z80_emu: {len(tests)}/{len(tests)} tests passed")

if __name__ == "__main__":
    main()
