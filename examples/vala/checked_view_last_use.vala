unowned int[] prefix (int[] owner) {
    return owner[:1];
}

int first (int[] view) {
    return view[0];
}

void update (int[] owner) {
    owner[0] = 7;
}

int branch (bool read) {
    int[] owner = new int[1];
    owner[0] = 42;
    unowned int[] view = prefix (owner);
    unowned int[] alias = view;
    if (read) return first (alias);
    update (owner);
    return owner[0];
}

int loop (int count) {
    int[] owner = new int[1];
    owner[0] = 2;
    int total = 0;
    while (count > 0) {
        unowned int[] view = owner[:];
        total = total + first (view);
        owner = new int[1];
        owner[0] = 3;
        count = count - 1;
    }
    return total;
}

int main () {
    int[] owner = new int[1];
    owner[0] = 42;
    unowned int[] view = owner[:];
    owner += first (view);
    if (owner[1] == 42 && branch (true) == 42 && branch (false) == 7 && loop (2) == 5)
        return 0;
    return 1;
}
