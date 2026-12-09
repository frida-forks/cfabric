#include "vala.h"
#include "cli.h"
#include <ctype.h>
#include <limits.h>

typedef struct {
    const char *vala, *c, *gir;
} ApiType;

static const ApiType primitive[] = {
    [TY_VOID] = {"void", "void", "none"}, [TY_BOOL] = {"bool", "bool", "gboolean"},
    [TY_I8] = {"int8", "int8_t", "gint8"}, [TY_U8] = {"uint8", "uint8_t", "guint8"},
    [TY_I16] = {"int16", "int16_t", "gint16"}, [TY_U16] = {"uint16", "uint16_t", "guint16"},
    [TY_I32] = {"int", "int32_t", "gint"}, [TY_U32] = {"uint", "uint32_t", "guint"},
    [TY_I64] = {"int64", "int64_t", "gint64"}, [TY_U64] = {"uint64", "uint64_t", "guint64"},
    [TY_F32] = {"float", "float", "gfloat"}, [TY_F64] = {"double", "double", "gdouble"},
    [V_STRING] = {"string", "char", "utf8"},
};

typedef struct {
    FILE *header, *vapi, *gir;
    CfStr space, version;
} ApiFiles;

static bool public_record(const VRecord *record) {
    return record->access == V_ACCESS_PUBLIC && !record->foreign && !record->binding_source &&
           !record->enclosing && record->gobject && !record->interface;
}

static bool public_enum(const VRecord *record) {
    return record->enum_kind && record->access == V_ACCESS_PUBLIC && !record->binding_source &&
           !record->enclosing;
}

static bool public_error_domain(const VRecord *record) {
    return record->error_core && record->access == V_ACCESS_PUBLIC && !record->enclosing;
}

static const VRecord *type_record(VParser *p, VType type) {
    return type.base >= TY_STRUCT_BASE && type.base < TY_STRUCT_BASE + p->unit->record_count ?
           &p->unit->records[type.base - TY_STRUCT_BASE] : NULL;
}

static bool root_object(const VRecord *record) {
    return record->foreign && cf_str_eq(record->space, CF_STR_LIT("GLib")) &&
           cf_str_eq(record->name, CF_STR_LIT("Object"));
}

static void record_name(FILE *file, const VRecord *record, bool qualified) {
    if (!qualified && root_object(record)) {
        fputs("GObject", file);
        return;
    }
    if (qualified && record->space.len) fprintf(file, "%.*s.", CF_STR_FMT(record->space));
    if (!qualified && record->c_name.len) {
        fprintf(file, "%.*s", CF_STR_FMT(record->c_name));
        return;
    }
    if (!qualified) for (size_t i = 0; i < record->space.len; i++)
        if (record->space.ptr[i] != '.') fputc(record->space.ptr[i], file);
    fprintf(file, "%.*s", CF_STR_FMT(record->name));
}

static bool supported_type(VParser *p, VType type) {
    if (type.base == V_GTYPE || type.base == V_TYPE_PARAMETER) return true;
    if (type.base < sizeof(primitive) / sizeof(*primitive) && primitive[type.base].vala) return true;
    const VRecord *record = type_record(p, type);
    if (!record || !(public_enum(record) || public_record(record) || root_object(record))) return false;
    if (type.generic) for (unsigned i = 0; i < record->type_param_count; i++)
        if (!supported_type(p, vala_generic_argument(p, type, i))) return false;
    return true;
}

static void c_type(FILE *file, VParser *p, VType type) {
    const VRecord *record = type_record(p, type);
    unsigned pointers = type.stars + (type.array != 0) + type.boxed_value + type.element_boxed;
    if (type.base == V_TYPE_PARAMETER) {
        fputs(type.unowned ? "gconstpointer" : "gpointer", file);
    } else if (type.base == V_GTYPE) {
        fputs("GType", file);
    } else if (record) {
        record_name(file, record, false);
        pointers += !record->enum_kind;
    } else {
        const char *name = primitive[type.base].c;
        if (type.base == TY_BOOL && !vala_posix_profile()) name = "gboolean";
        fputs(name, file);
        pointers += type.base == V_STRING;
    }
    while (pointers--) fputc('*', file);
}

static void v_type(FILE *file, VParser *p, VType type) {
    if (type.unowned) fputs("unowned ", file);
    const VRecord *record = type_record(p, type);
    if (type.base == V_TYPE_PARAMETER) {
        const VRecord *owner = &p->unit->records[type.generic / V_MAX_GENERIC_PARAMS];
        fprintf(file, "%.*s", CF_STR_FMT(owner->type_params[type.generic % V_MAX_GENERIC_PARAMS]));
    } else if (type.base == V_GTYPE) fputs("GLib.Type", file);
    else if (record) {
        record_name(file, record, true);
        if (type.generic) {
            fputc('<', file);
            for (unsigned i = 0; i < record->type_param_count; i++) {
                if (i) fputs(", ", file);
                v_type(file, p, vala_generic_argument(p, type, i));
            }
            fputc('>', file);
        }
    }
    else fputs(primitive[type.base].vala, file);
    for (unsigned i = 0; i < type.stars; i++) fputc('*', file);
    if (type.array) {
        if (type.element_nullable) fputc('?', file);
        fputc('[', file);
        for (unsigned i = 1; i < type.array; i++) fputc(',', file);
        fputc(']', file);
    }
    if (type.nullable) fputc('?', file);
}

