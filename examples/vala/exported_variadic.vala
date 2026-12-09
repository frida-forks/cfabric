namespace VariadicDemo {
    public int add_args (int initial, va_list args) {
        return initial + args.arg<int> ();
    }

    public int add (int initial, ...) {
        va_list args = va_list ();
        va_list copy = va_list.copy (args);
        args.arg<int> ();
        if (args.arg<void*> () != null) return -1;
        return add_args (initial, copy);
    }

    [CCode (sentinel = "-1")]
    public int sum (int initial, ...) {
        va_list args = va_list ();
        for (int item = args.arg<int> (); item != -1; item = args.arg<int> ())
            initial += item;
        return initial;
    }

    [PrintfFormat]
    public int format_number (string format, ...) {
        va_list args = va_list ();
        return format == "%d" ? args.arg<int> () : -1;
    }
}
