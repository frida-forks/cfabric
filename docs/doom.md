# Can CFabric compile Doom?

Short answer: **Doom now compiles, links and runs its startup sequence.**
All 80 engine translation units compile, all 82 objects (engine + port) link
with 0 undefined symbols, and the linked engine executes until it asks for an
IWAD — which this machine does not have. On ARM64/macOS:

```sh
make doom-progress DOOM_SRC=/path/to/doomgeneric   # 80/80 compile
make doom-link     DOOM_SRC=/path/to/doomgeneric   # 82 TUs link, 0 undefined
make doom-link DOOM_SRC=... DOOM_LINK_RUN=1        # ...and run the startup
```

Reproduce:

```sh
git clone --depth 1 https://github.com/ozkl/doomgeneric /tmp/doom
make doom-progress DOOM_SRC=/tmp/doom
```

`tools/doom_triage.py` wraps each TU as `#include "<tu>.c"` plus an empty
`main`, compiles it with `--emit-only` (code generation and extern resolution,
no execution) and buckets the result:

| Bucket | Meaning |
|---|---|
| `PASS` | compiles and is self-contained |
| `LINK` | compiles to code, but references a symbol another TU must provide |
| `ERROR` | the frontend rejects it; the verbatim first diagnostic is printed |

`LINK` counts as success here: the TU got through the frontend and both
backends, and what it needs is a linker.

## Measured

doomgeneric @ `SRC_DOOM` (82 `.c` files, 2 of which define `main`):

| | TUs |
|---|---|
| PASS | 19 |
| LINK | 61 |
| ERROR | 0 |
| **compiles** | **80 / 80 (100%)** |

The last two holders were `i_system.c` and `m_misc.c`, which *define* variadic
functions (`I_Error`, `M_snprintf`, `M_vsnprintf`). They needed C99 varargs,
which now exists on ARM64 (see below).

Doom also needs a `doom1.wad` at runtime and a port, but those are not
compiler questions.

## Separate compilation and linking (M2, ARM64)

`--link a.c b.c …` compiles each TU independently and links them in-process:

- each TU gets a **code base** (`g_cf.jit_base_off`) in the JIT slab and a
  **data base** (`g_cf.data_base`) in the arena, so `static` objects and code
  never collide between TUs;
- string literals are copied into the arena after each TU's globals — the
  compiler's own `str_pool` is reset per TU, so leaving them there would alias;
- a reference to a symbol this TU neither defines nor finds in libc becomes a
  **relocation**: a fixed-width 4-instruction `movz/movk` address placeholder
  plus the symbol name. After every TU has been compiled, each is resolved
  against the link symbol table (then `dlsym`) and patched;
- only **non-static** functions and objects enter the symbol table. Doom has
  many file-local helpers with identical names; publishing them would bind the
  wrong one. `tests/test_link.py` pins this with two TUs that each define
  `static int counter` and `static int helper(void)`.

The linker is a real one, not a concatenation: forward references (a TU calling
a function defined in a later TU) go through the relocation path, backward
references resolve eagerly, and both orders are tested against clang.

Measured on doomgeneric:

| | |
|---|---|
| TUs linked | **82** (80 engine + stub port + driver) |
| code | 1,034,080 B |
| data | 459,904 B |
| cross-TU relocations patched | **2,104** |
| undefined symbols | **0** |
| link+compile time | ~0.6 s for all 82 TUs |

Running the linked engine without an IWAD prints the real startup sequence —
banner, `Z_Init` with its 600,000-byte zone, defaults, `.default.cfg`, IWAD
probing — and exits the way Doom does when no game data is found. That output
is byte-identical to a clang build of the same 82 files, except the malloc'd
zone address.

Still missing for a playable game: an IWAD (`doom1.wad`) and a real port. The
port above is a 12-line headless stub for the six `DG_*` hooks; a windowed one
can use TIGR, which is already in `examples/tigr`.

## Running it: the shareware IWAD

The freely redistributable shareware IWAD is not committed (4 MB binary); fetch
it with:

```sh
make doom-wad      # wads/doom1.wad, 4,196,020 bytes, 1264 lumps, IWAD magic
make doom-run DOOM_SRC=/path/to/doomgeneric
```

`examples/doom/port_headless.c` is a headless port: it writes the framebuffer
to `doom_frame.ppm` at frame 90 and exits. The linked engine runs Doom's whole
startup against the real WAD:

```
                           Doom Generic 0.1
Z_Init: Init zone memory allocation daemon.
zone memory: 0x..., 600000 allocated for zone
Using . for configuration and saves
V_Init: allocate screens.
M_LoadDefaults: Load system defaults.
saving config in .default.cfg
IWAD found: wads/doom1.wad
...
I_Init: Setting up machine state.
M_Init: Init miscellaneous info.
R_Init: Init DOOM refresh daemon - ...................
P_Init: Init Playloop state.
S_Init: Setting up sound.
HU_Init: Setting up heads up display.
ST_Init: Init status bar.
I_InitGraphics: framebuffer: 640x400, RGBA 8888
```

