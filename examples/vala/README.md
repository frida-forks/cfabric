# Vala examples

Build CFabric with `make` and run these commands from the repository root.

| Program | Exercises | Expected output |
| --- | --- | --- |
| `inference.vala` | `var` inference, floating-point arithmetic, casts, command-line arguments, `string.printf()` | `6.00 units (6 whole)` printed twice |
| `arrays.vala` | Array literals, fixed-size allocation, indexing, `.length`, `for`, and `foreach` | `sum=6 dot=32` |
| `iterators.vala` | A struct iterator with nullable `next_value()` and `foreach` | `6` |
| `objects.vala` | Struct copies, named constructors, implicit receivers, and class aliases | `original=8 copy=11 marker=13 moves=1` |
| `native_out.vala` | Calling libc's math ABI through `extern`, `CCode`, and an `out` parameter | `whole=5 fraction=0.25` |
| `posix.vala` | `using Posix`, `STDOUT_FILENO`, and `write` | `hello from POSIX` |
| `glib.vala` | `using GLib`, the monotonic clock, process environment, and `g_print` | `hello from GLib` |
| `glib_callbacks.vala` | Bound methods and capturing lambdas passed to GLib idle sources | `42` |
| `native_callbacks.vala` and `native_callbacks.c` | Borrowed and retained callbacks across a C ABI, with explicit user-data positions | `40`, `41`, and `42` on separate lines |
| `native_delegate_results.vala` and `native_delegate_results.c` | Owned and borrowed C callback results, target lifetime, and a Vala callback returned through C | `native delegate results: 42` |
| `native_virtual_delegates.vala` and `native_virtual_delegates.c` | C and Vala virtual dispatch, borrowed delegate lifetimes, reordered results, and a wrapperless native interface | `native virtual delegates: 42` |
| `native_virtual_arrays.vala` and `native_virtual_arrays.c` | Owned and borrowed array results, reordered length outputs, rectangular arrays, and zero-terminated results across native virtual slots | `native virtual arrays: 42` |
| `borrowed_delegate_library.vala` and `borrowed_delegate_client.vala` | A `valac` library with generated GObject bindings and an inherited method returning a borrowed delegate | `borrowed delegate library: 42` |
| `native_record_values.vala` and `native_record_values.c` | A record input across a C ABI, caller-allocated record results, and managed string fields | `native record values: 42 after` |
| `native_struct_values.vala` and `native_values.c` | C structs passed and returned by value, including packed records and floating-point aggregates | `native struct values: 42` |
| `native_variadic.vala` and `native_variadic.c` | Variadic calls in both directions, a copied `va_list`, a native `va_list` parameter, and mixed-width fixed stack arguments | `native variadic: 42` |
| `exported_delegates.vala` and its C and Vala clients | Shared-library callback ownership, delegate results and `ref`/`out` parameters, and native `GError` propagation | `exported delegates: 42` |
| `exported_variadic.vala` and its C and Vala clients | Shared-library variadic exports, a `va_list` entry point, format attributes, and sentinels in the generated VAPI | `exported variadic: 42` |
| `managed_structs.vala` | A struct with a capturing delegate and boxed value, struct copying, and `ref` and `out` parameters | `40 42` |
| `gtkhello.vala` | GTK 4 bindings, a GObject signal, and a capturing lambda | A window with “Hello, world!” |
| `constants.vala` | Local `const` declarations and a constant expression | `3 x 4 = 12 cells` |
| `checked_views.vala` | Scoped array view, slice bounds, and a read-only call with contracts | Exit status 0 |
| `checked_view_calls.vala` | Read-only and transitive write effects on array arguments | Exit status 0 |
| `checked_borrow_results.vala` | A borrowed slice returned by a helper and tied to the caller's owner | Exit status 0 |
| `checked_collection_entries.vala` | A borrowed lookup in a fixed-size array with entry replacement and removal | Exit status 0 |
| `checked_view_last_use.vala` | Append after the last use of a view, branch-specific mutation, and fresh loop borrows | Exit status 0 |
| `checked_hash_entries.vala` | Checked GLib hash entry lookups, owning aliases, and mutation after the last use | Exit status 0 |

