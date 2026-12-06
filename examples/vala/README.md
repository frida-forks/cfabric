# Vala examples

Build CFabric with `make` and run these commands from the repository root.

| Program | Exercises | Expected output |
| --- | --- | --- |
| `inference.vala` | `var` inference, floating-point arithmetic, casts, command-line arguments | `6.00 units (6 whole)` |
| `arrays.vala` | Array literals, fixed-size allocation, indexing, `.length`, `for`, and `foreach` | `sum=6 dot=32` |
| `objects.vala` | Struct copies, named constructors, implicit receivers, and class aliases | `original=8 copy=11 marker=13 moves=1` |
| `native_out.vala` | Calling libc's math ABI through `extern`, `CCode`, and an `out` parameter | `whole=5 fraction=0.25` |
| `posix.vala` | `using Posix`, `STDOUT_FILENO`, and `write` | `hello from POSIX` |
| `glib.vala` | `using GLib`, the monotonic clock, process environment, and `g_print` | `hello from GLib` |
| `constants.vala` | Local `const` declarations and a constant expression | `3 x 4 = 12 cells` with `valac`. CFabric currently rejects `const`. |

```sh
for example in inference arrays objects native_out posix; do
    ./cfabric "examples/vala/$example.vala" || exit $?
done
./cfabric examples/vala/inference.vala meters
```

With the GLib development package and `pkg-config` installed, you can run the
GLib example in the JIT or link it as a native executable on hosted ARM64.
CFabric uses the linker flags from `pkg-config`.

```sh
pkg-config --modversion glib-2.0
./cfabric examples/vala/glib.vala
./cfabric -o /tmp/cfabric-vala-glib $(pkg-config --libs glib-2.0) examples/vala/glib.vala
/tmp/cfabric-vala-glib
```

Use the reference compiler to check the POSIX profile, GLib bindings, or the
constant-declaration probe.

```sh
valac --profile=posix -o /tmp/valac-posix examples/vala/posix.vala
valac --pkg glib-2.0 -o /tmp/valac-glib examples/vala/glib.vala
valac -o /tmp/valac-constants examples/vala/constants.vala
/tmp/valac-posix
/tmp/valac-glib
/tmp/valac-constants
```
