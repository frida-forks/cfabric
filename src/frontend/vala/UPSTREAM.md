# Vala upstream compiler findings

## GIR marks required delegate addresses as optional

Reproduced with `valac 0.56.19` on macOS ARM64. Save as `ref-gir.vala`.

```vala
namespace RefDemo {
    public delegate int Transform (int number);

    public void clear (ref Transform? callback) {
        callback = null;
    }

    public unowned Transform? peek () {
        return null;
    }
}
```

Save the C caller as `driver.c`.

```c
#include "ref-demo.h"

int main(int argc, char **argv) {
    (void)argv;
    if (argc > 1) {
        gpointer target = NULL;
        GDestroyNotify destroy = NULL;
        ref_demo_clear(NULL, &target, &destroy);
    } else {
        ref_demo_peek(NULL);
    }
    return 0;
}
```

```sh
valac -C --library=ref-demo --gir RefDemo-1.0.gir -H ref-demo.h ref-gir.vala
cc driver.c ref-gir.c $(pkg-config --cflags --libs gobject-2.0) -o driver
./driver
./driver ref
```

`RefDemo-1.0.gir` marks the `callback` and `callback_target` parameters
with `direction="inout"` and `optional="1"`. The annotation allows the
caller to pass a null address. The generated `ref_demo_clear` writes
through `callback` unconditionally. The same issue affects the
`result_target` output for the borrowed delegate returned by
`ref_demo_peek`. Both calls segfault. The GIR for `clear` should require
the addresses, and `peek` should check the optional result target before
writing to it. [GObject Introspection annotations](https://gi.readthedocs.io/en/latest/annotations/giannotations.html#type-signature)

## Overrides lose inherited delegate result positions

Reproduced with `valac 0.56.19` on macOS ARM64. Save as
`delegate-override.vala`.

```vala
delegate int Transform (int number);

class BaseCounter : Object {
    [CCode (delegate_target_pos = 0.1, destroy_notify_pos = 1.5)]
    public virtual Transform? make (int offset) {
        return (number) => number + offset;
    }
}

class ChildCounter : BaseCounter {
    public override Transform? make (int offset) {
        return (number) => number + 2 * offset;
    }
}

int main () {
    BaseCounter counter = new ChildCounter ();
    Transform? transform = counter.make (1);
    return transform == null || transform (40) != 42 ? 1 : 0;
}
```

```sh
valac -C delegate-override.vala
valac -o delegate-override delegate-override.vala
./delegate-override
```

In the generated C, the GObject slot takes `self, result_target, offset,
result_target_destroy_notify`. The override takes `self, offset,
result_target, result_target_destroy_notify`. Its class initializer casts
the override to the slot's function pointer type. A call through the slot
passes an integer where the override expects a writable pointer. Repeating
the `CCode` positions on the override works around the mismatch. The
unmodified program segfaults on macOS ARM64.

## Overrides lose inherited array result length positions

Reproduced with `valac 0.56.19` on macOS ARM64. Save as `array-override.vala`.

```vala
class BaseArray : Object {
    [CCode (array_length_pos = 0.1, array_length_type = "gsize")]
    public virtual int[] numbers (int number) { return {number, 2}; }
}

class ChildArray : BaseArray {
    public override int[] numbers (int number) { return {number, 2}; }
}

int main () {
    BaseArray values = new ChildArray ();
    int[] numbers = values.numbers (40);
    return numbers.length == 2 && numbers[0] + numbers[1] == 42 ? 0 : 1;
}
```

```sh
valac -C array-override.vala
valac -o array-override array-override.vala
./array-override
```

The base slot takes `self, result_length, number`, while the generated
override takes `self, number, result_length`. The C initializer casts
the incompatible override to the slot type. Dispatch through the slot
passes an integer where the override expects a writable pointer. Repeating
the `CCode` position on the override fixes the call.

## Counted native arrays can be returned with a missing terminator

Reproduced with `valac 0.56.19` on macOS ARM64 using
[`native_virtual_arrays.vala`](../../../examples/vala/native_virtual_arrays.vala).
In a temporary copy, replace `NativeArrays.counted_labels (true)` in
the `VALAC_WORKAROUND` branch with `NativeArrays.counted_labels (false)`.
Compile the copy and
[`native_virtual_arrays.c`](../../../examples/c/vala/native_virtual_arrays.c)
together with `valac -D VALAC_WORKAROUND --pkg native-virtual-array-demo
--vapidir examples/vala -X -Iexamples/c/vala`.

The C function returns a counted array of two strings followed by a
non-null marker. The Vala method declares a null-terminated return but
passes the counted buffer through unchanged. The C check sees the
marker at the terminator position and the program exits with status
`3`. CFabric writes the terminator after the second string.

## Generic virtual overrides can read the wrong stack argument

Recovered from the parity test added in `44cd7a8` and reproduced with
`valac 0.56.19` on macOS ARM64. Save as `generic-override.vala`.

```vala
abstract class ValueBox<T> : Object {
    public abstract T choose (int a, int b, int c, int d, int e, int f, int g,
                              T value, int addend);
}

class NumberBox : ValueBox<int> {
    public override int choose (int a, int b, int c, int d, int e, int f, int g,
                                int value, int addend) {
        return value + addend;
    }
}

int main () {
    ValueBox<int> box = new NumberBox ();
    int answer = box.choose (1, 2, 3, 4, 5, 6, 7, 40, 2);
    print ("%d\n", answer);
    return answer == 42 ? 0 : 1;
}
```

```sh
valac -C generic-override.vala
valac -o generic-override generic-override.vala
./generic-override
```

The program prints `40` and exits with status `1`. The expected result is
`42`, which CFabric produces. The generated GObject slot takes
`gconstpointer value` and returns `gpointer`. The override takes
`gint value` and returns `gint`. The class initializer casts the override
to the slot's function pointer type. On Darwin ARM64, the receiver and the
first seven integers occupy the argument registers. The caller passes
`value` as an eight-byte pointer on the stack, so the callee reads
`addend` four bytes before its actual location. An ABI adapter can
convert the erased argument and result without changing the slot type.

## `va_list.arg<T>()` emits invalid C for types subject to argument promotion

Reproduced with `valac 0.56.19` and Apple Clang on macOS ARM64. This entry
tracks the local reproduction.

Save as `promoted.vala`.

```vala
int read_arguments (int initial, ...) {
    va_list args = va_list ();
    float fraction = args.arg<float> ();
    int8 small = args.arg<int8> ();
    return initial + (int) fraction + small;
}

int main () {
    int value = read_arguments (39, 2.5f, (int8) 1);
    print ("%d\n", value);
    return value == 42 ? 0 : 1;
}
```

```sh
valac --profile=posix -C promoted.vala
cc -Werror=varargs promoted.c -o promoted
```

`valac` accepts the source and generates `va_arg (args, float)` and
`va_arg (args, int8_t)`. The C caller promotes those arguments to
`double` and `int`. Clang diagnoses both reads as undefined behavior
because the requested types differ from the actual argument types.

The compiler should either read the promoted types and convert each
result to the requested Vala type, or diagnose the use of promotable types
during Vala compilation. CFabric reads the promoted types and this program
prints `42`.

## Receiver-only variadic struct methods pass `*self` to `va_start`

Reproduced with `valac 0.56.19` and Apple Clang on macOS ARM64.
Save as `variadic-struct.vala`.

```vala
struct Counter {
    public int base_value;

    public int add (...) {
        va_list args = va_list ();
        return base_value + args.arg<int> ();
    }
}

int main () {
    Counter counter = { 39 };
    return counter.add (3) == 42 ? 0 : 1;
}
```

```sh
valac --profile=posix -C variadic-struct.vala
cc -Werror=varargs variadic-struct.c -o variadic-struct
```

The generated C signature is `counter_add (Counter* self, ...)`.
The generated `va_start (args, *self)` dereferences `self`.
Clang diagnoses this because the second argument must identify the last
named parameter. The generated call should use `va_start (args, self)`.

## Throwing array initializers can run a later element first

Recovered from the cases added in `2319b51` and reproduced with
`valac 0.56.19` on macOS ARM64. Save as `initializer-order.vala`.

```vala
errordomain ErrorCase { FAILED }

int first () {
    print ("first\n");
    return 1;
}

int second (bool fail) throws ErrorCase {
    print ("second\n");
    if (fail) throw new ErrorCase.FAILED ("failed");
    return 2;
}

int main (string[] args) {
    try {
        int[] values = { first (), second (args.length > 1) };
        print ("%d %d\n", values[0], values[1]);
    } catch (ErrorCase error) {
        print ("caught\n");
    }
    return 0;
}
```

```sh
valac -o initializer-order initializer-order.vala
./initializer-order
./initializer-order fail
valac -C initializer-order.vala
```

The successful run prints `second`, then `first`, then `1 2`. The
failing run prints `second` and `caught`. The generated C evaluates the
second element and checks its error before evaluating the first element.
Evaluating the initializer in source order calls `first()` in both runs.
CFabric prints `first` before `second` in both runs.

## A subclass mutates its parent’s owning array class field

Recovered from the cases added in `7b7f450` and reproduced with
`valac 0.56.19` on macOS ARM64. Save as `class-fields.vala`.

```vala
class ParentCounter : Object {
    protected class int[] values = { 10 };
    protected class int scalar = 10;

    public void show () {
        print ("%d %d\n", values[0], scalar);
    }
}

class ChildCounter : ParentCounter {
    class construct {
        values[0] = 100;
        scalar = 100;
    }
}

int main () {
    var parent = new ParentCounter ();
    parent.show ();
    var child = new ChildCounter ();
    child.show ();
    parent.show ();
    return 0;
}
```

```sh
valac -o class-fields class-fields.vala
./class-fields
valac -C class-fields.vala
```

The program prints `10 10`, `100 100`, and `100 10`. The generated
subclass initializer writes through the inherited array pointer. The
parent’s scalar stays at `10` while its array element changes to `100`.
The reference manual describes inherited class members as copies and
the binding guide describes arrays as singly owned. The expected last
line is `10 10`, which CFabric produces.
[Vala Reference Manual](https://gnome.pages.gitlab.gnome.org/vala/manual/classes.html#types-of-class-members)
[Vala binding guide](https://docs.vala.dev/developer-guides/bindings/writing-a-vapi-manually/03-00-using-auto-memory-management/03-04-binding-to-c-heap-handnlers.html)

## Compatibility observation for `out` arrays on error

Recovered from the cases added in `b152877` and reproduced with
`valac 0.56.19` on macOS ARM64. The documented behavior of `out`
parameters does not specify whether a failed call preserves the
caller’s previous value. Save as `out-on-error.vala`.

```vala
errordomain ErrorCase { FAILED }

void fail (out int[] values) throws ErrorCase {
    values = { 7 };
    throw new ErrorCase.FAILED ("failed");
}

int main () {
    int[] values = { 42 };
    try {
        fail (out values);
    } catch (ErrorCase error) {
        print ("%d\n", values.length);
    }
    return 0;
}
```

```sh
valac -o out-on-error out-on-error.vala
./out-on-error
valac -C out-on-error.vala
```

`valac` prints `0`. The generated caller frees the original array
and copies the empty output before checking `GError`. CFabric checks the
error before copying outputs, so it leaves the original array in place
and prints `1`. [Vala parameter directions](https://docs.vala.dev/tutorials/main/04-00-advanced-features/04-03-parameter-directions.html)
