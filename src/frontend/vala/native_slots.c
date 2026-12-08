#include "vala.h"
#include "cli.h"
#include "pkgconfig/pkgconfig.h"
#include "util.h"

#include <ctype.h>
#include <limits.h>
#include <spawn.h>
#include <stdlib.h>
#include <unistd.h>

extern char **environ;

typedef struct {
    const char *header;
    char name[CF_IDENT_SIZE];
    uint16_t external;
} VHeaderBridge;

static VHeaderBridge *header_bridges;
static size_t header_bridge_count, header_bridge_capacity;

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

static bool start_probe_array(FILE *file) {
    if (fputs("const unsigned char cfabric_vala_probe[] = {\n", file) == EOF) return false;
    for (size_t i = 0; i < sizeof(marker); i++)
        if (fprintf(file, "%u,", (unsigned)marker[i]) < 0) return false;
    return true;
}

static bool write_slots(FILE *file, void *data) {
    VParser *p = data;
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
              "(offsetof(T,M)>>16) & 255, (offsetof(T,M)>>24) & 255\n", file) == EOF ||
        !start_probe_array(file)) return false;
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

static bool compile_native_c(const char *source, const char *object, bool bridge) {
    size_t count;
    char *const *flags = cf_pkg_config_cflags(g_cf.packages, &count);
    char **args = calloc(count + 2 * g_cf.inc_dir_count + g_cf.cli_def_count + 10, sizeof(*args));
    if (!args) return false;
    size_t n = 0;
    args[n++] = "cc";
    if (bridge) args[n++] = "-O2";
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
    char defines[sizeof(g_cf.cli_defs_name) / sizeof(*g_cf.cli_defs_name)]
                [sizeof(*g_cf.cli_defs_name) + sizeof(*g_cf.cli_defs_val) + 4];
    if (bridge) for (uint32_t i = 0; i < g_cf.cli_def_count; i++) {
        snprintf(defines[i], sizeof(defines[i]), "-D%s=%s", g_cf.cli_defs_name[i], g_cf.cli_defs_val[i]);
        args[n++] = defines[i];
    }
    pid_t pid;
    int status = posix_spawnp(&pid, args[0], NULL, NULL, args, environ);
    free(args);
    return status == 0 && cf_wait_child(pid);
}

void vala_reset_header_bridges(void) {
    header_bridge_count = 0;
}

bool vala_has_header_bridges(void) {
    return header_bridge_count != 0;
}

static const char *bridge_type(CType type) {
    static const char *const scalar[] = {
        [TY_VOID] = "void", [TY_BOOL] = "uint8_t", [TY_I8] = "int8_t", [TY_U8] = "uint8_t",
        [TY_I16] = "int16_t", [TY_U16] = "uint16_t", [TY_I32] = "int32_t", [TY_U32] = "uint32_t",
        [TY_I64] = "int64_t", [TY_U64] = "uint64_t", [TY_F32] = "float", [TY_F64] = "double",
    };
    if (ty_is_ptr_or_arr(type)) return "void *";
    return type.base < sizeof(scalar) / sizeof(*scalar) ? scalar[type.base] : NULL;
}

