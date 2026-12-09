int main () {
    NativeRecords.Record original = NativeRecords.make (20, 2.0);
    try {
        NativeRecords.transform (original, -1);
        return 1;
    } catch (GLib.Error error) {
        if (error.message != "negative increment") return 2;
    }
    try {
        NativeRecords.Record transformed = NativeRecords.transform (original, 2);
        if (original.number != 20 || original.label != "before") return 3;
        if (transformed.number != 42 || transformed.label != "after") return 4;
        print ("native record values: %d %s\n", transformed.number, transformed.label);
    } catch (GLib.Error error) {
        return 5;
    }
    return 0;
}
