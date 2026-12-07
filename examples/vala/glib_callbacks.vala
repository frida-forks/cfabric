class Counter : GLib.Object {
    public int value = 40;

    public bool step () {
        value++;
        return false;
    }
}

void main () {
    var counter = new Counter ();
    int answer = 0;

    GLib.Idle.add (counter.step);
    GLib.Idle.add (() => {
        answer = counter.value + 1;
        return false;
    });

    while (answer == 0)
        GLib.MainContext.default ().iteration (true);

    print ("%d\n", answer);
}