static char *symbol_word(VParser *p, char *out, char *end, CfStr name, bool words) {
    for (size_t i = 0; i < name.len; i++) {
        unsigned char c = name.ptr[i], prev = i ? name.ptr[i - 1] : 0;
        bool split = words && i && isupper(c) && (islower(prev) || isdigit(prev) ||
                     (isupper(prev) && i + 1 < name.len && islower((unsigned char)name.ptr[i + 1])));
        if (out + split + 1 >= end) cf_die(vala_line(p), "Vala: public C symbol is too long");
        if (split) *out++ = '_';
        *out++ = c == '.' ? '_' : words ? (char)tolower(c) : (char)c;
    }
    *out = 0;
    return out;
}

void vala_api_symbol(VParser *p, const VFunction *fn, const VRecord *record, CfStr name, char *symbol) {
    if (fn && fn->export_name.len) {
        vala_symbol(p, symbol, fn->export_name);
        return;
    }
    char *end = symbol + CF_IDENT_SIZE, *out = symbol;
    CfStr space = fn ? fn->space : record->space;
    if (space.len) out = symbol_word(p, out, end, space, true), out = symbol_word(p, out, end, CF_STR_LIT("_"), false);
    if (record) out = symbol_word(p, out, end, record->name, true), out = symbol_word(p, out, end, CF_STR_LIT("_"), false);
    if (fn && fn->ctor && name.len) out = symbol_word(p, out, end, CF_STR_LIT("new_"), false);
    symbol_word(p, out, end, name.len ? name : CF_STR_LIT("new"), false);
}

static bool callable(VParser *p, const VFunction *fn) {
    if (fn->class_method) return false;
    if (fn->entry || fn->async || fn->variadic || !supported_type(p, fn->result)) return false;
    if (fn->result.array) {
        VType element = vala_array_element(fn->result);
        if (!vala_posix_profile() && vala_types_equal(element, VT(TY_BOOL)))
            return false;
    }
    for (uint8_t i = 0; i < fn->count; i++) {
        const VParam *param = &p->unit->params[fn->params + i];
        if (!supported_type(p, param->type) || vala_native_bool_reference(param)) return false;
        if (param->type.array && param->mode != V_IN && !vala_posix_profile()) {
            VType element = vala_array_element(param->type);
            element.stars--;
            if (vala_types_equal(element, VT(TY_BOOL))) return false;
        }
    }
    return true;
}

static VType native_type(VType type) {
    if (!vala_posix_profile() && vala_types_equal(type, VT(TY_BOOL))) return VT(TY_I32);
    if (type.array) return VP(TY_VOID);
    return type;
}

static unsigned api_type_parameters(VParser *p, const VFunction *fn) {
    return fn->ctor ? p->unit->records[fn->record].type_param_count : 0;
}

static unsigned api_parameter_count(VParser *p, const VFunction *fn) {
    unsigned count = fn->count + api_type_parameters(p, fn) * V_GENERIC_WORDS;
    for (uint8_t i = 0; i < fn->count; i++) count += p->unit->params[fn->params + i].type.array;
    return count;
}