That is the whole WAD load, palette/texture/sprite/flat setup, status bar and
video setup — then it **dies on the first level load** (SIGBUS).

### Three miscompiles found by running it (all fixed)

Running the engine surfaced three real compiler bugs. None was a parse failure;
all were silent miscompiles:

**1. Unsized local arrays reserved no stack.** For `int a[] = { ... }` the
declarator has no length, so `cf_type_size()` returned 0 and the frame reserved
nothing — then the initializer wrote every element *past the frame*, into the
caller's saved registers. Doom's `S_Start` does exactly this with its
`int spmus[] = { mus_e3m4, ... }` table; the saved `x29`/`x30`/`x19`/`x20`
came back as pairs of small integers (22/20, 21/5, 16/13 — the music lump
numbers) and the `ret` jumped to `0x0000000500000015`.

The frame is now sized from the initializer (brace elements, or a string
literal for `char a[] = "..."`), an over-long initializer is a compile error
instead of a stack smash, and local arrays of structs with brace initializers
work too (they previously hit "cannot dereference non-pointer type").

**2. `colfunc()` was emitted as a direct call to the symbol.** Doom calls
through `void (*colfunc)(void);`, which is an *extern variable* in
`r_segs.c`/`r_plane.c` but defined in `r_main.c`. The frontend sent any
`name(...)` that was not a local or global to the direct-call path, found
`colfunc` in the extern table, and emitted an extern call — so in link mode the
relocation resolved to the *data* symbol and the renderer jumped into `.data`
at the address of `colfunc`. An `extern` variable of function-pointer type is
now loaded and called indirectly; a direct call to a variable is a hard error.

**3. Block-scope `extern` objects became uninitialised locals.**
`void RunTic(void) { extern boolean advancedemo; ... if (advancedemo) ... }`
(in `d_net.c`) created a *new local* named `advancedemo` instead of referring
to the global, so the test read stack garbage. The demo loop then restarted
every tick: `gamestate` flip-flopped between `GS_LEVEL` and `GS_DEMOSCREEN`,
which is also what made the screen wipe look like it never completed. Block-
scope `extern` objects (including arrays, e.g. `extern int forwardmove[2];`)
are now registered as extern variables and alias the real object.

Each is pinned by a test: `tests/programs/20_unsized_local_arrays.c` (all four
backends, diffed against clang), and three cases in `tests/test_link.py`
(extern function-pointer call in both link orders, block-scope extern
scalar/array aliasing, undefined-symbol diagnostics).

### What it renders

With the shareware IWAD the engine initialises, loads `doom1.wad`, builds the
BSP (236 nodes on E1M1), starts a game and draws the title screen, the ordering
page, the credits, and the full status bar (ammo, health, arms, face, armour,
ammo counts). `examples/doom/port_headless.c` captures the framebuffer to a PPM
so this is checkable rather than anecdotal:

| run | screen | FNV-1a of the 640×400 RGB frame |
|---|---|---|
| `make doom-run` (frame 90) | title screen + status bar | `0860bf69` |
| `-warp 1 1` (frame 150) | level view + status bar | `bf81a2b1` |

