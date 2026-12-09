[CCode (cname = "demo_variadic_sum")]
public int sum (int base_value, double adjustment, ...) {
    va_list args = va_list ();
    int number = args.arg ();
    va_list copy = va_list.copy (args);
    if (NativeVariadic.read_tail (copy) != 4) return -1;
    double fraction = args.arg<double> ();
    unowned string? word = args.arg<string?> ();
    if (word != "ok" || args.arg<string?> () != null) return -2;
    return base_value + number + (int) (adjustment + fraction);
}

[CCode (cname = "demo_variadic_stack")]
public int from_stack (int64 a, int64 b, int64 c, int64 d, int64 e,
                       int64 f, int64 g, int64 h, int64 i, ...) {
    va_list args = va_list ();
    int64 value = args.arg<int64> ();
    return (int) (a + b + c + d + e + f + g + h + i + value);
}

[PrintfFormat]
int formatted (string format, ...) {
    va_list args = va_list ();
    return NativeVariadic.format_integer (format, args);
}

struct VariadicCounter {
    public int base_value;

    public int add (...) {
        va_list args = va_list ();
        return base_value + args.arg<int> ();
    }
}

int main () {
    int value = sum (20, 1.5, 18, 2.5f, "ok");
    if (value != 42 || NativeVariadic.call_vala () != 42) return 1;
    if (from_stack (1, 2, 3, 4, 5, 6, 7, 8, 9, (int64) 6) != 51) return 2;
    if (formatted ("%d", 42) != 42) return 3;
    VariadicCounter counter = { 39 };
    if (counter.add (3) != 42) return 4;
    print ("native variadic: %d\n", value);
    return 0;
}
