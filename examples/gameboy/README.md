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
sequencer taps internal DIV bit 12 (512 Hz, and advances on DIV writes), which
drives length (256 Hz), sweep (128 Hz) and envelope (64 Hz); it freezes while
the APU is off and restarts at step 0 on power-up. NR10-NR52 read back with
their hardware masks, wave RAM is separate, and the DMG quirks are modelled:
length counters survive power-off, length registers stay writable while off, a
zero length loads the maximum, the NRx4 enable edge clocks length in the first
half of a period, the sweep's enable flag is set only by a trigger, and
clearing the sweep direction after a subtract calculation disables CH1.

Wave RAM also behaves like a DMG: while channel 3 is playing, CPU reads return
0xFF and writes are ignored unless the access lands exactly on the cycle the
channel fetches its sample, in which case it is redirected to the byte being
played. Retriggering during that fetch corrupts the first wave-RAM bytes.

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

**All 13 blargg CPU/timing suites pass** through both compilers, and **all 12
blargg DMG sound hardware tests pass**:

| suite | verdict |
| :--- | :--- |
| cpu_instrs (all 11 subtests) | **Passed** |
| instr_timing | **Passed** |
| mem_timing | **Passed** — memory accesses are timed per M-cycle |
| dmg_sound 01–12 | **Passed** (registers, length, trigger, sweep, power, wave-RAM conflicts) |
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

(The 60 fps realtime target is 4.19 MHz.) With the PPU, APU and M-cycle
interleaving all live, a full Libbet frame costs ~0.6 ms through clang and
~1.2 ms through the JIT — still far inside the 16.7 ms frame budget.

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
| Audio accuracy | 12/12 blargg dmg_sound hardware tests pass |
| Mid-frame PPU register effects | scanline accuracy (documented) |
| Serial transfers | timed (~4096 T-cycles, captured on completion) — required by 2000-era homebrew that writes 0xFF to the IO area at boot |

Compatibility was probed against freeware titles from GameBrew's GB homebrew
list (run locally from /tmp, not vendored — licenses are mixed): Bomberman
(T.M), Balloon Man (Johan MacLeod), Poke Da Mon (Mike Kasprzak), Q*bert
(Paul Chinn) and BubbleFactory (Donald Hays) all boot to their title screens
and respond to Start; Bomberman and BubbleFactory play. Three separate fixes
were needed:

- **serial transfer timing**: these 2000-era ROMs write 0xFF to SC during IO
  init; completing the transfer instantly raised the interrupt at the wrong
  moment.
- **HALT wake ordering**: with IME set, waking from HALT must dispatch the
  interrupt *before* executing the instruction after HALT. BubbleFactory's
  main loop HALTs on a flag that its VBlank handler sets, so it never advanced.
- **post-boot register file**: the documented DMG values at PC=0x0100
  (LCDC=0x91, BGP=0xFC, OBP=0xFF, STAT bit 7). BubbleFactory only toggles LCDC
  bits 7 and 1, so starting from LCDC=0 left the background permanently off.

WanWan (Akino Hitoshi) is the remaining unresolved boot: it spins on the
serial port.

Vendored titles respect the license rule: Libbet (zlib) and blargg's suites
(freely redistributable). Candidates without a clear license (µCity has no
license file) are not vendored; multi-bank C homebrew (Tobu Tobu Girl) needs
its custom lcc/Java toolchain to build, and would first require MBC5.

## Documented deviations

- The HALT bug (IMU=0 wrap-around fetch) is not emulated; HALT with IME=0
 simply continues execution.
- Illegal opcodes execute as quiet 4-cycle NOPs rather than locking up.
- STOP behaves like HALT.
- The APU mixes signed channel levels (`+vol`/`-vol`) rather than modelling the
  DAC's DC offset and the amplifier's high-pass response; output is 44.1 kHz
  with no band-limiting.
- CPU timing is M-cycle accurate (4 T-cycles), which is all the memory and
  APU-divider tests require; it is not a full per-T-cycle bus model.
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

