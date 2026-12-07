unowned int[] prefix (int[] values, int count) {
    return values[:count];
}

int main () {
    int[] owner = new int[2];
    owner[0] = 42;
    int value = 0;
    {
        unowned int[] view = prefix (owner, 1);
        value = view[0];
    }
    owner += 7;
    if (value == 42 && owner[2] == 7) return 0;
    return 1;
}