int vala_header_extern(VParser *p, const char *name, CfStr header, CType result, const CType *types,
                       uint8_t count, bool variadic) {
    const char *requested = NULL;
    for (unsigned i = 0; i < vala_cli.c_header_count; i++) {
        if (cf_str_eq(header, cf_str_cstr(vala_cli.c_headers[i]))) {
            requested = vala_cli.c_headers[i];
            break;
        }
    }
    if (!requested) return vala_extern(p, name, result, types, count, variadic);
    if (!identifier(cf_str_cstr(name)) || variadic || !bridge_type(result))
        cf_die(vala_line(p), "Vala: unsupported native header signature for '%s'", name);
    for (uint8_t i = 0; i < count; i++) {
        if (!bridge_type(types[i]))
            cf_die(vala_line(p), "Vala: unsupported native header argument for '%s'", name);
    }
    char symbol[CF_IDENT_SIZE];
    int length = snprintf(symbol, sizeof(symbol), "__cf_vala_h_%08x_%s", cf_str_hash(header), name);
    if (length < 0 || (size_t)length >= sizeof(symbol))
        cf_die(vala_line(p), "Vala: native header symbol is too long");
    int id = vala_extern(p, symbol, result, types, count, false);
    for (size_t i = 0; i < header_bridge_count; i++)
        if (header_bridges[i].external == id) return id;
    header_bridges = vala_grow(header_bridges, &header_bridge_capacity,
                               sizeof(*header_bridges), header_bridge_count + 1);
    VHeaderBridge *bridge = &header_bridges[header_bridge_count++];
    bridge->header = requested;
    strcpy(bridge->name, name);
    bridge->external = id;
    return id;
}

bool vala_compile_header_bridges(const char *source, const char *object) {
    FILE *file = fopen(source, "w");
    if (!file) return false;
    bool ok = fputs("#include <stdint.h>\n", file) != EOF;
    for (unsigned i = 0; ok && i < vala_cli.c_header_count; i++) {
        const char *header = vala_cli.c_headers[i];
        for (size_t j = 0; j < header_bridge_count; j++) {
            if (strcmp(header, header_bridges[j].header)) continue;
            ok = headers(file, cf_str_cstr(header));
            break;
        }
    }
    for (size_t i = 0; ok && i < header_bridge_count; i++) {
        const VHeaderBridge *bridge = &header_bridges[i];
        const ExternFn *external = &g_cf.externs[bridge->external];
        const char *result = bridge_type(external->ret_type);
        fprintf(file, "\n__attribute__((weak, visibility(\"hidden\")))\n%s %s(",
                result, external->name);
        if (!external->num_params) fputs("void", file);
        for (uint8_t j = 0; j < external->num_params; j++)
            fprintf(file, "%s%s a%u", j ? ", " : "", bridge_type(g_cf.param_types[external->param_offset + j]), j);
        fputs(") {\n    ", file);
        if (external->ret_type.base != TY_VOID || external->ret_type.ptr_depth)
            fprintf(file, "return (%s)", result);
        fprintf(file, "%s(", bridge->name);
        for (uint8_t j = 0; j < external->num_params; j++) fprintf(file, "%sa%u", j ? ", " : "", j);
        ok = fputs(");\n}\n", file) != EOF && !ferror(file);
    }
    if (fclose(file) != 0) ok = false;
    return ok && compile_native_c(source, object, true);
}

static bool find_probe_array(FILE *file) {
    size_t matched = 0;
    int byte;
    while ((byte = fgetc(file)) != EOF) {
        if (byte == marker[matched]) {
            if (++matched == sizeof(marker)) return true;
        } else {
            matched = byte == marker[0];
        }
    }
    return false;
}

static bool read_slots(FILE *file, void *data) {
    VParser *p = data;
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

static bool run_probe(void *data, bool (*write)(FILE *, void *), bool (*read)(FILE *, void *)) {
    if (g_cf.target_arch != HOST_ARCH || g_cf.target_os != HOST_OS)
        return false;
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char directory[PATH_MAX];
    int length = snprintf(directory, sizeof(directory), "%s/cfabric-vala-XXXXXX", tmp);
    if (length < 0 || (size_t)length >= sizeof(directory) || !mkdtemp(directory))
        return false;
    char source[PATH_MAX + 16], object[PATH_MAX + 16];
    snprintf(source, sizeof(source), "%s/layout.c", directory);
    snprintf(object, sizeof(object), "%s/layout.o", directory);
    /* Read compiler-evaluated values from the object without executing code. */
    FILE *file = fopen(source, "w");
    bool ok = false;
    if (file) {
        ok = write(file, data);
        if (fclose(file)) ok = false;
    }
    if (ok) ok = compile_native_c(source, object, false);
    if (ok) {
        file = fopen(object, "rb");
        ok = file && find_probe_array(file) && read(file, data);
        if (file) fclose(file);
    }
    unlink(source);
    unlink(object);
    rmdir(directory);
    return ok;
}

void vala_prepare_native_slots(VParser *p) {
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        const VFunction *method = &p->unit->functions[i];
        if (!method->native_slot_needed || method->native_offset) continue;
        if (g_cf.target_arch != HOST_ARCH || g_cf.target_os != HOST_OS)
            cf_die(vala_line(p), "Vala: imported virtual overrides require the native hosted target");
        if (run_probe(p, write_slots, read_slots)) return;
        const VRecord *record = &p->unit->records[method->record];
        cf_die(vala_line(p), "Vala: cannot determine the native vtable layout for '%.*s.%.*s'",
               CF_STR_FMT(record->name), CF_STR_FMT(method->name));
    }
}