```sh
for example in inference arrays constants objects native_out posix; do
    ./cfabric "examples/vala/$example.vala" || exit $?
done
./cfabric examples/vala/inference.vala meters
./cfabric --profile=posix examples/vala/iterators.vala
./cfabric --profile=posix examples/vala/managed_structs.vala
```

Run the checked examples with the Vala array-view verifier.

```sh
./cfabric --profile=posix --checked-views examples/vala/checked_views.vala
./cfabric --profile=posix --checked-views examples/vala/checked_view_calls.vala
./cfabric --profile=posix --checked-views examples/vala/checked_borrow_results.vala
./cfabric --profile=posix --checked-views examples/vala/checked_collection_entries.vala
./cfabric --profile=posix --checked-views examples/vala/checked_view_last_use.vala
./cfabric --profile=gobject --checked-views examples/vala/checked_hash_entries.vala
```

With the GLib development package installed, CFabric can read its `.pc`
metadata and load the library for the JIT or link a native executable.

```sh
./cfabric --pkg glib-2.0 examples/vala/glib.vala
./cfabric --pkg glib-2.0 -o /tmp/cfabric-vala-glib examples/vala/glib.vala
/tmp/cfabric-vala-glib
./cfabric --pkg glib-2.0 examples/vala/glib_callbacks.vala
```

Build the C callback example on a hosted target.

```sh
cc -c examples/c/vala/native_callbacks.c -o /tmp/cfabric-vala-callbacks.o
./cfabric --profile=posix -o /tmp/cfabric-vala-callbacks \
    examples/vala/native_callbacks.vala /tmp/cfabric-vala-callbacks.o
/tmp/cfabric-vala-callbacks

cc -c examples/c/vala/native_delegate_results.c -o /tmp/cfabric-vala-delegate-results.o
./cfabric --profile=posix --vala-c-header=native_delegate_results.h -I examples/c/vala \
    -o /tmp/cfabric-vala-delegate-results examples/vala/native_delegate_results.vala \
    /tmp/cfabric-vala-delegate-results.o
/tmp/cfabric-vala-delegate-results

cc $(pkg-config --cflags gobject-2.0) -c examples/c/vala/native_virtual_delegates.c \
    -o /tmp/cfabric-vala-virtual-delegates.o
./cfabric --pkg gobject-2.0 --pkg native-virtual-delegate-demo --vapidir examples/vala \
    -I examples/c/vala -o /tmp/cfabric-vala-virtual-delegates \
    examples/vala/native_virtual_delegates.vala /tmp/cfabric-vala-virtual-delegates.o
/tmp/cfabric-vala-virtual-delegates

cc $(pkg-config --cflags gobject-2.0) -c examples/c/vala/native_virtual_arrays.c \
    -o /tmp/cfabric-vala-virtual-arrays.o
./cfabric --pkg gobject-2.0 --pkg native-virtual-array-demo --vapidir examples/vala \
    -I examples/c/vala -o /tmp/cfabric-vala-virtual-arrays \
    examples/vala/native_virtual_arrays.vala /tmp/cfabric-vala-virtual-arrays.o
/tmp/cfabric-vala-virtual-arrays

cc $(pkg-config --cflags glib-2.0) -c examples/c/vala/native_record_values.c \
    -o /tmp/cfabric-vala-record-values.o
./cfabric --pkg glib-2.0 --pkg native-record-demo --vapidir examples/vala \
    -o /tmp/cfabric-vala-record-values examples/vala/native_record_values.vala \
    /tmp/cfabric-vala-record-values.o
/tmp/cfabric-vala-record-values

cc -c examples/c/vala/native_values.c -o /tmp/cfabric-vala-struct-values.o
./cfabric --profile=posix --vala-c-header=native_values.h -I examples/c/vala \
    --pkg native-values-demo --vapidir examples/vala -o /tmp/cfabric-vala-struct-values \
    examples/vala/native_struct_values.vala /tmp/cfabric-vala-struct-values.o
/tmp/cfabric-vala-struct-values

cc -c examples/c/vala/native_variadic.c -o /tmp/cfabric-vala-variadic.o
./cfabric --profile=posix --pkg native-variadic-demo --vapidir examples/vala \
    -o /tmp/cfabric-vala-variadic examples/vala/native_variadic.vala /tmp/cfabric-vala-variadic.o
/tmp/cfabric-vala-variadic
```