static void emit_wrapper(VParser *p, VFunction *fn, const char *name) {
    unsigned count = api_parameter_count(p, fn) + (fn->receiver && !fn->ctor) +
                     fn->result.array + (fn->error_count != 0);
    if (count > MAX_CALL_ARGS) cf_die(vala_line(p), "Vala: too many exported parameters for '%s'", name);
    uint16_t id = vala_native_core(p, "export", count);
    IPCore *core = p->core = &g_cf.cores[id];
    for (uint16_t i = 0; i < id; i++)
        if (!strcmp(g_cf.cores[i].name, name)) {
            if (i != fn->core && (!fn->contract_core || i != fn->contract_core - 1))
                cf_die(vala_line(p), "Vala: duplicate public C symbol '%s'", name);
            snprintf(g_cf.cores[i].name, sizeof(g_cf.cores[i].name), "__cf_vala_export_body_%u", i);
            g_cf.cores[i].is_static = true;
        }
    strcpy(core->name, name);
    core->is_static = false;
    core->ret_type = vala_abi_type(native_type(fn->result));
    core->start_node = g_cf.node_count;
    p->local_count = 0;
    p->record = fn->record;
    p->space = fn->space;
    p->self = p->result = V_NONE;
    p->error_scope = p->finally_boundary = NULL;
    p->temporaries = NULL;
    p->inside_finally = p->constructor_object = p->class_context = false;
    VFunction wrapper = {.result = fn->result, .errors = fn->errors, .error_count = fn->error_count};
    p->function = &wrapper;
    VExpr args[MAX_CALL_ARGS];
    VExpr metadata[V_MAX_GENERIC_PARAMS * V_GENERIC_WORDS];
    VExpr receiver = vala_value(VT(TY_VOID), V_NONE);
    uint8_t at = 0;
    if (fn->receiver && !fn->ctor) {
        VType type = VT(TY_STRUCT_BASE + fn->record);
        receiver = vala_value(type, vala_read_parameter(p, type));
        g_cf.param_types[core->param_offset + at++] = vala_abi_type(type);
    }
    for (unsigned i = 0; i < api_type_parameters(p, fn) * V_GENERIC_WORDS; i++) {
        VType type = i % V_GENERIC_WORDS == V_GENERIC_TYPE ? vala_gtype() : VP(TY_VOID);
        metadata[i] = vala_value(type, vala_read_parameter(p, type));
        g_cf.param_types[core->param_offset + at++] = vala_abi_type(type);
    }
    for (uint8_t i = 0; i < fn->count; i++) {
        const VParam *param = &p->unit->params[fn->params + i];
        VType type = native_type(param->type);
        args[i] = vala_value(type, vala_read_parameter(p, type));
        args[i].owned_reference = param->owned_value;
        g_cf.param_types[core->param_offset + at++] = vala_abi_type(type);
        if (param->type.array) {
            VType length_type = param->mode == V_IN ? VT(TY_I32) : VP(TY_I32);
            args[i].type = param->type;
            args[i].owned_reference = param->owned_array;
            for (unsigned j = 0; j < param->type.array; j++) {
                args[i].lengths[j] = vala_read_parameter(p, length_type);
                g_cf.param_types[core->param_offset + at++] = vala_abi_type(length_type);
            }
        }
        args[i].argument_mode = param->mode;
        args[i].assignment_out = param->mode == V_OUT;
    }
    uint16_t lengths[V_MAX_ARRAY_RANK];
    for (unsigned i = 0; i < fn->result.array; i++) {
        VType pointer = VP(TY_I32);
        lengths[i] = vala_read_parameter(p, pointer);
        g_cf.param_types[core->param_offset + at++] = vala_abi_type(pointer);
    }
    p->error_out = V_NONE;
    if (fn->error_count) {
        VType error = {.base = TY_VOID, .stars = 2};
        p->error_out = vala_read_parameter(p, error);
        g_cf.param_types[core->param_offset + at++] = vala_abi_type(error);
        VExpr zero = vala_value(fn->result, V_NONE);
        for (unsigned i = 0; i < fn->result.array; i++) zero.lengths[i] = vala_int(p, 0);
        vala_write_array_lengths(p, zero, lengths);
    }
    for (uint8_t i = 0; i < fn->count; i++) {
        const VParam *param = &p->unit->params[fn->params + i];
        if (!vala_types_equal(args[i].type, param->type))
            args[i] = vala_convert(p, args[i], param->type, true);
    }
    VExpr result = fn->ctor ? vala_construct_typed(p, fn->result, fn->body ? fn : NULL,
                                                  args, fn->count, metadata) :
                             vala_call_function(p, fn, receiver, args, fn->count);
    vala_write_array_lengths(p, result, lengths);
    vala_node(p, OP_RET, vala_flags(result.type), 0, result.wire, V_NONE, V_NONE, 0);
    core->end_node = g_cf.node_count;
    core->local_mem_bytes = (core->local_mem_bytes + 15u) & ~15u;
    p->function = NULL;
}

static void print_namespace(FILE *file, CfStr name) {
    if (name.len) fprintf(file, "namespace %.*s {\n", CF_STR_FMT(name));
}

static void gir_type(FILE *file, VParser *p, VType type) {
    const VRecord *record = type_record(p, type);
    fputs("<type name=\"", file);
    if (record && root_object(record)) fputs("GObject.Object", file);
    else if (record) record_name(file, record, true);
    else if (type.base == V_GTYPE) fputs("GType", file);
    else if (type.base == V_TYPE_PARAMETER || (type.stars && type.base == TY_VOID)) fputs("gpointer", file);
    else fputs(primitive[type.base].gir, file);
    fputs("\" c:type=\"", file);
    c_type(file, p, type);
    fputs("\"/>", file);
}

static void gir_array(FILE *file, VParser *p, VType type, unsigned length, bool indirect) {
    if (length == UINT_MAX) fputs("<array zero-terminated=\"1\" c:type=\"", file);
    else fprintf(file, "<array length=\"%u\" zero-terminated=\"0\" c:type=\"", length);
    c_type(file, p, type);
    fputs("\">", file);
    if (indirect) type.stars--;
    gir_type(file, p, vala_array_element(type));
    fputs("</array>", file);
}

