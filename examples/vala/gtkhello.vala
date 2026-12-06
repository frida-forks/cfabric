class HelloWindow : Gtk.ApplicationWindow {
    public HelloWindow (Gtk.Application app) {
        Object (application: app, title: "GTK Hello");
        set_default_size (300, 120);
        set_child (new Gtk.Label ("Hello, world!"));
    }
}

int main (string[] args) {
    var app = new Gtk.Application ("org.example.CFabricHello",
                                   GLib.ApplicationFlags.DEFAULT_FLAGS);

    app.activate.connect (() => {
        var window = new HelloWindow (app);
        window.present ();
    });

    return app.run (args);
}
