int forward (int initial, ...) {
    va_list args = va_list ();
    return VariadicDemo.add_args (initial, args);
}

int main () {
    if (forward (2, 40) != 42 || VariadicDemo.add (30, 12) != 42) return 1;
    if (VariadicDemo.sum (3, 10, 29) != 42) return 2;
    if (VariadicDemo.format_number ("%d", 42) != 42) return 3;
    print ("exported variadic: 42\n");
    return 0;
}