static void length_name(FILE *file, const char *prefix, unsigned rank, unsigned dimension) {
    fputs(prefix, file);
    if (rank > 1) fprintf(file, "_%u", dimension + 1);
}

static void gir_function(FILE *file, VParser *p, const VFunction *fn, const char *symbol, CfStr name) {
    bool self = fn->receiver && !fn->ctor;
    const char *kind = fn->ctor ? "constructor" : self ? "method" : "function";
    /* GIR can associate only one array length with a C pointer. */
    unsigned generics = api_type_parameters(p, fn);
    bool introspectable = !generics && fn->result.array <= 1 && fn->result.base != V_TYPE_PARAMETER;
    for (uint8_t i = 0; i < fn->count; i++) {
        VType type = p->unit->params[fn->params + i].type;
        introspectable &= type.array <= 1 && type.base != V_TYPE_PARAMETER;
    }
    fprintf(file, "    <%s name=\"%.*s\" c:identifier=\"%s\"%s%s>\n", kind,
            CF_STR_FMT(name), symbol, fn->error_count ? " throws=\"1\"" : "",
            introspectable ? "" : " introspectable=\"0\"");
    bool owns_result = fn->result.array ? !fn->result.unowned : vala_owns_storage(p, fn->result);
    bool parameters = fn->count || self || fn->result.array || generics;
    fprintf(file, "      <return-value transfer-ownership=\"%s\"%s>",
            owns_result ? "full" : "none",
            fn->result.nullable ? " nullable=\"1\"" : "");
    if (fn->result.array) gir_array(file, p, fn->result, api_parameter_count(p, fn), false);
    else gir_type(file, p, fn->result);
    fputs("</return-value>\n", file);
    if (parameters) fputs("      <parameters>\n", file);
    if (self) {
        fputs("        <instance-parameter name=\"self\" transfer-ownership=\"none\">", file);
        gir_type(file, p, VT(TY_STRUCT_BASE + fn->record));
        fputs("</instance-parameter>\n", file);
    }
    for (unsigned i = 0; i < generics; i++) {
        fprintf(file, "        <parameter name=\"type%u\" transfer-ownership=\"none\">", i);
        gir_type(file, p, vala_gtype());
        fprintf(file, "</parameter>\n"
                      "        <parameter name=\"copy%u\" transfer-ownership=\"none\" scope=\"forever\">"
                      "<type name=\"GObject.BoxedCopyFunc\" c:type=\"GBoxedCopyFunc\"/></parameter>\n"
                      "        <parameter name=\"destroy%u\" transfer-ownership=\"none\" scope=\"forever\">"
                      "<type name=\"GLib.DestroyNotify\" c:type=\"GDestroyNotify\"/></parameter>\n", i, i);
    }
    unsigned index = generics * V_GENERIC_WORDS;
    for (uint8_t i = 0; i < fn->count; i++) {
        const VParam *param = &p->unit->params[fn->params + i];
        VType type = param->type;
        VType value = type;
        if (param->mode != V_IN) value.stars--;
        const char *direction = param->mode == V_OUT ? " direction=\"out\"" :
                                param->mode == V_REF ? " direction=\"inout\"" : "";
        bool transfer = param->owned_array || param->owned_value ||
                        ((param->mode == V_OUT || (param->mode == V_REF && type.array)) && vala_owns_field(p, value));
        fprintf(file, "        <parameter name=\"%.*s\" transfer-ownership=\"%s\"%s%s>",
                CF_STR_FMT(param->name), transfer ? "full" : "none", direction, type.nullable ? " nullable=\"1\"" : "");
        if (type.array) gir_array(file, p, type, index + 1, param->mode != V_IN);
        else gir_type(file, p, type);
        fputs("</parameter>\n", file);
        index++;
        for (unsigned dim = 0; dim < type.array; dim++) {
            char prefix[24];
            snprintf(prefix, sizeof(prefix), "length%u", i);
            fputs("        <parameter name=\"", file);
            length_name(file, prefix, type.array, dim);
            fprintf(file, "\" transfer-ownership=\"none\"%s>", direction);
            gir_type(file, p, param->mode == V_IN ? VT(TY_I32) : VP(TY_I32));
            fputs("</parameter>\n", file);
            index++;
        }
    }
    for (unsigned dim = 0; dim < fn->result.array; dim++) {
        fputs("        <parameter name=\"", file);
        length_name(file, "result_length", fn->result.array, dim);
        fputs("\" direction=\"out\" caller-allocates=\"0\" transfer-ownership=\"none\">", file);
        gir_type(file, p, VP(TY_I32));
        fputs("</parameter>\n", file);
    }
    if (parameters) fputs("      </parameters>\n", file);
    fprintf(file, "    </%s>\n", kind);
}

