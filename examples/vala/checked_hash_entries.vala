int main () {
    GLib.HashTable<string,string> table = new GLib.HashTable<string,string> (GLib.str_hash, GLib.str_equal);
    GLib.HashTable<string,string> alias = table;
    alias.insert ("key", "before");
    unowned string? entry = table.lookup ("key");
    unowned string? copy = entry;
    if (copy != "before") return 1;
    alias.replace ("key", "after");
    unowned string? updated = alias.get ("key");
    if (updated != "after") return 2;
    table.remove ("key");
    unowned string? missing = table.lookup ("key");
    if (missing != null) return 3;
    return 0;
}
