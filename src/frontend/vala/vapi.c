#include "vala.h"
#include "pkgconfig/pkgconfig.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>

static bool load_binding(VUnit *unit, const char *directory, const char *name) {
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s.vapi", directory, name);
    if (n < 0 || (size_t)n >= sizeof(path)) cf_die(0, "Vala: binding path is too long");
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (errno == ENOENT || errno == ENOTDIR) return false;
        cf_die(0, "Vala: cannot open binding '%s': %s", path, strerror(errno));
    }

    long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (length < 0 || length >= INT32_MAX || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        cf_die(0, "Vala: invalid binding size for '%s'", path);
    }
    unit->sources = vala_grow(unit->sources, &unit->source_capacity,
                              sizeof(*unit->sources), unit->source_count + 1);
    VBindingSource *source = &unit->sources[unit->source_count++];
    *source = (VBindingSource){.first = (uint32_t)unit->token_count, .text = malloc((size_t)length + 1)};
    if (!source->text) {
        fclose(file);
        cf_die(0, "Vala: cannot allocate binding '%s'", path);
    }
    size_t read = fread(source->text, 1, (size_t)length, file);
    fclose(file);
    if (read != (size_t)length) cf_die(0, "Vala: cannot read binding '%s'", path);
    source->text[read] = '\0';
    vala_lex(unit, source->text);
    return true;
}

void vala_load_bindings(VUnit *unit) {
    for (size_t i = 0; i < unit->source_count; i++) free(unit->sources[i].text);
    unit->source_count = 0;
    if (!g_cf.vala_vapidir_count) return;
    size_t count;
    char *const *packages = cf_pkg_config_requests(g_cf.packages, &count);
    for (size_t i = 0; i < count; i++) {
        const char *name = packages[i];
        if (strchr(name, '/') || strchr(name, '\\')) continue;
        for (uint8_t dir = 0; dir < g_cf.vala_vapidir_count; dir++) {
            if (load_binding(unit, g_cf.vala_vapidirs[dir], name)) break;
        }
    }
}