typedef struct {
    VParser *parser;
    VRecord *record;
} RecordProbe;

const char *vala_native_struct_name(CfStr space, CfStr name) {
    if (cf_str_eq(space, CF_STR_LIT("Gdk"))) {
        if (cf_str_eq(name, CF_STR_LIT("RGBA"))) return "GdkRGBA";
        if (cf_str_eq(name, CF_STR_LIT("Rectangle"))) return "GdkRectangle";
    }
    if (cf_str_eq(space, CF_STR_LIT("Cairo")) && cf_str_eq(name, CF_STR_LIT("RectangleInt")))
        return "cairo_rectangle_int_t";
    if (cf_str_eq(space, CF_STR_LIT("Gtk")) && cf_str_eq(name, CF_STR_LIT("TextIter"))) return "GtkTextIter";
    if (cf_str_eq(space, CF_STR_LIT("Graphene"))) {
        if (cf_str_eq(name, CF_STR_LIT("Point"))) return "graphene_point_t";
        if (cf_str_eq(name, CF_STR_LIT("Size"))) return "graphene_size_t";
        if (cf_str_eq(name, CF_STR_LIT("Rect"))) return "graphene_rect_t";
    }
    return NULL;
}

static bool write_record_layout(FILE *file, void *data) {
    const RecordProbe *probe = data;
    const VRecord *record = probe->record;
    CfStr type = record->c_name;
    CfStr identifier_name = type;
    if (type.len > 7 && !memcmp(type.ptr, "struct ", 7))
        identifier_name = cf_str(type.ptr + 7, type.len - 7);
    if (!identifier(identifier_name) ||
        fputs("#include <stddef.h>\n", file) == EOF || !headers(file, record->c_header) ||
        fputs("#define CF_U32(x) ((x)&255), (((x)>>8)&255), (((x)>>16)&255), (((x)>>24)&255)\n", file) == EOF ||
        !start_probe_array(file)) return false;
    if (fprintf(file, "CF_U32(sizeof(%.*s)),CF_U32(_Alignof(%.*s)),\n",
                CF_STR_FMT(type), CF_STR_FMT(type)) < 0) return false;
    for (uint32_t i = 0; i < record->field_count; i++) {
        const VField *field = &probe->parser->unit->fields[record->first_field + i];
        if (!identifier(field->name) ||
            fprintf(file, "CF_U32(offsetof(%.*s,%.*s)),CF_U32(sizeof(((%.*s*)0)->%.*s)),\n",
                    CF_STR_FMT(type), CF_STR_FMT(field->name), CF_STR_FMT(type), CF_STR_FMT(field->name)) < 0)
            return false;
    }
    return fputs("};\n", file) != EOF;
}

static bool probe_u32(FILE *file, uint32_t *value) {
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        int byte = fgetc(file);
        if (byte == EOF) return false;
        result |= (uint32_t)byte << shift;
    }
    *value = result;
    return true;
}

