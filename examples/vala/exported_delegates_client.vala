int double_it (int number) {
    return number * 2;
}

int main () {
    try {
        DelegateDemo.make (-1);
        return 1;
    } catch (DelegateDemo.Error.BAD_OFFSET error) {
        if (error.message != "negative offset") return 2;
    } catch (DelegateDemo.Error error) {
        return 2;
    }
    try {
        var transform = DelegateDemo.make (2);
        if (transform (20, 2.0) != 42 || DelegateDemo.call (transform, 20) != 42) return 3;
        DelegateDemo.save ((owned) transform);
        if (DelegateDemo.call_saved (20) != 42) return 4;
        unowned DelegateDemo.Transform? borrowed = DelegateDemo.view_saved (false);
        if (borrowed == null || borrowed (20, 2.0) != 42) return 8;
        unowned DelegateDemo.Transform? view;
        if (DelegateDemo.borrow_saved (out view, ref borrowed) != 42 ||
            view == null || view (20, 2.0) != 42 || borrowed == null || borrowed (20, 2.0) != 42)
            return 11;
        if (DelegateDemo.borrow_saved (null, ref borrowed) != 42) return 12;
        DelegateDemo.clear ();
        if (DelegateDemo.call_saved (20) != -1 || DelegateDemo.view_saved (false) != null) return 5;
    } catch (DelegateDemo.Error error) {
        return 6;
    }
    if (DelegateDemo.call_plain (double_it) != 84) return 7;
    try {
        DelegateDemo.view_saved (true);
        return 9;
    } catch (DelegateDemo.Error.BAD_OFFSET error) {
        if (error.message != "saved delegate unavailable") return 10;
    } catch (DelegateDemo.Error error) {
        return 10;
    }
    DelegateDemo.Transform? callback = null;
    try {
        DelegateDemo.make_out (out callback, 2);
        if (callback == null || callback (20, 2.0) != 42) return 13;
        DelegateDemo.make_out (null, 2);
        DelegateDemo.replace (ref callback, -2);
        return 14;
    } catch (DelegateDemo.Error.BAD_OFFSET error) {
        if (error.message != "replacement failed" || callback == null || callback (20, 2.0) != 38)
            return 15;
    } catch (DelegateDemo.Error error) {
        return 16;
    }
    if (DelegateDemo.replace_alias (ref callback, ref callback, 2) != 42 ||
        callback == null || callback (20, 2.0) != 42) return 17;
    print ("exported delegates: 42\n");
    return 0;
}
