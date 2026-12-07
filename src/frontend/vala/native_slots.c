#include "vala.h"
#include "pkgconfig/pkgconfig.h"
#include "util.h"

#include <ctype.h>
#include <limits.h>
#include <spawn.h>
#include <stdlib.h>
#include <unistd.h>

extern char **environ;

static const unsigned char marker[] = {
    0x43, 0x46, 0x56, 0x41, 0x4c, 0x41, 0x9b, 0xf2,
    0x6d, 0x38, 0xa5, 0x75, 0xce, 0xe9, 0x19, 0x07,
};

static bool identifier(CfStr name) {
    if (!name.len) return false;
    for (size_t i = 0; i < name.len; i++) {
        unsigned char c = name.ptr[i];
        if (c != '_' && !isalpha(c) && !(i && isdigit(c))) return false;
    }
    return true;
}

static bool headers(FILE *file, CfStr list) {
    for (size_t first = 0; first < list.len;) {
        while (first < list.len && isspace((unsigned char)list.ptr[first])) first++;
        size_t end = first;
        while (end < list.len && list.ptr[end] != ',') end++;
        size_t limit = end;
        while (limit > first && isspace((unsigned char)list.ptr[limit - 1])) limit--;
        if (limit == first) return false;
        for (size_t i = first; i < limit; i++) {
            unsigned char c = list.ptr[i];
            if (!isalnum(c) && !strchr("_-+./", c)) return false;
        }
        if (fprintf(file, "#include <%.*s>\n", (int)(limit - first), list.ptr + first) < 0) return false;
        first = end + 1;
    }
    return true;
}

static CfStr class_name(const VRecord *record, char *buffer) {
    if (record->c_class.len) return record->c_class;
    CfStr prefix = record->c_namespace.len ? record->c_namespace : record->space;
    if (cf_str_eq(prefix, CF_STR_LIT("GLib"))) prefix = CF_STR_LIT("G");
    CfStr base = record->c_name.len ? record->c_name : record->name;
    if (record->c_name.len) prefix = (CfStr){0};
    int count = snprintf(buffer, CF_IDENT_SIZE, "%.*s%.*s%s", CF_STR_FMT(prefix), CF_STR_FMT(base),
                         record->interface ? "Iface" : "Class");
    return count < 0 || count >= CF_IDENT_SIZE ? (CfStr){0} : cf_str(buffer, (size_t)count);
}

static bool write_probe(VParser *p, FILE *file) {
    if (fputs("#include <stddef.h>\n", file) == EOF) return false;
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        const VFunction *method = &p->unit->functions[i];
        if (!method->native_slot_needed || method->native_offset) continue;
        const VRecord *record = &p->unit->records[method->record];
        CfStr header = method->native_header.len ? method->native_header : record->c_header;
        if (!header.len) return false;
        bool seen = false;
        for (uint16_t j = 0; j < i; j++) {
            const VFunction *prior = &p->unit->functions[j];
            if (!prior->native_slot_needed || prior->native_offset) continue;
            const VRecord *owner = &p->unit->records[prior->record];
            CfStr previous = prior->native_header.len ? prior->native_header : owner->c_header;
            if (cf_str_eq(previous, header)) { seen = true; break; }
        }
        if (!seen && !headers(file, header)) return false;
    }
    if (fputs("#define CF_SLOT(T,M) offsetof(T,M) & 255, (offsetof(T,M)>>8) & 255, "
              "(offsetof(T,M)>>16) & 255, (offsetof(T,M)>>24) & 255\n"
              "const unsigned char cfabric_vala_slots[] = {\n", file) == EOF) return false;
    for (size_t i = 0; i < sizeof(marker); i++)
        if (fprintf(file, "%u,", (unsigned)marker[i]) < 0) return false;
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        const VFunction *method = &p->unit->functions[i];
        if (!method->native_slot_needed || method->native_offset) continue;
        char buffer[CF_IDENT_SIZE];
        CfStr owner = class_name(&p->unit->records[method->record], buffer);
        if (!identifier(owner) || !identifier(method->native_member)) return false;
        if (fprintf(file, "\nCF_SLOT(%.*s,%.*s),", CF_STR_FMT(owner), CF_STR_FMT(method->native_member)) < 0)
            return false;
    }
    return fputs("\n};\n", file) != EOF;
}

