# TIGR (TIny GRaphics) compiled by CFabric

[erkkah/tigr](https://github.com/erkkah/tigr) is a single-header 2D graphics
library whose drawing primitives are **pure software rasterisation** over a
`TPixel *pix` buffer. The platform layers (Cocoa/Objective-C on macOS, X11, GDI,
GL) live in separate files, so with `TIGR_HEADLESS` the core compiles as plain C
with no dependencies — which makes it an excellent real-world target.

The vendored files are unmodified upstream copies:

| File | Lines | Role |
| :--- | ---: | :--- |
| `tigr.h` | 366 | public API: `Tigr`, `TPixel`, all prototypes |
| `tigr_internal.h` | 155 | backend-facing structs (GL/X11/Win32 parts are `#if`'d out) |
| `tigr_bitmaps.c` | 405 | the rasteriser: clear/fill/line/rect/circle/plot/blit/clip |
| `tigr_utils.c` | 141 | UTF-8 helpers + `tigrReadFile` |
| `tigr_demo.c` | 73 | CFabric demo: builds a scene, hashes it, writes a PPM |
| `tigr_sdl.c` | 118 | clang+SDL2 host that blits the framebuffer to a window |

## Run it

```sh
# Rasterise, print an FNV-1a hash of the 320x240 framebuffer, write a PPM
./cfabric examples/tigr/tigr_demo.c
open tigr_demo.ppm          # or: qlmanage -p tigr_demo.ppm

# Same scene in a window (SDL2 host, ordinary C compiled by clang)
brew install sdl2           # if needed
clang -O2 -I../.. -I/opt/homebrew/include/SDL2 -o tigr_sdl tigr_sdl.c \
      -L../.. -lcfabric -L/opt/homebrew/lib -lSDL2 \
      -Wl,-rpath,../.. -Wl,-rpath,/opt/homebrew/lib
./tigr_sdl                  # 60 fps, ESC to quit
./tigr_sdl 3                # headless: render 3 frames and exit (CI)
```

`make test` runs `tests/test_tigr.py`, which compiles the demo with both CFabric
and clang and requires the **hash and the full 230 KB PPM to be byte-identical**.

## Why the split

`tigrWindow()` on macOS is Objective-C (`tigr_osx.c`, 1,129 lines) and cannot be
compiled by CFabric — but it isn't needed: `Tigr` is a public struct, so the host
reads `screen->pix` directly and uploads it as an SDL texture. Keeping every SDL
call on the host side also means no SDL struct or union ever crosses into JIT'd
code, and the rendered function stays pure computation (usable unchanged from
bare-metal RISC-V, where the framebuffer would live in the data arena).

## Compiler fixes this needed

Compiling tigr surfaced four real gaps, all fixed in the compiler rather than by
patching the library:

1. **Struct parameters passed by value** — `tigrClear(bmp, tigrRGB(...))` is
   `TPixel` by value. Callee parameters of struct type now get their own
   memory copy from the address the caller passes.
2. **Struct returns used as arguments** — `f(g())` where both take/return a
   struct. The call result (an address into the callee's dying frame) is copied
   into a caller temp immediately, so the next callee's prologue cannot clobber it.
3. **`(*p) = value`** (parenthesised dereference as an assignment target) — used
   by tigr's UTF-8 decoder; previously a parse error.
4. **ARM64 >8 argument ABI** — `tigrBlitTint` has 9 int-class arguments; the
   caller masked the 9th into `x0` (clobbering parameter 0) instead of using the
   outgoing stack area, and the callee always read parameters from `x0..x8`.
   Both sides now follow AAPCS64. `tigrBlitAlpha` and `tigrBlitTint` both hit this.
5. **`fputc`/`fgetc`/`feof`/`ungetc`** were missing from the virtual `<stdio.h>`,
   so they became implicit variadic externs with garbage arguments.

Remaining gaps that tigr *does* exercise, left for later: `tigrPrint` needs
variadic function definitions (`va_list`), and `tigrLoadImage` needs `setjmp`
(the bundled inflater). Neither is used by the demo.
