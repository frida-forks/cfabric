namespace DelegateDemo {
    [CCode (instance_pos = 1.5)]
    public delegate int Transform (int number, double scale);
    [CCode (has_target = false)]
    public delegate int Plain (int number);

    public errordomain Error { BAD_OFFSET }
    private Transform? saved;

    public Transform make (int offset) throws Error {
        if (offset < 0) throw new Error.BAD_OFFSET ("negative offset");
        return (number, scale) => (int)(number * scale) + offset;
    }

    public int call (Transform callback, int number) {
        return callback (number, 2.0);
    }

    public void save (owned Transform? callback) {
        saved = (owned) callback;
    }

    public int call_saved (int number) {
        return saved == null ? -1 : saved (number, 2.0);
    }

    public unowned Transform? view_saved (bool fail) throws Error {
        if (fail) throw new Error.BAD_OFFSET ("saved delegate unavailable");
        return saved;
    }

    public void make_out (out Transform? callback, int offset) throws Error {
        callback = (number, scale) => (int)(number * scale) + offset;
        if (offset < 0) throw new Error.BAD_OFFSET ("callback output failed");
    }

    public void replace (ref Transform? callback, int offset) throws Error {
        if (offset == 0) return;
        callback = (number, scale) => (int)(number * scale) + offset;
        if (offset < 0) throw new Error.BAD_OFFSET ("replacement failed");
    }

    public int replace_alias (ref Transform? first, ref Transform? second, int offset) {
        first = (number, scale) => (int)(number * scale) + offset;
        return second == null ? -1 : second (20, 2.0);
    }

    public int borrow_saved (out unowned Transform? view, ref unowned Transform? previous) {
        int result = previous == null ? -1 : previous (20, 2.0);
        previous = saved;
        view = saved;
        return result;
    }

    public void clear () {
        saved = null;
    }

    public int call_plain (Plain callback) {
        return callback (42);
    }
}
