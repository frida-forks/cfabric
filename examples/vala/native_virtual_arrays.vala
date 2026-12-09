class ValaArraySource : NativeArrays.Source, NativeArrays.Factory {
    private uint8[] bytes = {20, 22};
    private string[] borrowed_names = {"derived"};

#if VALAC_WORKAROUND
    // valac 0.56.19 omits these positions from the generated override signature.
    [CCode (array_length_pos = 0.1, array_length_type = "gsize")]
    public override int[] samples (int first,
        [CCode (array_length_pos = 1.5, array_length_type = "gsize")] int[] more) throws GLib.Error {
#else
    public override int[] samples (int first, int[] more) throws GLib.Error {
#endif
        int[] values = base.samples (first, more);
        values[0]++;
        return (owned) values;
    }

    public override int[,] matrix (int offset) {
        return {{offset, 1}, {2, offset + 2}};
    }

    public override unowned string[] names () { return borrowed_names; }

    [CCode (array_length_type = "guint")]
    public unowned uint8[] preview () { return bytes; }

    [CCode (array_length = false, array_null_terminated = true)]
    public string[] labels ([CCode (array_length = true)] string[] requested) {
        if (requested.length != 1 || requested[0] != "twenty") return {"", ""};
#if VALAC_WORKAROUND
        // valac forwards a counted native buffer without adding the terminator.
        return NativeArrays.counted_labels (true);
#else
        return NativeArrays.counted_labels (false);
#endif
    }
}

class DerivedArraySource : ValaArraySource {}

int main () {
    var plain = new NativeArrays.Source ();
    unowned string[] names = plain.names ();
    if (names.length != 1 || names[0] != "base") return 1;
    if (NativeArrays.call_samples (plain, 20, true) != 41) return 2;

    var array = new DerivedArraySource ();
    if (NativeArrays.call_samples (array, 20, true) != 42 ||
        NativeArrays.call_samples (array, -1, true) != -2 ||
        NativeArrays.call_matrix (array) != 42 ||
        NativeArrays.call_factory (array) != 42) return 3;
#if !VALAC_WORKAROUND
    if (NativeArrays.call_samples (array, 20, false) != 42) return 4;
#endif

    try {
        int[] values = array.samples (20, {21});
        if (values.length != 2 || values[0] != 21 || values[1] != 21) return 5;
    } catch (GLib.Error error) {
        return 6;
    }
    int[,] grid = array.matrix (20);
    if (grid.length[0] != 2 || grid.length[1] != 2 || grid[1, 1] != 22) return 7;
    unowned string[] derived_names = array.names ();
    if (derived_names.length != 1 || derived_names[0] != "derived") return 9;
    NativeArrays.Factory factory = array;
    unowned uint8[] preview = factory.preview ();
    string[] labels = factory.labels ({"twenty"});
    if (preview.length != 2 || preview[0] + preview[1] != 42 ||
        labels.length != 2 || labels[1] != "twenty-two") return 8;

    print ("native virtual arrays: 42\n");
    return 0;
}
