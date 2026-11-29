# The Game Boy: LR35902 CPU core (phase 1)

A Game Boy CPU emulator — registers, memory map, MBC1 banking, interrupts,
timer, serial — written for and by CFabric, following the juggler's model: one
translation unit (`gb_core.c`, no stdio/malloc) included by both a headless CLI
(`gb_cli.c`) and (phase 2) a tigr cart. Dispatch is a function-pointer table,
the shape `bench/gb_dispatch_spike.c` proved clears realtime by ~200×.

## Phase 2: it plays

The scanline PPU (background, window, 8x8/8x16 sprites with DMG priority and
flip attributes, BGP/OBP palettes), STAT/LYC interrupt edges, OAM DMA and the
joypad matrix are live, and the core boots **Libbet and the Magic Floor**
(zlib-licensed homebrew) at a locked 60 fps in a Cocoa window:

```sh
make demo-gameboy              # arrows + X/Z + Return/Shift
GB_ROM=/other/rom.gb make demo-gameboy
```

Render cost measured from the window title: **~0.9-2.2 ms/frame** against the
60 Hz cap. Keyboard: arrow keys are the D-pad, X = A, Z = B, Return = Start,
Shift = Select; `GB_ROM` (via the getenv FFI) selects any other DMG ROM.
On Libbet's instructions page, tap X (= A) to page through; the ROM decides
what Start does there (v0.08 pages via A).
Golden frames: 300/600-frame attract-loop runs hash identically through clang
and CFabric, deterministically (pinned in tests/test_gameboy.py).

## Status

**12 of 13 blargg hardware suites pass** through both compilers -- now with
the PPU live, the core still renders the suites' screens and matches cycle
counts:

| suite | verdict |
| :--- | :--- |
| cpu_instrs (all 11 subtests) | **Passed** |
| instr_timing | **Passed** |
| mem_timing | intentionally failing — phase-2 scope (below) |

The suites self-report over the serial port (`FF01`/`FF02` writes are captured
in `gb_serial`), which is what makes verification headless: no display needed.

## Differential verification

`tests/test_gameboy.py` runs every ROM twice per commit — once through clang
`-O2`, once through CFabric's JIT — and asserts the serial stream, state hash,
cycle count and exit are **byte-identical**, plus determinism across runs and
the suite verdicts. The parity claim held on the very first run after the
CPU-semantics bugs were fixed.

## Performance

100M emulated cycles in one run:

| engine | time | emulated rate | realtime multiplier |
| :--- | ---: | ---: | ---: |
| clang `-O2` | 0.04 s | ~2500 MHz-equiv | ~600× |
| **CFabric JIT** | 0.11 s | **~940 MHz-equiv** | **~223×** |

(The 60 fps realtime target is 4.19 MHz.)

## Running other cartridges

`GB_ROM` (read via the getenv FFI) launches any DMG cartridge:

```sh
GB_ROM=/path/to/game.gb make demo-gameboy
GB_ROM=examples/gameboy/roms/cpu_instrs.gb make demo-gameboy   # on-screen verdicts
```

Compatibility envelope, measured rather than assumed:

| cartridge feature | status |
| :--- | :--- |
| ROM-only (32 KB) | works (Libbet) |
| MBC1 with banking + cart RAM | works (blargg's 64 KB suites) |
| MBC5 (9-bit banks, 32 KB cart RAM) | works — pinned by a synthetic 128 KB conformance ROM with a ROM-only negative control |
| MBC3 / RTC | **not emulated** |
| CGB-only titles | won't run (DMG mode only; CGB-enhanced-but-DMG-compatible titles boot in DMG mode) |
| Audio (APU) | stub: registers read back, no synthesis |
| Mid-frame PPU register effects | scanline accuracy (documented) |
| Serial transfers | timed (~4096 T-cycles, captured on completion) — required by 2000-era homebrew that writes 0xFF to the IO area at boot |

Compatibility was probed against freeware titles from GameBrew's GB homebrew
list (run locally from /tmp, not vendored — licenses are mixed): Bomberman
(T.M), Balloon Man (Johan MacLeod), Poke Da Mon (Mike Kasprzak), Q*bert
(Paul Chinn) all boot to their title screens and respond to Start; Bomberman
plays. Fixing **serial transfer timing** was what made these boot at all:
they write 0xFF to SC during IO init, and completing the transfer instantly
raised a serial interrupt at the wrong moment.

Vendored titles respect the license rule: Libbet (zlib) and blargg's suites
(freely redistributable). Candidates without a clear license (µCity has no
license file) are not vendored; multi-bank C homebrew (Tobu Tobu Girl) needs
its custom lcc/Java toolchain to build, and would first require MBC5.

## Documented deviations

- `mem_timing` fails **by design**: measuring when memory accesses land
 *within* an instruction needs per-cycle interleaving, planned with the
 phase-2 PPU. Instruction-boundary timing (instr_timing) passes fully.
- The HALT bug (IMU=0 wrap-around fetch) is not emulated; HALT with IME=0
 simply continues execution.
- Illegal opcodes execute as quiet 4-cycle NOPs rather than locking up.
- STOP behaves like HALT. No joypad input is sampled (reads return 0xFF).
- No PPU, no APU: their registers are plain RAM that reads back.

## Provenance (blargg suites)

Only freely redistributable test ROMs are vendored — see
[`roms/README.md`](roms/README.md) for source, author (Shay Green / blargg)
and SHA-256 of every file. Bring-your-own ROMs are supported at runtime:

```sh
clang -O2 -I. gb_cli.c -o gbcli && ./gbcli --rom /path/to/rom.gb
./cfabric gb_cli.c --rom /path/to/rom.gb            # same thing, JIT-compiled
```

## Phase plan

- **Phase 0 (done)**: dispatch spike — 120× realtime headroom.
- **Phase 1 (this)**: CPU + memory + interrupts + timer, blargg suites green.
- **Phase 2**: scanline PPU (BG/window/sprites), tigr cart + Cocoa window,
  keyboard, golden-frame hashes; then MBC3/5 banking for real homebrew.
