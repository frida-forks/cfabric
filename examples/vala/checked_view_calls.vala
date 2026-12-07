void set_first (int[] values) {
    values[0] = 42;
}

void update (int[] values) {
    set_first (values);
}

int first (int[] values) {
    return values[0];
}

int main () {
    int size = 2;
    int[] owner = new int[size];
    owner[0] = 19;
    int original = 0;
    {
        unowned int[] view = owner[:];
        original = first (view);
    }
    update (owner);
    if (original == 19 && first (owner) == 42) return 0;
    return 1;
}