static void vapi_errors(FILE *file, VParser *p, const VFunction *fn) {
    if (!fn->error_count) return;
    const VErrorSpec *errors = &p->unit->error_specs[fn->errors];
    for (uint32_t i = 0; i < fn->error_count; i++) {
        if (!public_error_domain(&p->unit->records[errors[i].domain])) {
            fputs(" throws GLib.Error", file);
            return;
        }
    }
    bool first = true;
    for (uint32_t i = 0; i < fn->error_count; i++) {
        bool repeated = false;
        for (uint32_t j = 0; j < i; j++) repeated |= errors[j].domain == errors[i].domain;
        if (repeated) continue;
        fputs(first ? " throws " : ", ", file);
        record_name(file, &p->unit->records[errors[i].domain], true);
        first = false;
    }
}

static void emit_function(ApiFiles *files, VParser *p, VFunction *fn, const VRecord *record) {
    char symbol[CF_IDENT_SIZE];
    char accessor[CF_IDENT_SIZE];
    CfStr name = fn->name;
    if (fn->property_accessor) {
        int length = snprintf(accessor, sizeof(accessor), "%s_%.*s", fn->setter ? "set" : "get", CF_STR_FMT(name));
        if (length < 0 || (size_t)length >= sizeof(accessor)) cf_die(vala_line(p), "Vala: property name is too long");
        name = cf_str(accessor, length);
    }
    unsigned count = 0;
    vala_api_symbol(p, fn, record, name, symbol);
    if (!callable(p, fn)) cf_die(vala_line(p), "Vala: unsupported public signature for '%s'", symbol);
    emit_wrapper(p, fn, symbol);

    if (files->header) {
        FILE *file = files->header;
        c_type(file, p, fn->result);
        fprintf(file, " %s(", symbol);
        if (fn->receiver && !fn->ctor) {
            c_type(file, p, VT(TY_STRUCT_BASE + fn->record));
            fputs(" self", file);
            count++;
        }
        for (unsigned i = 0; i < api_type_parameters(p, fn); i++) {
            fprintf(file, "%sGType type%u, GBoxedCopyFunc copy%u, GDestroyNotify destroy%u",
                    count ? ", " : "", i, i, i);
            count += V_GENERIC_WORDS;
        }
        for (uint8_t i = 0; i < fn->count; i++) {
            const VParam *param = &p->unit->params[fn->params + i];
            if (count++) fputs(", ", file);
            VType type = param->type;
            if (type.base == V_TYPE_PARAMETER) type.unowned = !param->owned_value;
            c_type(file, p, type);
            fprintf(file, " arg%u", i);
            for (unsigned dim = 0; dim < param->type.array; dim++) {
                char prefix[24];
                snprintf(prefix, sizeof(prefix), "length%u", i);
                fprintf(file, ", int32_t%s ", param->mode == V_IN ? "" : "*");
                length_name(file, prefix, param->type.array, dim);
            }
        }
        for (unsigned dim = 0; dim < fn->result.array; dim++) {
            fprintf(file, "%sint32_t* ", count++ ? ", " : "");
            length_name(file, "result_length", fn->result.array, dim);
        }
        if (fn->error_count) fprintf(file, "%sGError** error", count++ ? ", " : "");
        if (!count) fputs("void", file);
        fputs(");\n", file);
    }
    if (files->vapi) {
        FILE *file = files->vapi;
        if (!record) print_namespace(file, fn->space);
        fprintf(file, "    [CCode (cname = \"%s\", cheader_filename = \"%s\"%s)]\n    public ",
                symbol, vala_cli.api_name[VALA_HEADER], fn->ctor ? ", has_construct_function = false" : "");
        if (!fn->ctor) {
            if (record && !fn->receiver) fputs("static ", file);
            v_type(file, p, fn->result);
            fprintf(file, " %.*s", CF_STR_FMT(name));
        } else {
            fprintf(file, "%.*s", CF_STR_FMT(record->name));
            if (fn->name.len) fprintf(file, ".%.*s", CF_STR_FMT(fn->name));
        }
        fputs(" (", file);
        for (uint8_t i = 0; i < fn->count; i++) {
            const VParam *param = &p->unit->params[fn->params + i];
            if (i) fputs(", ", file);
            VType type = param->type;
            if (param->mode != V_IN) {
                fputs(param->mode == V_OUT ? "out " : "ref ", file);
                type.stars--;
            }
            if (param->owned_array || param->owned_value) fputs("owned ", file);
            v_type(file, p, type);
            fprintf(file, " arg%u", i);
        }
        fputc(')', file);
        vapi_errors(file, p, fn);
        fputs(";\n", file);
        if (!record && fn->space.len) fputs("}\n", file);
    }
    if (files->gir)
        gir_function(files->gir, p, fn, symbol, name.len ? name : CF_STR_LIT("new"));
}

