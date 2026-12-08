# 8-Bit Computer Hardware Graphics Reference

Overview of classic 8-bit computer graphics hardware, focusing on Z80-based machines supported by `cfabric --arch=z80` as well as contemporary 6502/6809 systems for comparison.

## Summary Comparison

| System | CPU | Video Chip | Text Modes | Bitmap / Graphics Modes | Palette / Colors | Hardware Sprites |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **ZX Spectrum 48K** | Z80 | ULA | 32×24 (software) | 256×192 (1-bit + 32×24 attributes) | 15 colors (7×2 brightness + black); 2 per 8×8 cell | None |
| **MSX1** | Z80 | TI TMS9918A VDP | 40×24, 32×24 | 256×192 (Screen 2), 64×48 (Screen 3) | 15 colors + transparent | 32 sprites (4/scanline) |
| **Amstrad CPC** | Z80 | Motorola 6845 CRTC + Gate Array | 20×25, 40×25, 80×25 | Mode 0: 160×200 (16c)<br>Mode 1: 320×200 (4c)<br>Mode 2: 640×200 (2c) | 27-color hardware palette | None |
| **Commodore 64** | 6510 | MOS VIC-II | 40×25 | 320×200 (2c/cell), 160×200 (4c/cell) | 16 fixed colors | 8 hardware sprites |
| **Atari 8-bit** | 6502 | ANTIC + CTIA/GTIA | 40×24, 20×24, 20×12 | Up to 320×192 (2c), 160×192 (4c), 80×192 (16c) | Up to 256 colors (GTIA: 16 hues × 16 lum) | 4 players + 4 missiles |
| **Apple II** | 6502 | Discrete TTL | 40×24 | Lo-Res: 40×48 (16c)<br>Hi-Res: 280×192 (6c NTSC artifact) | 16 (Lo-Res) / 6 (Hi-Res) | None |

---

## Z80 Target Details for CFabric

### 1. ZX Spectrum 48K (`.sna` via `cfabric --arch=z80 -o out.sna`)
- **Bitmap VRAM (`0x4000`–`0x57FF`, 6,144 bytes)**: 256×192 1-bit pixels arranged in three 64-line screen thirds. For pixel `(x, y)`:
  - `addr = 0x4000 + (third << 11) + (line << 8) + (char_row << 5) + (x >> 3)`
  - `bit = 0x80 >> (x & 7)`
- **Attribute RAM (`0x5800`–`0x5AFF`, 768 bytes)**: 32×24 cells, 1 byte per 8×8 pixel block:
  - Bits `0..2`: INK (foreground)
  - Bits `3..5`: PAPER (background)
  - Bit `6`: BRIGHT
  - Bit `7`: FLASH
- **Example**: [examples/mandelbrot_spectrum.c](file:///Users/lasarux/ai/projects/compilers/cfabric/examples/mandelbrot_spectrum.c)

### 2. MSX1 / TI TMS9918A VDP (`.rom` via `cfabric --arch=z80 -o out.rom`)
- **I/O Ports**:
  - `0x98`: VRAM data read/write (auto-increments internal 14-bit VDP address)
  - `0x99`: VDP control/register write (write low byte, then `(high & 0x3F) | 0x40` for VRAM write; or `val`, `0x80 | reg` for register write)
- **Graphics 2 (`SCREEN 2`, 256×192)**:
  - `R#0 = 0x02` (`M3=1`), `R#1 = 0xA2` (blanked during VRAM fill) → `0xE2` (display ON)
  - `R#2 = 0x06` → Name Table at `0x1800–0x1AFF` (`32×24` tiles, `0..255` × 3 banks)
  - `R#3 = 0xFF` → Color Table at `0x2000–0x37FF` (`6,144` bytes, `(fg << 4) | bg` per 8×1 line)
  - `R#4 = 0x03` → Pattern Generator Table at `0x0000–0x17FF` (`6,144` bytes, `3 × 256 × 8` bytes)
  - `R#7 = 0x01` → Backdrop = black
- **Example**: [examples/mandelbrot_msx.c](file:///Users/lasarux/ai/projects/compilers/cfabric/examples/mandelbrot_msx.c)

### 3. CP/M ASCII (`.com` via `cfabric --arch=z80 -o out.com`)
- Uses BDOS `CALL 0x0005` (`C=2` for `putchar`, `C=0` for exit) at `ORG 0x0100`.
- **Example**: [examples/mandelbrot_z80.c](file:///Users/lasarux/ai/projects/compilers/cfabric/examples/mandelbrot_z80.c) (72×23 Q4.6 fixed-point Mandelbrot)

### 3. Amstrad CPC
- Uses a **Motorola 6845 CRTC** paired with a **Gate Array** for palette/mode selection (`Mode 0`: 160×200×16, `Mode 1`: 320×200×4, `Mode 2`: 640×200×2) mapped directly into Z80 RAM (`0xC000`–`0xFFFF` by default).
