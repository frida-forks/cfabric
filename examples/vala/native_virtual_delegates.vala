class PeekState : Object {
    public static int released;
    public int offset;

    public PeekState (int offset) { this.offset = offset; }
    ~PeekState () { released++; }

    public int apply (int number, double scale) {
        return (int) (number * scale) + offset;
    }
}

class ValaCallbackSource : NativeVirtual.CallbackSource, NativeVirtual.CallbackFactory {
    private NativeVirtual.Transform? saved;
    public bool forward_native;
    public bool use_static;

#if VALAC_WORKAROUND
    // valac 0.56.19 omits these positions from the generated override signature.
    [CCode (delegate_target_pos = 0.1, destroy_notify_pos = 1.5)]
#endif
    public override NativeVirtual.Transform? make (int offset) throws GLib.Error {
        if (offset < 0) return base.make (offset);
        NativeVirtual.Transform? parent = base.make (offset);
        return (number, scale) => parent == null ? -1 : parent (number, scale) - 1;
    }

    public virtual NativeVirtual.Transform? build (int offset) {
        return (number, scale) => (int) (number * scale) + offset;
    }

    public void save_capture (int offset) {
        var state = new PeekState (offset);
        saved = (number, scale) => state.apply (number, scale);
    }

    public void save_bound_method (int offset) {
        var state = new PeekState (offset);
        saved = state.apply;
    }

    public void save_native () throws GLib.Error {
        saved = base.make (2);
    }

    public void clear () { saved = null; }

    private static int static_transform (int number, double scale) {
        return (int) (number * scale) + 6;
    }

    public override unowned NativeVirtual.Transform? peek () {
        if (forward_native) return base.peek ();
        if (use_static) return static_transform;
        return saved;
    }

    public unowned NativeVirtual.Transform? view () { return saved; }
}

class DerivedCallbackSource : ValaCallbackSource {
    public override NativeVirtual.Transform? build (int offset) {
        return (number, scale) => (int) (number * scale) + offset + 1;
    }
}

int main () {
    var plain = new NativeVirtual.CallbackSource ();
    unowned NativeVirtual.Transform? borrowed = plain.peek ();
    if (borrowed == null || borrowed (20, 2.0) != 42) return 1;
    var derived = new DerivedCallbackSource ();
    if (NativeVirtual.call_source (derived, 1) != 42 || NativeVirtual.released () != 1) return 2;
    if (NativeVirtual.call_source (derived, -1) != -1) return 3;
    if (NativeVirtual.call_source (derived, -2) != -2 || NativeVirtual.released () != 1) return 4;
    try {
        NativeVirtual.Transform? owned = derived.make (1);
        if (owned == null || owned (20, 2.0) != 42) return 5;
    } catch (GLib.Error error) {
        return 6;
    }
    if (NativeVirtual.released () != 2 || NativeVirtual.call_factory (derived, 1) != 42) return 7;
    NativeVirtual.CallbackFactory factory = derived;
    NativeVirtual.Transform? via_interface = factory.build (1);
    if (via_interface == null || via_interface (20, 2.0) != 42) return 8;

    if (NativeVirtual.call_peek (derived) != -1) return 9;
    derived.save_capture (2);
    for (int i = 0; i < 10; i++) {
        if (NativeVirtual.call_peek (derived) != 42 || NativeVirtual.call_view (factory) != 42)
            return 10;
    }
    unowned NativeVirtual.Transform? capture = derived.peek ();
    unowned NativeVirtual.Transform? via_view = factory.view ();
    if (capture == null || capture (20, 2.0) != 42 || via_view == null || via_view (20, 2.0) != 42)
        return 11;
    derived.save_bound_method (3);
    if (PeekState.released != 1 || NativeVirtual.call_peek (derived) != 43) return 12;

    derived.forward_native = true;
    if (NativeVirtual.call_peek (derived) != 42) return 13;
    derived.forward_native = false;
    derived.use_static = true;
    if (NativeVirtual.call_peek (derived) != 46) return 14;
    derived.use_static = false;
    try {
        derived.save_native ();
    } catch (GLib.Error error) {
        return 15;
    }
    if (PeekState.released != 2 || NativeVirtual.call_peek (derived) != 44) return 16;
    derived.clear ();
    if (NativeVirtual.released () != 3 || NativeVirtual.call_peek (derived) != -1) return 17;

    print ("native virtual delegates: 42\n");
    return 0;
}
