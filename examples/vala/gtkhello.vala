int main (string[] args) {
    var app = new Gtk.Application ("org.example.CFabricHello",
                                   GLib.ApplicationFlags.DEFAULT_FLAGS);

    app.activate.connect (() => {
        var window = new Gtk.ApplicationWindow (app);
        window.set_title ("GTK Hello");
        window.set_default_size (300, 120);
        window.set_child (new Gtk.Label ("Hello, world!"));
        window.present ();
    });

    return app.run (args);
}
