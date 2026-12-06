using GLib;

int main () {
    var start = get_monotonic_time ();
    if (!Environment.set_variable ("CFABRIC_VALA_EXAMPLE", "hello", true)) {
        return 1;
    }

    unowned string? greeting = Environment.get_variable ("CFABRIC_VALA_EXAMPLE");
    if (greeting == null || get_monotonic_time () < start) {
        return 1;
    }

    GLib.print ("%s from GLib\n", greeting);
    Environment.unset_variable ("CFABRIC_VALA_EXAMPLE");
    return 0;
}
