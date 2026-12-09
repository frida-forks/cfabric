# Vala upstream compiler findings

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
