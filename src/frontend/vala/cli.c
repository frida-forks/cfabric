#include "vala.h"
#include "cli.h"
#include <limits.h>

ValaCli vala_cli;

static const char *const export_flags[] = {"--header", "--vapi", "--gir", "--library"};

void vala_cli_help_topic(void) {
    fprintf(stderr, "  --help-vala            Show Vala frontend and library options\n");
}

bool vala_cli_option_has_arg(const char *arg) {
    if (!strcmp(arg, "-H") || !strcmp(arg, "--profile") || !strcmp(arg, "--vapidir") ||
        !strcmp(arg, "--vala-c-header")) return true;
    for (unsigned i = 0; i < sizeof(export_flags) / sizeof(*export_flags); i++)
        if (!strcmp(arg, export_flags[i])) return true;
    return false;
}

static const char *option_value(const char *flag, int argc, char **argv, int *index) {
    const char *arg = argv[*index];
    size_t length = strlen(flag);
    if (!strncmp(arg, flag, length) && arg[length] == '=') return arg + length + 1;
    return *index + 1 < argc ? argv[++*index] : "";
}

static bool value_option(const char *arg, const char *flag) {
    size_t length = strlen(flag);
    return !strncmp(arg, flag, length) && (!arg[length] || arg[length] == '=');
}

CfFrontendOption vala_cli_option(int argc, char **argv, int *index) {
    const char *arg = argv[*index];
    if (!strcmp(arg, "--help-vala")) {
        fprintf(stderr,
            "CFabric Vala options\n"
            "  --profile=gobject|posix|libc  Select the runtime (default: gobject)\n"
            "  --vapidir <dir>               Search a directory for Vala bindings\n"
            "  --vala-c-header <name>       Bridge source externs from a C header in hosted builds\n"
            "  --checked-views               Verify local array views and calls\n"
            "  -H, --header <path>           Emit a public C header with -shared\n"
            "  --vapi <path>                 Emit a public Vala binding with -shared\n"
            "  --gir <Name-X.Y.gir>          Emit GObject Introspection metadata with -shared\n"
            "  --library <name>              Name the package and default its VAPI filename\n");
        return CF_FRONTEND_EXIT;
    }
    if (!strcmp(arg, "--checked-views")) {
        g_cf.cli_flags |= CLI_CHECKED_VIEWS;
        return CF_FRONTEND_HANDLED;
    }
    if (value_option(arg, "--profile")) {
        const char *name = option_value("--profile", argc, argv, index);
        if (!strcmp(name, "gobject")) g_cf.vala_profile = CF_VALA_PROFILE_GOBJECT;
        else if (!strcmp(name, "posix") || !strcmp(name, "libc")) g_cf.vala_profile = CF_VALA_PROFILE_POSIX;
        else cf_die(0, "unknown Vala profile '%s'", name);
        return CF_FRONTEND_HANDLED;
    }
    if (value_option(arg, "--vapidir")) {
        const char *dir = option_value("--vapidir", argc, argv, index);
        if (!*dir || *dir == '-') cf_die(0, "--vapidir requires a directory");
        if (vala_cli.vapidir_count == sizeof(vala_cli.vapidir) / sizeof(*vala_cli.vapidir))
            cf_die(0, "too many Vala binding directories");
        vala_cli.vapidir[vala_cli.vapidir_count++] = dir;
        return CF_FRONTEND_HANDLED;
    }
    if (value_option(arg, "--vala-c-header")) {
        const char *header = option_value("--vala-c-header", argc, argv, index);
        if (!*header || *header == '-') cf_die(0, "--vala-c-header requires a header name");
        if (vala_cli.c_header_count == sizeof(vala_cli.c_headers) / sizeof(*vala_cli.c_headers))
            cf_die(0, "too many Vala C headers");
        vala_cli.c_headers[vala_cli.c_header_count++] = header;
        return CF_FRONTEND_HANDLED;
    }
    for (unsigned i = 0; i < sizeof(export_flags) / sizeof(*export_flags); i++) {
        const char *flag = export_flags[i];
        if (!value_option(arg, flag) && (i != VALA_HEADER || strcmp(arg, "-H"))) continue;
        const char *value = option_value(flag, argc, argv, index);
        if (!*value || *value == '-') cf_die(0, "%s requires an argument", flag);
        if (i == VALA_OUTPUT_COUNT) vala_cli.library_name = value;
        else vala_cli.api_output[i] = value;
        return CF_FRONTEND_HANDLED;
    }
    return CF_FRONTEND_UNHANDLED;
}

void vala_cli_prepare_api(bool shared_vala) {
    static char vapi[PATH_MAX], header[PATH_MAX];
    if (vala_cli.library_name) {
        const char *name = vala_cli.library_name;
        if (strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") != strlen(name))
            cf_die(0, "invalid Vala library name '%s'", name);
        if (!vala_cli.api_output[VALA_VAPI]) {
            if (snprintf(vapi, sizeof(vapi), "%s.vapi", name) >= (int)sizeof(vapi))
                cf_die(0, "Vala library name is too long");
            vala_cli.api_output[VALA_VAPI] = vapi;
        }
    }
    if (vala_cli.api_output[VALA_VAPI] && !vala_cli.api_output[VALA_HEADER]) {
        const char *path = vala_cli.api_output[VALA_VAPI];
        size_t length = strlen(path);
        if (length >= 5 && !strcmp(path + length - 5, ".vapi")) length -= 5;
        if (length >= sizeof(header) - 2) cf_die(0, "Vala header path is too long");
        snprintf(header, sizeof(header), "%.*s.h", (int)length, path);
        vala_cli.api_output[VALA_HEADER] = header;
    }
    for (unsigned i = 0; i < VALA_OUTPUT_COUNT; i++) {
        const char *path = vala_cli.api_output[i];
        if (!path) continue;
        if (!shared_vala) cf_die(0, "Vala metadata output requires -shared and Vala source files");
        const char *base = strrchr(path, '/');
        vala_cli.api_name[i] = base ? base + 1 : path;
    }
}
