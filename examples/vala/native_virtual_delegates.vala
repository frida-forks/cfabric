class ValaCallbackSource : NativeVirtual.CallbackSource, NativeVirtual.CallbackFactory {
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
    print ("native virtual delegates: 42\n");
    return 0;
}