## WebAssembly

The core also compiles to a freestanding wasm32 module. It is the first
non-trivial CFabric-Wasm target because the CPU dispatches opcodes through
`static void (*opf[256])(void)` — i.e. `call_indirect` through a function table
that `gb_reset()` fills at run time.

```sh
./cfabric --wasm -o build/gb_core.wasm gb_core.c
node gb_wasm.js build/gb_core.wasm roms/dmg-acid2.gb 120
# hash=0x... fb=0x... frames=120 80.2ms
```

### Browser demo

`web/` is a complete front end for the Wasm module: canvas with the DMG palette,
WebAudio (sample-accurate scheduling of the APU stream), keyboard input,
drag-and-drop ROM loading, pause/mute, and a live FPS + state-hash readout. It
imports the same `web/gb_wasm_api.js` loader the Node harness uses.

```sh
make demo-gameboy-web-serve              # builds build/gb_core.wasm, serves the repo
open http://localhost:8000/examples/gameboy/web/

make demo-gameboy-web-serve PORT=8080    # another port
make demo-gameboy-web-serve BIND=0.0.0.0 # phone/LAN testing
```

`web/serve.py` is a small static server with `GET /health` (200 JSON, for
supervisors/probes), `application/wasm` MIME, `Cache-Control: no-store` so a
rebuilt module is picked up on reload, and health checks kept out of the log.

The page fetches `build/gb_core.wasm` and the vendored Libbet ROM, runs one
emulated frame per display frame (with a fixed-step accumulator so 120 Hz
displays stay at 60 emulated fps), and schedules the ~738 stereo samples each
frame ahead of `AudioContext.currentTime`. Frame budget is ~0.6 ms of emulation
per 16.7 ms frame, so the page has ample headroom.

The page has two query hooks: `?rom=<url>` picks another ROM and
`?frames=N` runs N frames synchronously and draws (used by tests and for
screenshots). `tests/test_gameboy_web.py` drives headless Chrome through
`?frames=N` and asserts the browser reports the same state hash as the
native CLI plus a byte-identical canvas `ImageData`; it skips cleanly when
Chrome is unavailable.

`gb_wasm.js` loads the ROM into the module's cart buffer (`gb_rom_store_addr`),
runs N frames, and prints the same state hash the native CLI prints plus an
FNV-1a over the framebuffer, so it can be diffed against `gb_cli --frames N`
exactly. `--cycles N` mode prints the same verdict/hash/cycle line as
`gb_cli --cycles N`.

Parity and speed (Apple M-series, Node 26/V8):

- all 13 blargg ROMs report "Passed" with byte-identical state hashes and cycle
  counts; dmg-acid2's 23,040 framebuffer bytes match the native JIT exactly;
- 600 frames of dmg-acid2 in ~0.34 s, versus ~0.22 s compiled natively by the
  CFabric JIT (~1.6×) — about 29× realtime, comfortably inside a 60 Hz browser
  frame budget.

## Phase plan

- **Phase 0 (done)**: dispatch spike — 120× realtime headroom.
- **Phase 1 (this)**: CPU + memory + interrupts + timer, blargg suites green.
- **Phase 2 (done)**: scanline PPU (BG/window/sprites), tigr cart + Cocoa
  window, keyboard, golden-frame hashes, MBC1/MBC5 banking.
- **Phase 3 (done)**: DMG APU (pulse+sweep, wave, noise, frame sequencer,
  stereo mix), 44.1 kHz AudioQueue output, WAV/audio-hash tooling; M-cycle
  memory timing (mem_timing); DIV-driven frame sequencer and DMG wave-RAM
  conflicts (dmg_sound 12/12).
- **Phase 4 (done)**: WebAssembly backend parity — function-pointer dispatch
  via `call_indirect`, Node harness, blargg + golden-frame differential tests.
- **Next**: browser demo (canvas/audio/keys), CGB mode, `mem_timing-2`, MBC3
  RTC battery persistence.
