# The Game Boy: a CFabric DMG emulator

A complete-ish DMG emulator — LR35902 CPU, scanline PPU, MBC1/MBC5 banking,
interrupts, timer, serial, joypad and the four-channel APU — written for and by
CFabric, following the juggler's model: one translation unit (`gb_core.c`, no
stdio/malloc) included by both a headless CLI (`gb_cli.c`) and a tigr cart.
Dispatch is a function-pointer table, the shape `bench/gb_dispatch_spike.c`
proved clears realtime by ~200×.

## Phase 2: it plays

The scanline PPU (background, window, 8x8/8x16 sprites with DMG priority and
flip attributes, BGP/OBP palettes), STAT/LYC interrupt edges, OAM DMA and the
joypad matrix are live. The renderer matches **dmg-acid2** pixel-for-pixel
(23,040/23,040), which pins the tricky parts: the 10-sprite limit, signed BG
tile indexes, window line counter, X-coordinate sprite priority and OBJ-to-BG
priority against colour 0. The core boots **Libbet and the Magic Floor**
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

## Sound (phase 3)

Four channels, mixed in software at 44.1 kHz: pulse 1 (with frequency sweep),
pulse 2, the 4-bit wave channel, and the noise/LFSR channel. The frame
sequencer runs at 512 Hz (length 256 Hz, sweep 128 Hz, envelope 64 Hz);
NR10-NR52 read back with their hardware masks, wave RAM is separate, and the
DMG power quirks are modelled (length counters survive power-off, length
registers stay writable while off, a zero length loads the maximum, the NRx4
enable edge clocks length in the first half of a period).

Samples go into a small ring in the core. In the window, the cart drains it
once per frame and calls `host_audio_push`, a symbol registered with
`cf_add_symbol`; a Cocoa **AudioQueue** plays 1024-frame blocks on its own
thread. The emulation timer runs at the DMG's true 59.7275 Hz so production
and consumption stay in step. Headless runs never touch audio.

```sh
make demo-gameboy                                  # picture + sound, Libbet
GB_ROM=/path/to/rom.gb make demo-gameboy           # any DMG homebrew

# headless / CI (no audio device needed):
./gb_cli --rom rom.gb --frames 600 --audio-wav out.wav
./gb_cli --rom rom.gb --frames 600 --audio-hash    # FNV over every sample
```

`--audio-hash` is the differential handle: the audio stream must be
byte-identical through clang `-O2` and the CFabric JIT (pinned in
`tests/test_gameboy.py`), and `--audio-wav` writes the same stream as stereo
16-bit WAV for listening. Frequency synthesis has an independent oracle too:
`tests/gen_apu_rom.py` hand-assembles carts that hold channel 1 at 439.8 Hz
and channel 3 at 128 Hz, and the test measures the WAV's zero-crossing rate
within 1% -- so a shared tuning bug cannot hide behind compiler parity.

`GB_AUDIO_DEBUG=1 ./tigr_cocoa ...` prints the host-received hash every 60
frames; it matches `--audio-hash` exactly, which proves the JIT -> host call
carries the right samples.

## Status

**12 of 13 blargg CPU/timing suites pass** through both compilers, and
**6 of 12 blargg DMG sound hardware tests pass** with the rest pinned as known
deviations:

| suite | verdict |
| :--- | :--- |
| cpu_instrs (all 11 subtests) | **Passed** |
| instr_timing | **Passed** |
| mem_timing | intentionally failing — needs per-cycle memory interleaving (below) |
| dmg_sound 01/02/03/06/08/11 | **Passed** (registers, length, trigger, overflow, power) |
| dmg_sound 04/05/07 | pinned deviations — two sweep-timer edges |
| dmg_sound 09/10/12 | pinned deviations — wave-RAM access while channel 3 plays |
| dmg-acid2 (PPU) | **23040/23040 pixels**, exact match with the reference |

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
| MBC3 + RTC | works — 7-bit banking, 32 KB cart RAM, latched seconds/minutes/hours/days, halt and day carry; pinned by a synthetic conformance ROM with a ROM-only negative control |
| CGB-only titles | won't run (DMG mode only; CGB-enhanced-but-DMG-compatible titles boot in DMG mode) |
| Audio (APU) | four channels + sweep/wave/noise, 44.1 kHz stereo, AudioQueue host output |
| Audio accuracy | 6/12 blargg dmg_sound tests pass; deviations listed below |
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
 *within* an instruction needs per-cycle interleaving, still open.
 Instruction-boundary timing (instr_timing) passes fully.
- The HALT bug (IMU=0 wrap-around fetch) is not emulated; HALT with IME=0
 simply continues execution.
- Illegal opcodes execute as quiet 4-cycle NOPs rather than locking up.
- STOP behaves like HALT.
- APU channels are clocked once per output sample (~95 T-cycles) instead of
 per T-cycle; periods are exact, sub-sample register-write phase is not.
- DMG wave-RAM conflicts are not modelled: CPU reads and writes while channel
 3 is playing hit the stored byte rather than racing the sample fetch. The
  hardware redirect applies only during the wave fetch cycle, so fixing it
  needs per-T-cycle CPU/APU interleaving (the same infrastructure as
  mem_timing). This is why dmg_sound 09/10/12 fail; 04/05/07 are sweep-timer
  edge cases.
- The APU mixes signed channel levels (`+vol`/`-vol`) rather than modelling the
  DAC's DC offset and the amplifier's high-pass response.
- The MBC3 RTC counts *emulated* time (4.19 MHz), not wall time, and is not
  battery-persisted; this keeps runs deterministic and the core free of file
  I/O. Halt, latching and the 9-bit day counter behave like hardware.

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
- **Phase 2 (done)**: scanline PPU (BG/window/sprites), tigr cart + Cocoa
  window, keyboard, golden-frame hashes, MBC1/MBC5 banking.
- **Phase 3 (done)**: DMG APU (pulse+sweep, wave, noise, frame sequencer,
  stereo mix), 44.1 kHz AudioQueue output, WAV/audio-hash tooling, blargg
  dmg_sound regression set.
- **Next**: per-T-cycle memory/APU interleaving (unlocks mem_timing and the
  wave-RAM conflict tests), CGB mode.
