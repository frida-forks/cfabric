[CCode (cname = "NativeTransform", instance_pos = 1.5)]
delegate int Transform (int number, double scale);

[CCode (cheader_filename = "native_delegate_results.h")]
extern Transform? make_transform (int offset);
[CCode (cheader_filename = "native_delegate_results.h",
        delegate_target_pos = 0.1, destroy_notify_pos = 1.5)]
extern Transform? make_positioned_transform (int first, int second);
[CCode (cheader_filename = "native_delegate_results.h")]
extern Transform? return_transform (owned Transform? transform);
[CCode (cheader_filename = "native_delegate_results.h")]
extern int released_transforms ();
[CCode (cheader_filename = "native_delegate_results.h")]
extern void install_borrowed_transform (int offset);
[CCode (cheader_filename = "native_delegate_results.h", delegate_target_pos = 0.1)]
extern unowned Transform? borrow_transform (int first, int second);
[CCode (cheader_filename = "native_delegate_results.h")]
extern void release_borrowed_transform ();

struct TransformView {
    public unowned Transform? transform;
}

unowned Transform? view_transform () {
    unowned Transform? transform = borrow_transform (1, 2);
    return transform;
}

int invoke_view (unowned Transform? transform) {
    return transform == null ? -1 : transform (20, 2.0);
}

Transform capture_view () {
    unowned Transform? transform = view_transform ();
    return (number, scale) => transform == null ? -1 : transform (number, scale);
}

int main () {
    if (make_transform (-1) != null) return 1;
    Transform? first = make_transform (2);
    if (first == null || first (20, 2.0) != 42 || released_transforms () != 0) return 2;
    Transform? moved = (owned) first;
    if (first != null || moved (20, 2.0) != 42) return 3;
    moved = null;
    if (released_transforms () != 1) return 4;

    {
        Transform? positioned = make_positioned_transform (1, 1);
        if (positioned == null || positioned (20, 2.0) != 42) return 5;
    }
    if (released_transforms () != 2) return 6;

    int captured = 2;
    Transform? round_trip = return_transform ((number, scale) => (int)(number * scale) + captured);
    if (round_trip == null || round_trip (20, 2.0) != 42) return 7;
    if (return_transform (null) != null) return 8;

    if (view_transform () != null) return 9;
    install_borrowed_transform (2);
    {
        unowned Transform? saved = null;
        {
            unowned Transform? local = view_transform ();
            saved = local;
        }
        var view = TransformView ();
        view.transform = saved;
        saved = null;
        if (invoke_view (view.transform) != 42 || invoke_view (view_transform ()) != 42) return 10;
        Transform? copy = view.transform;
        view.transform = null;
        if (copy == null || copy (20, 2.0) != 42 || released_transforms () != 2) return 11;
        Transform captured_view = capture_view ();
        if (captured_view (20, 2.0) != 42) return 12;
    }
    if (released_transforms () != 2) return 13;
    {
        unowned Transform? last_view = view_transform ();
        if (invoke_view (last_view) != 42) return 14;
        release_borrowed_transform ();
    }
    if (released_transforms () != 3 || view_transform () != null) return 15;

    print ("native delegate results: 42\n");
    return 0;
}