static FILE *open_api(unsigned kind) {
    const char *path = vala_cli.api_output[kind];
    if (!path) return NULL;
    FILE *file = fopen(path, "w");
    if (!file) cf_die(0, "cannot write Vala metadata '%s'", vala_cli.api_name[kind]);
    return file;
}

static void close_api(FILE *file, unsigned kind) {
    if (!file) return;
    bool ok = !ferror(file);
    if (fclose(file) || !ok) cf_die(0, "cannot write Vala metadata '%s'", vala_cli.api_name[kind]);
}

static void validate_names(ApiFiles *files) {
    const char *header = vala_cli.api_name[VALA_HEADER];
    const char *safe = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.";
    if (header && strspn(header, safe) != strlen(header)) cf_die(0, "invalid generated Vala header name");
    if (!vala_cli.api_output[VALA_GIR]) return;
    const char *name = vala_cli.api_name[VALA_GIR];
    const char *separator = strchr(name, '-');
    const char *extension = strrchr(name, '.');
    if (!separator || separator == name || !extension || strcmp(extension, ".gir") ||
        extension <= separator + 1 || strspn(name, safe) != strlen(name) ||
        strspn(separator + 1, "0123456789.") != strlen(separator + 1) - 3)
        cf_die(0, "Vala GIR output must use a Name-Version.gir filename");
    const char *library = vala_cli.library_file;
    if (strspn(library, safe) != strlen(library)) cf_die(0, "invalid Vala shared library filename for GIR");
    files->space = cf_str(name, separator - name);
    files->version = cf_str(separator + 1, extension - separator - 1);
}

static void check_space(ApiFiles *files, CfStr space) {
    if (files->gir && space.len && !cf_str_eq(files->space, space))
        cf_die(0, "Vala GIR namespace '%.*s' does not match '%.*s'",
               CF_STR_FMT(files->space), CF_STR_FMT(space));
}

static void emit_quark_alias(VParser *p, uint16_t domain, const char *name) {
    for (uint16_t i = 0; i < g_cf.core_count; i++)
        if (!strcmp(g_cf.cores[i].name, name)) cf_die(vala_line(p), "Vala: duplicate quark symbol '%s'", name);
    uint16_t id = vala_native_core(p, "quark_alias", 0);
    IPCore *core = p->core = &g_cf.cores[id];
    strcpy(core->name, name);
    core->is_static = false;
    core->ret_type = vala_abi_type(VT(TY_U32));
    core->start_node = g_cf.node_count;
    VExpr quark = vala_error_quark(p, domain);
    vala_node(p, OP_RET, 0, 0, quark.wire, V_NONE, V_NONE, 0);
    core->end_node = g_cf.node_count;
}

static void emit_enum(ApiFiles *files, VParser *p, uint16_t id) {
    const VRecord *record = &p->unit->records[id];
    check_space(files, record->space);
    if (record->c_name.len) {
        char name[CF_IDENT_SIZE];
        vala_symbol(p, name, record->c_name);
    }
    const char *getter = record->enum_type_core ? g_cf.cores[record->enum_type_core - 1].name : NULL;
    bool flags = record->enum_kind == 2;
    bool error = public_error_domain(record);
    char quark_symbol[CF_IDENT_SIZE];
    if (error) {
        vala_error_quark_symbol(p, record, quark_symbol);
        if (strcmp(quark_symbol, record->error_quark)) emit_quark_alias(p, id, quark_symbol);
    }
    const char *tag = flags ? "bitfield" : "enumeration";
    if (files->header) fputs("typedef enum {\n", files->header);
    if (files->vapi) {
        FILE *file = files->vapi;
        print_namespace(file, record->space);
        fputs("  [CCode (cname = \"", file);
        record_name(file, record, false);
        fprintf(file, "\", cheader_filename = \"%s\"", vala_cli.api_name[VALA_HEADER]);
        if (getter) fprintf(file, ", type_id = \"%s ()\"", getter);
        else fputs(", has_type_id = false", file);
        fputs(")]\n", file);
        if (flags) fputs("  [Flags]\n", file);
        fprintf(file, "  public %s %.*s {\n", error ? "errordomain" : "enum", CF_STR_FMT(record->name));
    }
    if (files->gir) {
        FILE *file = files->gir;
        fprintf(file, "    <%s name=\"%.*s\" c:type=\"", tag, CF_STR_FMT(record->name));
        record_name(file, record, false);
        if (getter) {
            fputs("\" glib:type-name=\"", file);
            record_name(file, record, false);
            fprintf(file, "\" glib:get-type=\"%s", getter);
        }
        if (error) {
            char quark[CF_IDENT_SIZE];
            vala_error_quark_name(p, record, quark);
            fprintf(file, "\" glib:error-domain=\"%s", quark);
        }
        fputs("\">\n", file);
    }
    for (size_t i = 0; i < p->unit->constant_count; i++) {
        const VConstantDecl *entry = &p->unit->constants[i];
        if (entry->record != id) continue;
        char name[CF_IDENT_SIZE];
        vala_enum_member_name(p, name, record, entry);
        long long value = (long long)entry->value.bits;
        if (files->header) fprintf(files->header, "    %s = %lld,\n", name, value);
        if (files->vapi)
            fprintf(files->vapi, "    [CCode (cname = \"%s\")] %.*s = %lld,\n",
                    name, CF_STR_FMT(entry->name), value);
        if (files->gir) {
            fputs("      <member name=\"", files->gir);
            for (size_t j = 0; j < entry->name.len; j++)
                fputc(tolower((unsigned char)entry->name.ptr[j]), files->gir);
            fprintf(files->gir, "\" c:identifier=\"%s\" value=\"%lld\"/>\n", name, value);
        }
    }
    if (files->header) {
        fputs("} ", files->header);
        record_name(files->header, record, false);
        fputs(";\n", files->header);
        if (getter) fprintf(files->header, "GType %s(void);\n", getter);
        if (error) {
            fprintf(files->header, "GQuark %s(void);\n", record->error_quark);
            if (strcmp(quark_symbol, record->error_quark))
                fprintf(files->header, "GQuark %s(void);\n", quark_symbol);
            fputs("#define ", files->header);
            for (size_t j = 0; j < strlen(quark_symbol) - (sizeof("_quark") - 1); j++)
                fputc(toupper((unsigned char)quark_symbol[j]), files->header);
            fprintf(files->header, " (%s())\n", record->error_quark);
        }
    }
    if (files->vapi) {
        fputs("  }\n", files->vapi);
        if (record->space.len) fputs("}\n", files->vapi);
    }
    if (files->gir) fprintf(files->gir, "    </%s>\n", tag);
}

