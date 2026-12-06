# Vala frontend

CFabric parses Vala in [src/frontend/vala](../src/frontend/vala/) and lowers typed
values, calls, and control flow directly to its netlist. The shared optimizer and
code generators consume the same IR for Vala and C.

## Build and run

The default build includes C, Fab, Vala, and the legacy micro-language
translators. Select a smaller build with FRONTENDS.

    make FRONTENDS=vala
    make FRONTENDS=vala test-vala
    ./cfabric example.vala
    ./cfabric --lang=vala -e 'void main () { print ("hello\n"); }'

Use FRONTENDS='c fab vala' LEGACY_MICRO=0 for the three first-class
frontends without the legacy translators. Fab currently uses C for lowering,
so a build that includes Fab also includes C.

The CLI supports JIT execution, native object and executable output on hosted
ARM64, and the existing scalar WebAssembly and Verilog targets. The library
exposes cf_compile_vala() alongside cf_compile() and cf_compile_fab().

## Struct methods and classes

    struct Point {
        public int x;
        public int y;

        public Point (int x, int y) {
            this.x = x;
            this.y = y;
        }

        public void move (int distance) {
            x += distance;
        }

        public int sum () {
            return x + y;
        }
    }

    int main () {
        var p = Point (40, 0);
        p.move (2);
        return p.sum ();
    }

Calls pass a typed receiver directly. A method can read and write fields by
name or through this. Struct locals have value-copy semantics and struct
parameters are passed by reference. The optimizer can inline methods and
replace non-escaping fields with scalar registers. Plain classes have named
or default constructors, heap allocation, and reference counting for fields,
locals, and return values.

## Native calls

The frontend has built-in signatures for a subset of Posix, GLib.Environment,
GLib timing and printing, and GLib.Math. For example, Posix.write calls libc
write and GLib.get_monotonic_time calls g_get_monotonic_time through CFabric's
native ABI support. JIT execution loads GLib when a GLib binding is used.
Set CFABRIC_GLIB to the shared-library path to override discovery. When linking
an executable, pass the GLib linker flags before the Vala file.

    ./cfabric -o example $(pkg-config --libs glib-2.0) example.vala

Functions can also be declared directly in Vala source. Use extern to call
a symbol with the same name or CCode to specify its native name.

    [CCode (cname = "getpid", cheader_filename = "unistd.h")]
    extern int system_pid ();

    void main () {
        print ("%d\n", system_pid ());
    }

Extern calls use scalar and pointer ABI types. Ref and out parameters pass
the address of a typed local or field, including structs whose field layout
matches the native declaration. CFabric can link a native object alongside a
Vala file or resolve a symbol registered with cf_add_symbol() in an embedding
host.

This subset includes initialized locals, numeric inference, strings backed by
literals or borrowed native pointers, fixed-size local arrays, and common
control flow. VAPI files, inheritance and GObject registration, properties,
generics, and dynamic array ownership are outside the current subset.