static bool read_record_layout(FILE *file, void *data) {
    RecordProbe *probe = data;
    VRecord *record = probe->record;
    if (!probe_u32(file, &record->size) || !probe_u32(file, &record->align) ||
        !record->size || record->size > INT32_MAX || !record->align ||
        (record->align & (record->align - 1))) return false;
    for (uint32_t i = 0; i < record->field_count; i++) {
        VField *field = &probe->parser->unit->fields[record->first_field + i];
        uint32_t size, offset;
        if (!probe_u32(file, &offset) || !probe_u32(file, &size) ||
            size != vala_size(probe->parser, field->type) ||
            size > record->size || offset > record->size - size) return false;
        if (record->parent != V_NO_RECORD && field->offset != offset) return false;
        field->offset = offset;
    }
    return true;
}

void vala_native_record_layout(VParser *p, VRecord *record) {
    RecordProbe probe = {p, record};
    if (!run_probe(&probe, write_record_layout, read_record_layout))
        cf_die(vala_line(p), "Vala: cannot resolve native layout for '%.*s'", CF_STR_FMT(record->name));
    record->defined = true;
}

typedef struct {
    CfStr header, name;
    int64_t value;
} ConstantProbe;

static bool write_constant(FILE *file, void *data) {
    const ConstantProbe *probe = data;
    if (!identifier(probe->name) ||
        fputs("#ifndef _GNU_SOURCE\n#define _GNU_SOURCE\n#endif\n", file) == EOF ||
        !headers(file, probe->header) || !start_probe_array(file)) return false;
    for (unsigned shift = 0; shift < 64; shift += 8)
        if (fprintf(file, "((unsigned long long)(%.*s) >> %u) & 255,\n",
                    CF_STR_FMT(probe->name), shift) < 0) return false;
    return fputs("};\n", file) != EOF;
}

static bool read_constant(FILE *file, void *data) {
    ConstantProbe *probe = data;
    uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 8) {
        int byte = fgetc(file);
        if (byte == EOF) return false;
        value |= (uint64_t)byte << shift;
    }
    memcpy(&probe->value, &value, sizeof(value));
    return true;
}

int64_t vala_native_constant(VParser *p, CfStr header, CfStr name) {
    ConstantProbe probe = {.header = header, .name = name};
    if (!run_probe(&probe, write_constant, read_constant))
        cf_die(vala_line(p), "Vala: cannot resolve native constant '%.*s' from '%.*s'",
               CF_STR_FMT(name), CF_STR_FMT(header));
    return probe.value;
}

static bool write_string_constant(FILE *file, void *data) {
    const ConstantProbe *probe = data;
    if (!identifier(probe->name) || !headers(file, probe->header) ||
        fputs("const char cfabric_vala_probe[] = \"", file) == EOF) return false;
    for (size_t i = 0; i < sizeof(marker); i++)
        if (fprintf(file, "\\%03o", (unsigned)marker[i]) < 0) return false;
    return fprintf(file, "\" %.*s;\n", CF_STR_FMT(probe->name)) >= 0;
}

static bool read_string_constant(FILE *file, void *data) {
    ConstantProbe *probe = data;
    char *text = NULL;
    size_t capacity = 0;
    ssize_t length = getdelim(&text, &capacity, 0, file);
    bool complete = length > 0 && !text[length - 1];
    if (complete) probe->value = cf_store_literal(text, (size_t)length);
    free(text);
    return complete;
}

uint32_t vala_native_string_constant(VParser *p, CfStr header, CfStr name) {
    ConstantProbe probe = {.header = header, .name = name};
    if (!run_probe(&probe, write_string_constant, read_string_constant))
        cf_die(vala_line(p), "Vala: cannot resolve native string constant '%.*s' from '%.*s'",
               CF_STR_FMT(name), CF_STR_FMT(header));
    return (uint32_t)probe.value;
}

uint32_t vala_native_slot(VParser *p, const VFunction *function) {
    VFunction *method = &p->unit->functions[function - p->unit->functions];
    if (!method->native_offset) {
        method->native_slot_needed = true;
        vala_prepare_native_slots(p);
    }
    return method->native_offset;
}
