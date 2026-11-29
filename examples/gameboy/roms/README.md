# Game Boy ROMs used by the tests

All ROMs are from blargg's Game Boy hardware test suites, mirrored unmodified
at <https://github.com/retrio/gb-test-roms> (original home:
<http://blargg.8bitalley.com/parodius/gb-tests/>). Author: Shay Green
(blargg). The suites are freely redistributable per their own documentation
(readme.txt); they are test utilities, not games, and are kept here only as
regression inputs for `tests/test_gameboy.py`. Fetched 2026-11-29. SHA-256 for every file is listed below.

```
fe61349cbaee10cc384b50f356e541c90d1bc380185716706b5d8c465a03cf89  cpu_instrs_01_special.gb
fb90b0d2b9501910c49709abda1d8e70f757dc12020ebf8409a7779bbfd12229  cpu_instrs_02_interrupts.gb
ca553e606d9b9c86fbd318f1b916c6f0b9df0cf1774825d4361a3fdff2e5a136  cpu_instrs_03_op_sp_hl.gb
7686aa7a39ef3d2520ec1037371b5f94dc283fbbfd0f5051d1f64d987bdd6671  cpu_instrs_04_op_r_imm.gb
d504adfa0a4c4793436a154f14492f044d38b3c6db9efc44138f3c9ad138b775  cpu_instrs_05_op_rp.gb
17ada54b0b9c1a33cd5429fce5b765e42392189ca36da96312222ffe309e7ed1  cpu_instrs_06_ld_r_r.gb
ab31d3daaaa3a98bdbd9395b64f48c1bdaa889aba5b19dd5aaff4ec2a7d228a3  cpu_instrs_07_jumps.gb
974a71fe4c67f70f5cc6e98d4dc8c096057ff8a028b7bfa9f7a4330038cf8b7e  cpu_instrs_08_misc.gb
b28e1be5cd95f22bd1ecacdd33c6f03e607d68870e31a47b15a0229033d5ba2a  cpu_instrs_09_op_r_r.gb
7f5b8e488c6988b5aaba8c2a74529b7c180c55a58449d5ee89d606a07c53514a  cpu_instrs_10_bit_ops.gb
0ec0cf9fda3f00becaefa476df6fb526c434abd9d4a4beac237c2c2692dac5d3  cpu_instrs_11_op_a_hl.gb
8c5e12f41e0ba5bbca796944f92ffe6de28809198682c4332e38d1b3cf56fcf2  cpu_instrs.gb
646067b3d6c79fda810e9c3f1cb7c0efd5abb0a7ac06437c54e65720c15d9925  instr_timing.gb
791cb418fd054b482a6ada5017e2405b96c2373a0f3914c6b23afeee76fa98ce  mem_timing.gb
```

## Libbet and the Magic Floor (phase-2 golden-frames ROM)

`libbet.gb` v0.08 — (c) 2024 Damian Yerrick, **zlib license** (LICENSE.txt in
this directory), source: <https://github.com/pinobatch/libbet>. An actual
homebrew game (used for the interactive demo and golden-frame hashes), not a
test suite.

```
3607412031c8287cf878299ce96e581e85b852dde703806343b95576fa3ff1a9  libbet.gb
7bd353e765c8d32a7a048929d008e9bb17fa28d7ee4b619f80b67538e9bb82ff  LICENSE.txt
```

`GB_ROM=/path/to/rom.gb make demo-gameboy` runs any DMG ROM you provide.
