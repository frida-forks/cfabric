unowned int[] lookup_entry (int[] entries, int key) {
    return entries[key:key + 1];
}

void replace_entry (int[] entries, int key, int value) {
    entries[key] = value;
}

void remove_entry (int[] entries, int key) {
    replace_entry (entries, key, 0);
}

int main () {
    int[] entries = new int[2];
    replace_entry (entries, 1, 42);
    int value = 0;
    {
        unowned int[] entry = lookup_entry (entries, 1);
        value = entry[0];
    }
    remove_entry (entries, 1);
    if (value == 42 && entries[1] == 0) return 0;
    return 1;
}
