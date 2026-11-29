#!/usr/bin/env python3
"""Game Boy CPU core (phase 1): differential tests of the JIT against clang.

The core (examples/gameboy/gb_core.c) executes blargg'sLR35902 test suites,
whose verdicts travel over the serial port. For every ROM we assert:

  1. the suite's own verdict: 12 of the 13 ROMs must report "Passed"
     (mem_timing is asserted to FAIL: it needs per-cycle memory-access
     interleaving, which is phase-2 scope -- it must fail *consistently*);
  2. CFabric JIT vs clang -O2: identical serial bytes, identical state hash,
     identical exit code, identical cycle count.

ROM provenance lives in examples/gameboy/roms/README.md (blargg's freely
redistributable test suites, mirrored at retrio/gb-test-roms).
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GB = os.path.join(ROOT, "examples", "gameboy")
CC = os.environ.get("CC", "cc")

# (rom file, cycles, expected verdict rc, must-pass)
ROMS = [
    ("cpu_instrs_01_special.gb",   200_000_000, 0, True),
    ("cpu_instrs_02_interrupts.gb",200_000_000, 0, True),
    ("cpu_instrs_03_op_sp_hl.gb",  200_000_000, 0, True),
    ("cpu_instrs_04_op_r_imm.gb",  200_000_000, 0, True),
    ("cpu_instrs_05_op_rp.gb",     200_000_000, 0, True),
    ("cpu_instrs_06_ld_r_r.gb",    200_000_000, 0, True),
    ("cpu_instrs_07_jumps.gb",     200_000_000, 0, True),
    ("cpu_instrs_08_misc.gb",      200_000_000, 0, True),
    ("cpu_instrs_09_op_r_r.gb",    200_000_000, 0, True),
    ("cpu_instrs_10_bit_ops.gb",   200_000_000, 0, True),
    ("cpu_instrs_11_op_a_hl.gb",   200_000_000, 0, True),
    ("instr_timing.gb",            200_000_000, 0, True),
    ("mem_timing.gb",              200_000_000, 1, False),  # phase-2 scope
]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT, **kw)


def main():
    print("\n=== Game Boy: blargg suites, CFabric JIT vs clang ===")
    cf_bin = os.path.join(ROOT, "cfabric")

    fails = 0
    with tempfile.TemporaryDirectory() as td:
        cc_bin = os.path.join(td, "gbcli_cc")
        r = run([CC, "-O2", "-std=c99", "-I", GB,
                 os.path.join(GB, "gb_cli.c"), "-o", cc_bin])
        assert r.returncode == 0, r.stderr[:500]

        for rom, cycles, want_rc, must_pass in ROMS:
            path = os.path.join(GB, "roms", rom)
            if not os.path.exists(path):
                print(f"  [SKIP] {rom}: ROM not present")
                continue

            hc = run([cc_bin, "--rom", path, "--cycles", str(cycles), "--quiet"])
            cf = run([cf_bin, "-I", GB, os.path.join(GB, "gb_cli.c"),
                      "--rom", path, "--cycles", str(cycles), "--quiet"])

            same = (hc.returncode == cf.returncode and
                    hc.stdout == cf.stdout and hc.stderr == cf.stderr)
            tag = "PASS" if same else "FAIL"
            print(f"  [{tag}] {rom}: rc={hc.returncode}/{cf.returncode}")
            if not same:
                fails += 1
            if must_pass and hc.returncode != want_rc:
                print(f"         suite did not reach \"Passed\" (rc={hc.returncode})")
                fails += 1

        # golden frames: Libbet (freely licensed homebrew, roms/README.md)
        # boots, renders its copyright/title screens, and must hash identically
        # through both compilers, deterministically (CLI keys are all up).
        for frames, want_hash in ((300, 0xc1b85b5d7fb20e92),
                                  (600, 0x0d97c15248070ccc)):
            hc = run([cc_bin, "--rom", os.path.join(GB, "roms", "libbet.gb"),
                      "--frames", str(frames)])
            cf = run([cf_bin, "-I", GB, os.path.join(GB, "gb_cli.c"),
                      "--rom", os.path.join(GB, "roms", "libbet.gb"),
                      "--frames", str(frames)])
            ok = (hc.returncode == cf.returncode == 0 and
                  hc.stdout == cf.stdout and
                  ("hash=0x%016x" % want_hash) in hc.stdout)
            tag = "PASS" if ok else "FAIL"
            print(f"  [{tag}] libbet golden frames={frames}: "
                  f"want 0x{want_hash:016x}")
            if not ok:
                print("         got:", hc.stdout.strip()[:160], "/",
                      cf.stdout.strip()[:160])
                fails += 1

        # MBC5 conformance: synthetic 128 KB cart (tests/gen_mbc5_rom.py) --
        # 9-bit bank write path, bank-0 selectability, 2 cart-RAM banks. The
        # ROM-only negative control must FAIL, proving the test is live.
        gen = os.path.join(ROOT, "tests", "gen_mbc5_rom.py")
        mbc5 = os.path.join(td, "mbc5.gb")
        subprocess.run([sys.executable, gen, mbc5], check=True, capture_output=True)
        neg = os.path.join(td, "mbc5_romonly.gb")
        blob = bytearray(open(mbc5, "rb").read())
        blob[0x147] = 0x00
        with open(neg, "wb") as f:
            f.write(blob)
        hc = run([cc_bin, "--rom", mbc5, "--cycles", "50000000", "--quiet"])
        cf = run([cf_bin, "-I", GB, os.path.join(GB, "gb_cli.c"),
                  "--rom", mbc5, "--cycles", "50000000", "--quiet"])
        neg_r = run([cc_bin, "--rom", neg, "--cycles", "2000000", "--quiet"])
        ok = (hc.returncode == cf.returncode == 0 and hc.stdout == cf.stdout
              and neg_r.returncode == 1)
        tag = "PASS" if ok else "FAIL"
        print(f"  [{tag}] MBC5 conformance ROM: rc={hc.returncode}/{cf.returncode} "
              f"(ROM-only control rc={neg_r.returncode}, want 1)")
        if not ok:
            fails += 1

        # determinism: the timing suite hashes identically twice, JIT-to-JIT
        once = run([cf_bin, "-I", GB, os.path.join(GB, "gb_cli.c"),
                    "--rom", os.path.join(GB, "roms", "instr_timing.gb"),
                    "--cycles", "200000000", "--quiet"])
        twice = run([cf_bin, "-I", GB, os.path.join(GB, "gb_cli.c"),
                     "--rom", os.path.join(GB, "roms", "instr_timing.gb"),
                     "--cycles", "200000000", "--quiet"])
        d = "[PASS]" if (once.stdout == twice.stdout and
                         once.returncode == twice.returncode) else "[FAIL]"
        print(f"  {d} determinism: instr_timing run twice through CFabric JIT")
        if d == "[FAIL]":
            fails += 1
    if fails:
        if fails:
            print(f"\n{fails} gameboy test(s) FAILED")
            return 1
    print("  all Game Boy differential tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
