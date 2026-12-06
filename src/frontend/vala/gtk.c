#include "vala.h"
#include "pkgconfig/pkgconfig.h"

/* Typed foreign declarations for the GIO and GTK 4 subset. The opaque records use
 * the real GObject lifetimes and inheritance rather than Vala-owned layouts. */
enum GtkTypes {
    G_OBJECT, G_APPLICATION, GTK_APPLICATION, GTK_WIDGET, GTK_WINDOW,
    GTK_APPLICATION_WINDOW, GTK_LABEL, GTK_BUTTON, GTK_TYPE_COUNT
};

static const struct {
    const char *space, *name, *signal;
    uint16_t parent;
} types[GTK_TYPE_COUNT] = {
    [G_OBJECT] = {"GLib", "Object", NULL, V_NO_RECORD},
    [G_APPLICATION] = {"GLib", "Application", "activate", G_OBJECT},
    [GTK_APPLICATION] = {"Gtk", "Application", NULL, G_APPLICATION},
    [GTK_WIDGET] = {"Gtk", "Widget", NULL, G_OBJECT},
    [GTK_WINDOW] = {"Gtk", "Window", NULL, GTK_WIDGET},
    [GTK_APPLICATION_WINDOW] = {"Gtk", "ApplicationWindow", NULL, GTK_WINDOW},
    [GTK_LABEL] = {"Gtk", "Label", NULL, GTK_WIDGET},
    [GTK_BUTTON] = {"Gtk", "Button", "clicked", GTK_WIDGET},
};

#define GTK_T(type) {.base = TY_STRUCT_BASE + (type)}
#define SCALAR(type) {.base = (type)}

static const struct {
    uint16_t owner;
    const char *name, *symbol;
    VType result;
    VType args[2];
    uint8_t count;
    bool ctor, floating;
} methods[] = {
    {G_APPLICATION, "", "g_application_new", GTK_T(G_APPLICATION),
        {SCALAR(V_STRING), SCALAR(TY_U32)}, 2, true, false},
    {GTK_APPLICATION, "", "gtk_application_new", GTK_T(GTK_APPLICATION),
        {SCALAR(V_STRING), SCALAR(TY_U32)}, 2, true, false},
    {GTK_APPLICATION_WINDOW, "", "gtk_application_window_new", GTK_T(GTK_APPLICATION_WINDOW),
        {GTK_T(GTK_APPLICATION)}, 1, true, true},
    {GTK_LABEL, "", "gtk_label_new", GTK_T(GTK_LABEL),
        {SCALAR(V_STRING)}, 1, true, true},
    {GTK_BUTTON, "with_label", "gtk_button_new_with_label", GTK_T(GTK_BUTTON),
        {SCALAR(V_STRING)}, 1, true, true},
    {G_APPLICATION, "run", "g_application_run", SCALAR(TY_I32),
        {{.base = V_STRING, .array = true}}, 1, false, false},
    {G_APPLICATION, "quit", "g_application_quit", SCALAR(TY_VOID), {{0}}, 0, false, false},
    {GTK_WINDOW, "set_title", "gtk_window_set_title", SCALAR(TY_VOID),
        {SCALAR(V_STRING)}, 1, false, false},
    {GTK_WINDOW, "set_default_size", "gtk_window_set_default_size", SCALAR(TY_VOID),
        {SCALAR(TY_I32), SCALAR(TY_I32)}, 2, false, false},
    {GTK_WINDOW, "set_child", "gtk_window_set_child", SCALAR(TY_VOID),
        {GTK_T(GTK_WIDGET)}, 1, false, false},
    {GTK_WINDOW, "present", "gtk_window_present", SCALAR(TY_VOID), {{0}}, 0, false, false},
    {GTK_WINDOW, "close", "gtk_window_close", SCALAR(TY_VOID), {{0}}, 0, false, false},
};

void vala_import_gobject(VParser *p) {
    bool gtk = cf_pkg_config_has(g_cf.packages, "gtk4");
    if (!gtk && !cf_pkg_config_has(g_cf.packages, "gio-2.0")) return;
    VUnit *u = p->unit;
    uint16_t limit = gtk ? GTK_TYPE_COUNT : GTK_APPLICATION;
    for (uint16_t i = 0; i < limit; i++) {
        u->records[u->record_count++] = (VRecord){
            .name = cf_str_cstr(types[i].name), .space = cf_str_cstr(types[i].space),
            .void_signal = types[i].signal, .parent = types[i].parent,
            .is_class = true, .defined = true, .foreign = true,
        };
    }
    for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); i++) {
        if (methods[i].owner >= limit) continue;
        VFunction *fn = &u->functions[u->function_count++];
        *fn = (VFunction){
            .name = cf_str_cstr(methods[i].name), .space = u->records[methods[i].owner].space,
            .result = methods[i].result, .record = methods[i].owner,
            .params = (uint32_t)u->param_count, .count = methods[i].count,
            .external = true, .receiver = !methods[i].ctor, .ctor = methods[i].ctor,
            .floating_result = methods[i].floating,
        };
        CType params[4];
        uint8_t n = 0;
        if (fn->receiver) params[n++] = vala_abi_type(VP(TY_VOID));
        for (uint8_t k = 0; k < fn->count; k++) {
            VType type = methods[i].args[k];
            u->params = vala_grow(u->params, &u->param_capacity, sizeof(*u->params), u->param_count + 1);
            u->params[u->param_count++] = (VParam){.type = type, .length_first = type.array};
            if (type.array) params[n++] = vala_abi_type(VT(TY_I32));
            params[n++] = vala_abi_type(type);
        }
        fn->core = (uint16_t)vala_extern(p, methods[i].symbol, vala_abi_type(fn->result), params, n, false);
    }
}

bool vala_gobject_constant(VParser *p, CfStr path, VExpr *out) {
    if (!cf_str_eq(path, CF_STR_LIT("GLib.ApplicationFlags.DEFAULT_FLAGS"))) return false;
    if (!cf_pkg_config_has(g_cf.packages, "gio-2.0") && !cf_pkg_config_has(g_cf.packages, "gtk4"))
        return false;
    *out = vala_value(VT(TY_U32), vala_int(p, 0));
    return true;
}
