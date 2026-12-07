# Vala compatibility roadmap

Use `valac 0.56.19` as the initial conformance reference. Match which programs
compile, how they behave, and how they interoperate with C and Vala libraries
under the GObject and POSIX profiles. Track features from newer releases
against their own version.

Vala source lowers directly to CFabric's shared netlist and native backends.
Keep the frontend independently buildable with `make FRONTENDS=vala`. Reuse
shared optimization, target ABI lowering, and package resolution. Keep direct
receiver and library calls eligible for optimization wherever dispatch and
ownership rules allow it.

## Current baseline

- The frontend supports inferred locals, constants, multiline strings,
  namespaces, enums and flags, common control flow, scalar arrays, and
  generic functions with explicit type arguments.
- `foreach` supports arrays, GLib lists and pointer arrays, and Gee
  array lists. It also supports `size` with `get(index)` and the
  `iterator()` protocols `next()` with `get()` and nullable `next_value()`.
- Multiple Vala source files share declarations and retain file-local imports.
  The frontend checks definite assignment of typed locals and enforces member
  and signature visibility.
- Functions, constructors, and virtual or abstract methods support
  preconditions and postconditions, with runtime diagnostics and
  compile-time warnings for provable violations.
- Struct methods use a typed receiver. Source classes support inheritance,
  sealed and abstract classes, virtual and abstract methods and properties,
  overrides, `base` access, constructor chaining, and destructor chaining.
  Interfaces support prerequisites, default and abstract methods,
  interface-qualified method implementations, and property dispatch.
  Runtime `is` and `as` work across class and interface references.
  Properties support separate getter and setter visibility.
  Static fields, properties, construction, and nested types are supported.
  The GObject profile supports scoped and unscoped locks for instance and
  static members.
- GObject subclasses, fundamental classes, and their interfaces register
  with GType under the GObject profile. Source classes participate in native
  instance layout, virtual dispatch, reference counting, and finalization.
  GObject creation methods can pass supported native properties to
  `Object (...)` and run instance `construct` blocks. Compact classes keep
  their own layout and can bind opaque C handles with lifetime hooks.
- The GObject profile supports error domains, typed catches, finally blocks,
  and propagation through the native `GError **` convention.
- Delegates support named functions, bound class methods, and lambdas that
  share captured locals. Native calls support targetless callbacks, callbacks
  borrowed for a call, retained callbacks with destroy notifications, and
  one-shot callbacks. GObject signal connections retain captured state
  until the native closure is destroyed. Source classes can declare and
  emit void signals, and handlers can receive supported parameters from
  both source signals and installed VAPI bindings.
- Supported public GObject properties are registered for native access,
  including construction properties and change notifications.
- Nullable numeric, boolean, enum, and supported struct values use owned
  boxes. Locals, fields, parameters, and returns support copying and ownership
  transfer in both profiles. Structs can contain owned boxes, delegates,
  strings, and class references. Native calls support owning delegates
  transferred through `ref` and `out`.
- The GObject profile can lower async functions and GObject methods to
  resumable functions with `.begin()` and `.end()` entry points. They can
  yield to supported GIO functions and resume through GLib idle or timeout
  callbacks. Thrown errors propagate through the finish entry point.
- `--pkg` resolves native `.pc` metadata and loads installed VAPIs with
  their `.deps` files. `--vapidir` adds a directory to the search path.
  Installed bindings supply the supported native declarations used by an
  application. Vala can call methods on imported interfaces, including
  `GLib.File.read`. Source implementations of `GLib.Initable` and overrides
  of imported class virtual methods install native vtable entries using
  offsets from the installed C headers. Built-in bindings also cover selected POSIX, GLib, GIO,
  GTK, and Gee operations and collections.
- `--profile=gobject` is the default. `--profile=posix` and its CFabric alias
  `libc` use a libc baseline and implicitly import `Posix`. Both profiles
  support their respective conditional symbols and explicit packages.

The [frontend guide](../../../docs/vala.md) documents the supported subset.
[gtkhello.vala](../../../examples/vala/gtkhello.vala) uses a user-defined
`Gtk.ApplicationWindow` subclass and compiles with the stock GTK 4 VAPI.

## Remaining work

