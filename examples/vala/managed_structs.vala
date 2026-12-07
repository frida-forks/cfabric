delegate int Transform (int number);

struct Settings {
    public Transform transform;
    public int? value;
}

void setup (out Settings settings) {
    var initial = Settings ();
    int multiplier = 2;
    initial.transform = number => number * multiplier;
    initial.value = 20;
    settings = initial;
}

void bump (ref int? value) {
    value = (value ?? 0) + 1;
}

void main () {
    Settings original;
    setup (out original);
    var copy = original;
    bump (ref copy.value);
    print ("%d %d\n", original.transform (original.value), copy.transform (copy.value));
}