Build a library with `valac` and use its generated VAPI from CFabric.

```sh
root=$PWD
build=$(mktemp -d)
(
    cd "$build" || exit $?
    valac -C -d . --library=foreign-borrow --vapi foreign-borrow.vapi -H foreign_borrow.h \
        --basedir "$root/examples/vala" "$root/examples/vala/borrowed_delegate_library.vala" || exit $?
    case "$(uname -s)" in
        Darwin)
            library=libforeign-borrow.dylib
            cc -dynamiclib -I . borrowed_delegate_library.c \
                $(pkg-config --cflags --libs gobject-2.0) -o "$library" || exit $?
            ;;
        *)
            library=libforeign-borrow.so
            cc -shared -fPIC -I . borrowed_delegate_library.c \
                $(pkg-config --cflags --libs gobject-2.0) -o "$library" || exit $?
            ;;
    esac
    "$root/cfabric" --vapidir . --pkg foreign-borrow -o borrowed-client \
        "$root/examples/vala/borrowed_delegate_client.vala" "./$library" \
        -Wl,-rpath,"$build" || exit $?
    ./borrowed-client
)
```

Build a shared library and run both delegate clients on hosted macOS. The
same example can be built with a `.so` on Linux.

```sh
root=$PWD
build=$(mktemp -d)
(
    cd "$build" || exit $?
    "$root/cfabric" --library=delegate-demo -H delegate_demo.h --gir DelegateDemo-1.0.gir \
        -shared -o libdelegate-demo.dylib "$root/examples/vala/exported_delegates.vala" || exit $?
    cc -I . "$root/examples/c/vala/exported_delegates_client.c" ./libdelegate-demo.dylib \
        -Wl,-rpath,"$build" $(pkg-config --cflags --libs gobject-2.0) -o c-client || exit $?
    "$root/cfabric" --vapidir . --pkg delegate-demo -o vala-client \
        "$root/examples/vala/exported_delegates_client.vala" ./libdelegate-demo.dylib \
        -Wl,-rpath,"$build" || exit $?
    ./c-client && ./vala-client
)
```

Build the variadic example as a shared library and run both clients.

```sh
root=$PWD
build=$(mktemp -d)
case "$(uname -s)" in
    Darwin) library=libvariadic-demo.dylib ;;
    *) library=libvariadic-demo.so ;;
esac
(
    cd "$build" || exit $?
    "$root/cfabric" --profile=posix --library=variadic-demo -H variadic_demo.h \
        --gir VariadicDemo-1.0.gir -shared -o "$library" \
        "$root/examples/vala/exported_variadic.vala" || exit $?
    cc -I . "$root/examples/c/vala/exported_variadic_client.c" "./$library" \
        -Wl,-rpath,"$build" -o c-client || exit $?
    "$root/cfabric" --profile=posix --vapidir . --pkg variadic-demo -o vala-client \
        "$root/examples/vala/exported_variadic_client.vala" "./$library" \
        -Wl,-rpath,"$build" || exit $?
    ./c-client && ./vala-client
)
```

Use the reference compiler to check the POSIX profile or GLib bindings.

```sh
valac --profile=posix -o /tmp/valac-posix examples/vala/posix.vala
valac --pkg glib-2.0 -o /tmp/valac-glib examples/vala/glib.vala
/tmp/valac-posix
/tmp/valac-glib
```

## GTK 4

Install the GTK 4 development package, including `gtk4.pc`. CFabric resolves
the package metadata and compiles the original Vala source to native code.
The hello example uses the built-in GTK bindings.

```sh
./cfabric --pkg gtk4 -o /tmp/gtkhello examples/vala/gtkhello.vala
/tmp/gtkhello
```

For comparison, build the same source with `valac --pkg gtk4`.