**Open issue:** the 3D view renders black. Everything around it is correct —
the BSP walk runs (arms are visible in the status bar, the face animates), the
view parameters are right (`viewwidth=320`, `viewheight=168`, player at
E1M1's start, `viewz=41`), and the HUD drawn from the same buffer is perfect —
so this is inside the wall/plane drawing path (likely the lighting/colormap
tables used by `R_DrawColumn`/`R_DrawSpan`, which are the only path that goes
through `colormaps`). That is the next thing to chase.

## C99 varargs (ARM64)## C99 varargs (ARM64)## C99 varargs (ARM64)

`va_start`, `va_arg`, `va_end` and `va_copy` are implemented for ARM64/Darwin,
in the callee. Two facts make it small:

- On Darwin/ARM64 variadic arguments are passed **on the stack** in a contiguous
  area, which CFabric's `OP_ARG` already did for calls to `printf` and friends.
- Therefore `va_list` is a plain pointer that walks that area, and
  `sizeof(va_list) == 8` — the same as clang. `va_list` is typedef'd to
  `char *`, so a `va_list` parameter (`M_vsnprintf`) and forwarding one to
  `vsnprintf` are ABI-exact.

`OP_VA_BASE` materialises the first variadic argument (`sp + frame_size +
named-stack bytes`); `va_arg` is ordinary IR — load at the pointer, then
`ap += 8` — so no new node type per type.

`tests/test_varargs.py` compares a variadic `sum`, a `va_copy`, a mixed
`(const char *, double, int, long long)` list and a `vsnprintf` forwarder
against a clang build byte for byte. Other targets reject variadic
*definitions* with a clear message rather than miscompiling: SysV and RV64 use
different `va_list` representations.

## What was missing (and is now implemented)

Each item below was a real rejection or a silent miscompile found by running the
triage tool, not by reading Doom:

| Construct | Where Doom uses it | Fix |
|---|---|---|
| `enum { false, true }` | `doomtype.h` | `true`/`false`/`NULL` lex as keywords; the enum parser now accepts them as names |
| Block-scope `enum { … };` with no declarator | `am_map.c` (`AM_clipMline`) | type-only local declaration |
| `register int i;` | `am_map.c` | storage-class keyword |
| `char *msg[] = { "…" }` | `dstrings.c`, `info.c`, `sounds.c` | string literals in global initializers (`OP_STR_ADDR` in `__cf_init_globals`) |
| `&array[i]` as a global initializer | `g_game.c`, `tables.c` | data-arena offset in the initializer (`OP_GLOB_ADDR`) |
| `sizeof("iddt")`, `sizeof(*tbl)` in a constant initializer | `am_map.c`, `m_config.c` | constant-context `sizeof` on literals, globals and dereferences |
| `char name[9]` field from a literal | `p_spec.c`, `p_switch.c`, `sounds.c` | string → char-array initializer for struct fields and rows |
| `char rows[3][8] = { "a", "b" }` | `d_main.c`, `m_menu.c` | string rows for char matrices (global and local) |
| Local `struct s x = { 1, {2,3} }` | `wi_stuff.c` | nested-brace initializers for local aggregates |
| `(p-1)->field = v`, `(x) \|= bit` | `p_maputl.c`, `am_map.c` | parenthesised lvalues as assignment targets |
| Multi-statement macro `DOOUTCODE` | `am_map.c` | the same fix: `(x) = 0;` is now an lvalue |
| Macro call spanning lines | `d_main.c` (`DEH_String`) | logical-line collection follows unbalanced parentheses |
| `\`-newline inside a string literal | `f_finale.c` | C99 line splicing |
| Macro bodies > 512 bytes | `d_englsh.h` (`E3TEXT`) | macro bodies live in a shared pool, no silent truncation |
| Block-scope `extern` prototype | `i_video.c` | registered as an extern, calls resolve |
| `extern` *variables* (`stdout`, `stderr`, `errno`) | `p_map.c`, `m_misc.c` | real extern-object support: address from `dlsym`, load at the object's type |

The last one is a genuine feature rather than a Doom patch: an `extern int x;`
used to reserve arena space and read zero. It now resolves the symbol and is a
proper lvalue, so `fprintf(stderr, …)` passes the host's `FILE *`.

Capacity constants were raised where Doom exceeded them — `MAX_INC_DEPTH` 4→12,
`MAX_MACROS` 512→4096, `MAX_ENUMS` 512→2048, `MAX_CORES` 512→1024,
`MAX_EXTERNS` 512→1024, `MAX_GLOB_INITS` 4096→65536 (Doom's sine tables are
12k entries), `MAX_STRUCT_FIELDS` 32→64. Only `MAX_TOKENS` matters for the
footprint and it did **not** need to grow: the heaviest Doom TU is 62k tokens
against a 131k cap. Node counts are also comfortable (3.3k for `v_video.c`
against 65,534).

## Why the remaining work is a linker, not a parser

Every `LINK` TU needs a symbol defined elsewhere. CFabric resolves externs with
`dlsym(RTLD_DEFAULT, …)`, so a cross-TU reference is a *runtime* miss, not a
link error — there is no way to combine two compiled TUs today. Doom is 80 such
TUs.

Amalgamating them into one file is not a shortcut: `clang` itself rejects the
80-file unity build (`anim_t` is defined differently in `p_*.c`), and the
whole-program caps (334k tokens, ~1M nodes) are far past the 16-bit wire-ID
ceiling by design.

So the sequence is:

- ~~**M1 — varargs**~~: done for ARM64/Darwin (above). x86-64 and RV64 need
  their own `va_list` layouts before those targets can define variadic
  functions.
- ~~**M2 — separate compilation + a linker**~~: done for ARM64 (above). Other
  targets need their own relocation patchers; the design (per-TU code/data
  base + symbol table + `movz/movk` fixups) carries over.
- **M3 — port**: doomgeneric's surface is six functions (`DG_Init`,
  `DG_DrawFrame`, `DG_SleepMs`, `DG_GetTicksMs`, `DG_GetKey`,
  `DG_SetWindowTitle`); TIGR is already in `examples/tigr` and opens a Cocoa
  window.

Doom is single-threaded and fixed-point, so `--parallel` does nothing for it
and there are no FP-rounding hazards.

## Debugging notes

- `CF_DUMP_PP=1 ./cfabric …` writes the preprocessed text exactly as tokenized
  to `/tmp/pp.txt`; compiler diagnostics report line numbers into that file.
  This is how the `E3TEXT` truncation and the line-spanning `DEH_String` call
  were found.
- `--emit-only` compiles and emits but does not run, which is what makes
  "compiles" observable without a `main` that works yet.
- The triage tool must not use the wasm backend as its oracle: wasm cannot
  represent extern function addresses (`OP_CORE_ADDR` with `aux == 1`), so it
  reports failures the native backend handles.