void vala_emit_public_api(VParser *p) {
    ApiFiles files = {0};
    validate_names(&files);
    files.header = open_api(VALA_HEADER);
    files.vapi = open_api(VALA_VAPI);
    files.gir = open_api(VALA_GIR);
    if (files.header) {
        FILE *file = files.header;
        const char *base = vala_cli.api_name[VALA_HEADER];
        char guard[CF_IDENT_SIZE];
        if (strlen(base) >= sizeof(guard)) cf_die(0, "generated Vala header name is too long");
        size_t i = 0;
        for (; base[i]; i++) guard[i] = isalnum((unsigned char)base[i]) ? (char)toupper((unsigned char)base[i]) : '_';
        guard[i] = '\0';
        fprintf(file, "#ifndef CF_VALA_%s\n#define CF_VALA_%s\n\n#include <stdbool.h>\n#include <stdint.h>\n",
                guard, guard);
        if (!vala_posix_profile()) fputs("#include <glib-object.h>\n", file);
        fputs("\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n", file);
    }
    if (files.gir) {
        FILE *file = files.gir;
        fputs("<?xml version=\"1.0\"?>\n"
              "<repository version=\"1.2\" xmlns=\"http://www.gtk.org/introspection/core/1.0\"\n"
              " xmlns:c=\"http://www.gtk.org/introspection/c/1.0\" xmlns:glib=\"http://www.gtk.org/introspection/glib/1.0\">\n",
              file);
        if (!vala_posix_profile()) fputs("  <include name=\"GObject\" version=\"2.0\"/>\n", file);
        if (vala_cli.library_name) fprintf(file, "  <package name=\"%s\"/>\n", vala_cli.library_name);
        if (files.header) fprintf(file, "  <c:include name=\"%s\"/>\n", vala_cli.api_name[VALA_HEADER]);
        fprintf(file, "  <namespace name=\"%.*s\" version=\"%.*s\" shared-library=\"%s\">\n",
                CF_STR_FMT(files.space), CF_STR_FMT(files.version), vala_cli.library_file);
    }
    for (uint16_t i = 0; i < p->unit->record_count; i++)
        if (public_enum(&p->unit->records[i]) || public_error_domain(&p->unit->records[i]))
            emit_enum(&files, p, i);
    for (uint16_t i = 0; i < p->unit->record_count; i++) {
        VRecord *record = &p->unit->records[i];
        if (!public_record(record)) continue;
        check_space(&files, record->space);
        if (files.header) {
            fputs("typedef struct _", files.header);
            record_name(files.header, record, false);
            fputc(' ', files.header);
            record_name(files.header, record, false);
            fputs(";\n", files.header);
        }
    }
    for (uint16_t i = 0; i < p->unit->record_count; i++) {
        VRecord *record = &p->unit->records[i];
        if (!public_record(record)) continue;
        const VRecord *parent = &p->unit->records[record->parent];
        VType base = vala_parent_type(p, vala_record_type(p, i));
        if (!supported_type(p, base))
            cf_die(vala_line(p), "Vala: public metadata requires a supported public GObject parent");
        char symbol[CF_IDENT_SIZE];
        vala_api_symbol(p, NULL, record, CF_STR_LIT("get_type"), symbol);
        IPCore *core = &g_cf.cores[record->type_core];
        for (uint16_t j = 0; j < g_cf.core_count; j++)
            if (!strcmp(g_cf.cores[j].name, symbol)) cf_die(vala_line(p), "Vala: duplicate GType symbol '%s'", symbol);
        strcpy(core->name, symbol);
        core->is_static = false;
        if (files.header) fprintf(files.header, "GType %s(void);\n", symbol);
        if (files.vapi) {
            print_namespace(files.vapi, record->space);
            fprintf(files.vapi, "  [CCode (cname = \"");
            record_name(files.vapi, record, false);
            fprintf(files.vapi, "\", type_id = \"%s ()\", cheader_filename = \"%s\")]\n  public class %.*s",
                    symbol, vala_cli.api_name[VALA_HEADER], CF_STR_FMT(record->name));
            if (record->type_param_count) {
                fputc('<', files.vapi);
                for (unsigned j = 0; j < record->type_param_count; j++)
                    fprintf(files.vapi, "%s%.*s", j ? ", " : "", CF_STR_FMT(record->type_params[j]));
                fputc('>', files.vapi);
            }
            fputs(" : ", files.vapi);
            v_type(files.vapi, p, base);
            fputs(" {\n", files.vapi);
        }
        if (files.gir) {
            fprintf(files.gir, "    <class name=\"%.*s\" c:type=\"", CF_STR_FMT(record->name));
            record_name(files.gir, record, false);
            fprintf(files.gir, "\" glib:get-type=\"%s\" glib:type-name=\"", symbol);
            for (size_t j = 0; j < record->space.len; j++)
                if (record->space.ptr[j] != '.') fputc(record->space.ptr[j], files.gir);
            fprintf(files.gir, "%.*s\" parent=\"", CF_STR_FMT(record->name));
            if (root_object(parent)) fputs("GObject.Object", files.gir);
            else record_name(files.gir, parent, true);
            fputs("\">\n", files.gir);
        }
        bool has_constructor = false;
        for (uint16_t j = 0; j < p->unit->function_count; j++) {
            VFunction *fn = &p->unit->functions[j];
            if (fn->record != i) continue;
            has_constructor |= fn->ctor;
            if (fn->public_api) emit_function(&files, p, fn, record);
        }
        if (!has_constructor && !record->abstract) {
            VFunction fn = {.name = CF_STR_LIT(""), .record = i, .space = record->space,
                            .result = VT(TY_STRUCT_BASE + i), .ctor = true, .core = V_NONE};
            emit_function(&files, p, &fn, record);
        }
        if (files.gir) for (uint32_t j = 0; j < record->field_count; j++) {
            const VField *field = &p->unit->fields[record->first_field + j];
            if (!field->gproperty || !supported_type(p, field->type)) continue;
            const VFunction *getter = field->getter ? &p->unit->functions[field->getter - 1] : NULL;
            const VFunction *setter = field->setter ? &p->unit->functions[field->setter - 1] : NULL;
            fprintf(files.gir, "      <property name=\"");
            for (size_t k = 0; k < field->name.len; k++)
                fputc(field->name.ptr[k] == '_' ? '-' : field->name.ptr[k], files.gir);
            fprintf(files.gir, "\" readable=\"%u\" writable=\"%u\"%s%s>",
                    getter && getter->public_api, setter && setter->public_api,
                    field->construct ? " construct=\"1\"" : "",
                    field->construct_only ? " construct-only=\"1\"" : "");
            if (vala_is_strv(field->type)) gir_array(files.gir, p, field->type, UINT_MAX, false);
            else gir_type(files.gir, p, field->type);
            fputs("</property>\n", files.gir);
        }
        if (files.vapi) {
            fputs("  }\n", files.vapi);
            if (record->space.len) fputs("}\n", files.vapi);
        }
        if (files.gir) fputs("    </class>\n", files.gir);
    }
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        VFunction *fn = &p->unit->functions[i];
        if (fn->record != V_NO_RECORD || !fn->public_api || fn->entry) continue;
        check_space(&files, fn->space);
        emit_function(&files, p, fn, NULL);
    }
    if (files.header) fputs("\n#ifdef __cplusplus\n}\n#endif\n#endif\n", files.header);
    if (files.gir) fputs("  </namespace>\n</repository>\n", files.gir);
    close_api(files.header, VALA_HEADER);
    close_api(files.vapi, VALA_VAPI);
    close_api(files.gir, VALA_GIR);
}
