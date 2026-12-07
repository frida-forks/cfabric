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
- Delegates support named functions, lambdas, mutable scalar captures, and
  targetless C callbacks. The built-in GTK bindings also support a limited
  set of signal connections.
- `--pkg` resolves native `.pc` metadata and finds installed VAPIs with
  their `.deps` files. `--vapidir` adds a directory to the search path.
  Built-in bindings call Posix, GLib, GIO, GTK, and Gee
  directly for supported operations, including selected GLib and Gee
  collections.
- `--profile=gobject` is the default. `--profile=posix` and its CFabric alias
  `libc` use a libc baseline and implicitly import `Posix`. Both profiles
  support their respective conditional symbols and explicit packages.

The [frontend guide](../../../docs/vala.md) documents the supported subset.
[gtkhello.vala](../../../examples/vala/gtkhello.vala) uses a user-defined
`Gtk.ApplicationWindow` subclass and compiles with the stock GTK 4 VAPI.

## Remaining work

| Area | Work needed for parity |
| --- | --- |
| Source and semantic analysis | Compare the implemented multi-file resolution, definite assignment, visibility, and contracts against the full upstream suite. Close the remaining syntax and diagnostic differences for the reference release. |
| Ownership and nullable types | Implement weak references and nullable value boxing. Apply copy, move, borrow, and cleanup rules consistently across locals, fields, array elements, parameters, returns, closures, and early exits. |
| Additional class and interface declarations | Add per-type class storage, class construction blocks, and VAPI-imported virtual and interface declarations. Verify exported class and interface symbols against the upstream ABI. |
| GObject properties and signals | Register user-defined managed and construct-only properties with GObject, including notifications. Add signal declaration, emission, and marshalling. Support signal handlers with parameters and use the same delegate lifetime machinery as other callbacks. |
| Delegates and closures | Add bound methods and captures of objects and aggregates. Implement the native function, user-data, and destroy-notification convention for delegates that carry targets. Preserve targetless C function pointers and escaping mutable captures. |
| Errors and async | Extend error conformance against the upstream suite and expand stock bindings as their other ABI features become available. Add error-domain GType registration. Lower `async` and `yield` to resumable functions with `.begin()` and `.end()` entry points and GIO callback support. |
| Generics, arrays, and collections | Add generic classes, interfaces, and methods, type argument inference, and the public generic ABI. Support multidimensional arrays, owning reference elements, and the general `foreach` iterator protocol. Expand GLib and Gee operations and element types through their native bindings. |
| VAPI and native ABI | Consume GIR metadata and complete attribute semantics, including `[CCode]` argument positions, array lengths, generic arguments, callback targets, and ownership hooks. Support native aggregate arguments and returns plus C constants, macros, and inline APIs exposed by bindings. Cover upstream attributes such as `[Version]`, `[Signal]`, and `[DBus]`. |
| Runtime profiles | Match the language features, implicit packages, predefined symbols, and runtime calls for each profile. Verify that plain POSIX executables run with a libc baseline and that explicitly selected packages supply their own dependencies. |
| Native library exports | Match public symbols, layouts, calling conventions, and GType registration so C and `valac` clients can consume CFabric-built libraries. Emit public C headers, VAPIs, and GIR where applicable. These exports are part of library and toolchain parity. |

## Implementation order

1. Extend the focused differential checks to the upstream test suite.
   Record expected failures by feature and profile.
2. Extend type and ownership analysis, array semantics, and native ABI
   lowering. Build on that foundation for stock VAPI loading and callback
   lifetimes.
3. Build on the native class and interface layouts to add managed properties,
   signals, and virtual overrides declared in stock bindings.
4. Add async lowering using the same error propagation, ownership, and callback rules. Complete generic types and collection
   iteration against the resulting type system.
5. Add native library exports and verify interoperability in both directions.
   Close the remaining language and profile gaps with the conformance suite.

## Conformance criteria

- Use the pinned upstream test suite and focused fixtures to compare program
  acceptance, rejection, and observable behavior with `valac`. Run applicable
  tests under both profiles and keep `make FRONTENDS=vala test-vala` passing.
- Compile [gtkhello.vala](../../../examples/vala/gtkhello.vala) with the stock
  GTK bindings. Exercise an application with a custom GTK subclass, an
  owned closure, and an asynchronous GIO call that can report an error.
- Compile a POSIX application with no explicitly requested GLib packages
  and verify that the resulting executable has no GLib dependency.
- Link CFabric-generated code with libraries built by C compilers and
  `valac`. Link C and `valac` clients against CFabric-generated libraries.
  Exercise structs, exported GTypes, virtual dispatch, signals, callbacks,
  arrays, ownership, errors, and async calls across the boundary.
- Track known gaps by release, profile, and target ABI. A compatibility
  claim requires evidence for each configuration it covers.

The CFabric Vala suite covers inheritance, virtual method and property
dispatch, interface prerequisites, casts, and class lifetimes in both
profiles. C fixtures exercise native instance layouts, interface tables, and
`GValue` callbacks. The original audit confirmed additional gaps in errors,
async, multidimensional arrays, generic inference, object captures, nullable
scalars, and shared declarations across files. The focused source-semantics
tests now cover shared declarations, delayed assignments, member and signature
visibility, and constructor and dispatch contracts.

## References

- [Vala Reference Manual](https://gnome.pages.gitlab.gnome.org/vala/manual/index.html)
- [Vala runtime profiles](https://docs.vala.dev/tutorials/main/04-00-advanced-features/04-15-profiles.html)
- [Vala asynchronous methods](https://docs.vala.dev/tutorials/main/04-00-advanced-features/04-08-asynchronous-methods.html)
- [GNOME Vala 0.56 release archives](https://download.gnome.org/sources/vala/0.56/)
