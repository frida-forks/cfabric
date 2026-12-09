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
    print ("exported delegates: 42\n");
    return 0;
}