| Area | Work needed for parity |
| --- | --- |
| Imported interfaces and virtual methods | Expand imported vfunc coverage to signatures that depend on pending native ABI features. Compare against `valac` across packages and hosted targets. |
| GObject properties and signals | Expand property registration to additional types and interface properties. Add signal return values, default handlers, detailed signal syntax, and additional parameter types. |
| Delegates and closures | Expand native callback signatures to aggregate values and support native entry points that receive stateful delegates as input parameters. Add the native ABI for direct delegate returns. Extend captures to owning arrays and cover native virtual implementations that receive stateful callbacks. |
| Errors and async | Register error domains with GType. Add virtual and abstract async methods, async entry points, additional suspension contexts and callback forms, and async signatures with aggregates or output parameters. |
| Ownership and nullable types | Implement weak references and boxed elements in arrays. Verify native layouts for managed struct fields and expand ownership coverage across array and collection elements. |
| Generics, arrays, and collections | Add generic classes, interfaces, and methods, type argument inference, and the public generic ABI. Support multidimensional arrays and owning reference elements. Expand GLib and Gee operations and element types. |
| Class members and contracts | Add Vala `class` fields and `class construct` blocks. Cover extern contracts and close remaining syntax, visibility, and diagnostic differences found by the upstream suite. |
| VAPI and native ABI coverage | Expand which installed declarations the frontend can lower. Complete `[CCode]` argument and length positions, generic arguments, callback targets, and ownership hooks. Handle native by-value aggregates, C constants, macros, and inline APIs exposed by bindings. Use GIR metadata where needed and complete attribute handling, including availability and D-Bus metadata. |
| Runtime profiles | Audit implicit packages, predefined symbols, and runtime calls against the reference profiles. Extend libc-only link checks across supported hosted targets. Vala's POSIX profile excludes error handling. |
| Native library interoperability | Verify public symbols, layouts, calling conventions, and GType registration when C and `valac` clients consume CFabric-built libraries. Emit public C headers, VAPIs, and GIR where applicable. |

## Implementation order

1. Keep the headless `GLib.Initable` and GTK class vfunc fixtures passing
   as native ABI coverage expands.
2. Expand native GObject property and signal signatures. Extend delegate
   lifetimes at native boundaries so callback targets and their owners stay valid.
3. Expand async signatures and suspension contexts. Extend ownership analysis,
   generic types, arrays, and iteration as their ABI requirements are exercised.
4. Extend the focused comparisons with the pinned upstream suite for each
   milestone. Track failures by profile and target ABI and broaden library
   interoperability in both directions.

## Conformance criteria

- Use the pinned upstream test suite and focused fixtures to compare program
  acceptance, rejection, and observable behavior with `valac`. Run applicable
  tests under both profiles and keep `make FRONTENDS=vala test-vala` passing.
- Keep compiling [gtkhello.vala](../../../examples/vala/gtkhello.vala) with
  the stock GTK 4 VAPI. Exercise implementation of a stock GIO interface and
  an imported virtual override through their native entry points. Cover a
  custom GTK subclass with an owned closure and an asynchronous GIO call
  that can report an error.
- Keep plain POSIX executables independent of GLib unless a GLib package is
  selected explicitly. The POSIX example links only to libSystem on macOS ARM64.
- Link CFabric-generated code with libraries built by C compilers and
  `valac`. Link C and `valac` clients against CFabric-generated libraries.
  Exercise structs, exported GTypes, virtual dispatch, signals, callbacks,
  arrays, ownership, errors, and async calls across the boundary.
- Track known gaps by release, profile, and target ABI. A compatibility
  claim requires evidence for each configuration it covers.

The Vala suite covers source inheritance and interfaces, virtual method
and property dispatch, casts, shared declarations across files, definite
assignment, and contracts. C fixtures exercise native layouts, interface
tables, `GValue` callbacks, and errors passed in both directions with
`GError **`. Stock package tests cover GTK 4 and calls that throw through
GLib and GIO bindings. The full upstream suite remains to be run.

## References

- [Vala Reference Manual](https://gnome.pages.gitlab.gnome.org/vala/manual/index.html)
- [Vala runtime profiles](https://docs.vala.dev/tutorials/main/04-00-advanced-features/04-15-profiles.html)
- [Vala asynchronous methods](https://docs.vala.dev/tutorials/main/04-00-advanced-features/04-08-asynchronous-methods.html)
- [GNOME Vala 0.56 release archives](https://download.gnome.org/sources/vala/0.56/)