static bool compile_probe(const char *source, const char *object) {
    size_t count;
    char *const *flags = cf_pkg_config_cflags(g_cf.packages, &count);
    char **args = calloc(count + 2 * g_cf.inc_dir_count + 9, sizeof(*args));
    if (!args) return false;
    size_t n = 0;
    args[n++] = "cc";
    args[n++] = "-x";
    args[n++] = "c";
    args[n++] = "-c";
    args[n++] = (char *)source;
    args[n++] = "-o";
    args[n++] = (char *)object;
    for (size_t i = 0; i < count; i++) args[n++] = flags[i];
    for (uint32_t i = 0; i < g_cf.inc_dir_count; i++) {
        args[n++] = "-I";
        args[n++] = g_cf.inc_dirs[i];
    }
    pid_t pid;
    int status = posix_spawnp(&pid, args[0], NULL, NULL, args, environ);
    free(args);
    return status == 0 && cf_wait_child(pid);
}

static bool read_probe(VParser *p, FILE *file) {
    size_t matched = 0;
    int byte;
    while ((byte = fgetc(file)) != EOF) {
        if (byte == marker[matched]) {
            if (++matched == sizeof(marker)) break;
        } else {
            matched = byte == marker[0];
        }
    }
    if (matched != sizeof(marker)) return false;
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        VFunction *method = &p->unit->functions[i];
        if (!method->native_slot_needed || method->native_offset) continue;
        unsigned char bytes[4];
        if (fread(bytes, 1, sizeof(bytes), file) != sizeof(bytes)) return false;
        uint32_t offset = bytes[0] | (uint32_t)bytes[1] << 8 |
                          (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
        if (!offset || offset > INT32_MAX || offset % cf_ptr_size()) return false;
        method->native_offset = offset;
    }
    return true;
}

void vala_prepare_native_slots(VParser *p) {
    const VFunction *first = NULL;
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        const VFunction *method = &p->unit->functions[i];
        if (method->native_slot_needed && !method->native_offset) {
            first = method;
            break;
        }
    }
    if (!first) return;
    if (g_cf.target_arch != HOST_ARCH || g_cf.target_os != HOST_OS)
        cf_die(vala_line(p), "Vala: imported virtual overrides require the native hosted target");
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char directory[PATH_MAX];
    int length = snprintf(directory, sizeof(directory), "%s/cfabric-vtable-XXXXXX", tmp);
    if (length < 0 || (size_t)length >= sizeof(directory) || !mkdtemp(directory))
        cf_die(vala_line(p), "Vala: cannot create native vtable probe directory");
    char source[PATH_MAX + 16], object[PATH_MAX + 16];
    snprintf(source, sizeof(source), "%s/layout.c", directory);
    snprintf(object, sizeof(object), "%s/layout.o", directory);
    /* Let the installed C headers evaluate offsetof. Only read data from the
     * object file, so package code never runs in the compiler process. */
    FILE *file = fopen(source, "w");
    bool ok = false;
    if (file) {
        ok = write_probe(p, file);
        if (fclose(file)) ok = false;
    }
    if (ok) ok = compile_probe(source, object);
    if (ok) {
        file = fopen(object, "rb");
        ok = file && read_probe(p, file);
        if (file) fclose(file);
    }
    unlink(source);
    unlink(object);
    rmdir(directory);
    if (!ok) {
        const VRecord *record = &p->unit->records[first->record];
        cf_die(vala_line(p), "Vala: cannot determine the native vtable layout for '%.*s.%.*s'",
               CF_STR_FMT(record->name), CF_STR_FMT(first->name));
    }
}

uint32_t vala_native_slot(VParser *p, const VFunction *function) {
    VFunction *method = &p->unit->functions[function - p->unit->functions];
    if (!method->native_offset) {
        method->native_slot_needed = true;
        vala_prepare_native_slots(p);
    }
    return method->native_offset;
}
