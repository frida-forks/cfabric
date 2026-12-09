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

[CCode (cname = "demo_variadic_vala_packed")]
public int from_packed_stack (int a, int b, int c, int d, int e, int f, int g, int h,
                              double p, double q, double r, double s, double t, double u, double v, double w,
                              int8 marker, uint16 count, float fraction, int first, int middle, int last, ...) {
    if (a + b + c + d + e + f + g + h != 36 || p + q + r + s + t + u + v + w != 36.0 ||
        marker != -3 || count != 500 || fraction != 2.5f || first != 11 || middle != 12 || last != 13)
        return -1;
    va_list args = va_list ();
    int number = args.arg<int> ();
    double adjustment = args.arg<double> ();
    return number + (int) adjustment;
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
    if (from_packed_stack (1, 2, 3, 4, 5, 6, 7, 8, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0,
                           (int8) (-3), (uint16) 500, 2.5f, 11, 12, 13, 39, 3.0) != 42) return 5;
    if (NativeVariadic.read_packed (1, 2, 3, 4, 5, 6, 7, 8, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0,
                                   (int8) (-3), (uint16) 500, 2.5f, 11, 12, 13, 39, 3.0) != 42) return 6;
    print ("native variadic: %d\n", value);
    return 0;
}
