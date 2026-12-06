#include "vala.h"

#define T(t) {.base = (t)}
#define PTR {.base = TY_VOID, .stars = 1}
#define FORMAT(path, symbol, result, glib) {path, symbol, T(result), {T(V_STRING)}, 1, true, glib}

/* These names and signatures are part of the frontend's supported subset.
 * Native symbols are resolved by the same backend used for C externs. */
static const VBinding bindings[] = {
    FORMAT("print", "printf", TY_VOID, false),
    FORMAT("stdout.printf", "printf", TY_I32, false),
    FORMAT("Posix.stdout.printf", "printf", TY_I32, false),
    FORMAT("Posix.printf", "printf", TY_VOID, false),
    FORMAT("GLib.print", "g_print", TY_VOID, true),
    FORMAT("GLib.printerr", "g_printerr", TY_VOID, true),
    FORMAT("printerr", "g_printerr", TY_VOID, true),
    {"Posix.getpid", "getpid", T(TY_I32), {{0}}, 0, false, false},
    {"Posix.getppid", "getppid", T(TY_I32), {{0}}, 0, false, false},
    {"Posix.getuid", "getuid", T(TY_U32), {{0}}, 0, false, false},
    {"Posix.close", "close", T(TY_I32), {T(TY_I32)}, 1, false, false},
    {"Posix.dup", "dup", T(TY_I32), {T(TY_I32)}, 1, false, false},
    {"Posix.dup2", "dup2", T(TY_I32), {T(TY_I32), T(TY_I32)}, 2, false, false},
    {"Posix.isatty", "isatty", T(TY_BOOL), {T(TY_I32)}, 1, false, false},
    {"Posix.unlink", "unlink", T(TY_I32), {T(V_STRING)}, 1, false, false},
    {"Posix.chdir", "chdir", T(TY_I32), {T(V_STRING)}, 1, false, false},
    {"Posix.access", "access", T(TY_I32), {T(V_STRING), T(TY_I32)}, 2, false, false},
    {"Posix.open", "open", T(TY_I32), {T(V_STRING), T(TY_I32)}, 2, true, false},
    {"Posix.read", "read", T(TY_I64), {T(TY_I32), PTR, T(TY_U64)}, 3, false, false},
    {"Posix.write", "write", T(TY_I64), {T(TY_I32), PTR, T(TY_U64)}, 3, false, false},
    {"Posix.strlen", "strlen", T(TY_U64), {T(V_STRING)}, 1, false, false},
    {"Posix.strcmp", "strcmp", T(TY_I32), {T(V_STRING), T(V_STRING)}, 2, false, false},
    {"Posix.sleep", "sleep", T(TY_U32), {T(TY_U32)}, 1, false, false},
    {"Posix.exit", "exit", T(TY_VOID), {T(TY_I32)}, 1, false, false},
    {"Posix.malloc", "malloc", PTR, {T(TY_U64)}, 1, false, false},
    {"Posix.free", "free", T(TY_VOID), {PTR}, 1, false, false},
    {"GLib.get_monotonic_time", "g_get_monotonic_time", T(TY_I64), {{0}}, 0, false, true},
    {"GLib.get_real_time", "g_get_real_time", T(TY_I64), {{0}}, 0, false, true},
    {"GLib.Environment.get_variable", "g_getenv", T(V_STRING), {T(V_STRING)}, 1, false, true},
    {"GLib.Environment.set_variable", "g_setenv", T(TY_BOOL), {T(V_STRING), T(V_STRING), T(TY_BOOL)}, 3, false, true},
    {"GLib.Environment.unset_variable", "g_unsetenv", T(TY_VOID), {T(V_STRING)}, 1, false, true},
    {"GLib.Math.sqrt", "sqrt", T(TY_F64), {T(TY_F64)}, 1, false, false},
    {"GLib.Math.pow", "pow", T(TY_F64), {T(TY_F64), T(TY_F64)}, 2, false, false},
    {"GLib.Math.sin", "sin", T(TY_F64), {T(TY_F64)}, 1, false, false},
    {"GLib.Math.cos", "cos", T(TY_F64), {T(TY_F64)}, 1, false, false},
    {"GLib.Math.floor", "floor", T(TY_F64), {T(TY_F64)}, 1, false, false},
    {"GLib.Math.ceil", "ceil", T(TY_F64), {T(TY_F64)}, 1, false, false},
};

const VBinding *vala_binding(CfStr path, bool posix) {
    for (size_t i = 0; i < sizeof(bindings) / sizeof(*bindings); i++) {
        const VBinding *entry = &bindings[i];
        if (cf_str_eq(path, cf_str_cstr(entry->path))) return entry;
        if (posix && !strncmp(entry->path, "Posix.", 6) &&
            cf_str_eq(path, cf_str_cstr(entry->path + 6))) return entry;
        if (!strncmp(entry->path, "GLib.", 5) &&
            cf_str_eq(path, cf_str_cstr(entry->path + 5))) return entry;
    }
    return NULL;
}
