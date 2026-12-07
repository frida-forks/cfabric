#include "vala.h"

#include <stdlib.h>

enum BindingKind { B_OTHER, B_NAMESPACE, B_CLASS, B_INTERFACE, B_ENUM, B_ERROR, B_METHOD, B_DELEGATE };

typedef struct {
    uint32_t first, signature, end, parameters;
    int parent;
    CfStr name;
    enum BindingKind kind;
    bool usable, selected, required, iterator_bases;
} BindingDeclaration;

typedef struct {
    BindingDeclaration *items;
    size_t count, capacity;
    VUnit *unit;
} BindingIndex;

enum { DEMAND_SOURCE = 1, DEMAND_TYPE = 2, DEMAND_IMPLEMENT = 4, DEMAND_ITERATOR = 8 };
typedef struct {
    CfStr name;
    uint8_t flags;
} DemandName;

typedef struct {
    DemandName *entries;
    size_t capacity, count;
} Demand;

static size_t demand_slot(DemandName *entries, size_t capacity, CfStr name) {
    size_t slot = cf_str_hash(name) & (capacity - 1);
    while (entries[slot].name.len && !cf_str_eq(entries[slot].name, name))
        slot = (slot + 1) & (capacity - 1);
    return slot;
}

static void demand_add(Demand *demand, CfStr name, uint8_t flags) {
    if (!name.len) return;
    if (demand->count * 2 >= demand->capacity) {
        size_t capacity = demand->capacity ? demand->capacity * 2 : 128;
        DemandName *entries = calloc(capacity, sizeof(*entries));
        if (!entries) cf_die(0, "Vala: cannot allocate a binding index");
        for (size_t i = 0; i < demand->capacity; i++) {
            DemandName entry = demand->entries[i];
            if (entry.name.len) entries[demand_slot(entries, capacity, entry.name)] = entry;
        }
        free(demand->entries);
        demand->entries = entries;
        demand->capacity = capacity;
    }
    DemandName *entry = &demand->entries[demand_slot(demand->entries, demand->capacity, name)];
    if (!entry->name.len) {
        entry->name = name;
        demand->count++;
    }
    entry->flags |= flags;
}

static bool demanded(const Demand *demand, CfStr name, uint8_t flags) {
    return demand->capacity && name.len &&
           (demand->entries[demand_slot(demand->entries, demand->capacity, name)].flags & flags);
}

static uint32_t close_group(const VToken *tokens, uint32_t pos, int close) {
    int open = tokens[pos++].kind;
    unsigned depth = 1;
    while (tokens[pos].kind != V_EOF) {
        int kind = tokens[pos++].kind;
        if (kind == open) depth++;
        if (kind == close && !--depth) return pos;
    }
    cf_die(tokens[pos].line, "Vala: unterminated group in binding");
}

static bool binding_modifier(VToken token) {
    static const char *const modifiers[] = {"public", "private", "internal", "protected", "extern",
        "abstract", "sealed", "virtual", "override", "static", "new", "inline", "async"};
    for (size_t i = 0; i < sizeof(modifiers) / sizeof(*modifiers); i++)
        if (vala_word(token, cf_str_cstr(modifiers[i]))) return true;
    return false;
}

static void index_scope(BindingIndex *index, uint32_t first, uint32_t last, int parent) {
    const VToken *tokens = index->unit->tokens;
    for (uint32_t pos = first; pos < last;) {
        if (tokens[pos].kind == ';') {
            pos++;
            continue;
        }
        BindingDeclaration decl = {.first = pos, .parent = parent, .usable = true};
        while (tokens[pos].kind == '[') {
            if (vala_word(tokens[pos + 1], CF_STR_LIT("NoWrapper"))) decl.usable = false;
            pos = close_group(tokens, pos, ']');
        }
        bool async = false;
        while (binding_modifier(tokens[pos])) {
            async |= vala_word(tokens[pos], CF_STR_LIT("async"));
            decl.required |= vala_word(tokens[pos], CF_STR_LIT("abstract"));
            pos++;
        }
        if (vala_word(tokens[pos], CF_STR_LIT("namespace"))) decl.kind = B_NAMESPACE;
        else if (vala_word(tokens[pos], CF_STR_LIT("class"))) decl.kind = B_CLASS;
        else if (vala_word(tokens[pos], CF_STR_LIT("interface"))) decl.kind = B_INTERFACE;
        else if (vala_word(tokens[pos], CF_STR_LIT("enum"))) decl.kind = B_ENUM;
        else if (vala_word(tokens[pos], CF_STR_LIT("errordomain"))) decl.kind = B_ERROR;
        else if (vala_word(tokens[pos], CF_STR_LIT("delegate"))) decl.kind = B_DELEGATE;
        if (decl.kind >= B_NAMESPACE && decl.kind <= B_ERROR) {
            decl.name = tokens[++pos].text;
            if (tokens[pos + 1].kind == '<') decl.usable = false;
            if (decl.kind == B_CLASS &&
                ((parent < 0 && cf_str_eq(decl.name, CF_STR_LIT("string"))) ||
                 (parent >= 0 && cf_str_eq(index->items[parent].name, CF_STR_LIT("GLib")) &&
                  cf_str_eq(decl.name, CF_STR_LIT("Error")))))
                decl.usable = false;
        }
        bool signal = vala_word(tokens[pos], CF_STR_LIT("signal"));
        decl.signature = pos;
        bool arguments = false;
        bool initializer = false;
        bool unsupported = false;
        uint32_t body = 0;
        while (pos < last && tokens[pos].kind != ';') {
            VToken token = tokens[pos];
            if (token.kind == '(') {
                if (!arguments && !initializer && pos > decl.signature && tokens[pos - 1].kind == V_ID) {
                    decl.name = tokens[pos - 1].text;
                    decl.parameters = pos;
                }
                uint32_t close = close_group(tokens, pos, ')');
                if (tokens[pos + 1].kind == V_DOTS) unsupported = true;
                if (signal) {
                    for (uint32_t i = decl.signature + 1; i < pos; i++)
                        if (tokens[i].kind == '[' || tokens[i].kind == '?' ||
                            vala_word(tokens[i], CF_STR_LIT("unowned"))) unsupported = true;
                    for (uint32_t i = pos + 1; i < close; i++)
                        if (tokens[i].kind == '[' || vala_word(tokens[i], CF_STR_LIT("ref")) ||
                            vala_word(tokens[i], CF_STR_LIT("out"))) unsupported = true;
                }
                for (uint32_t i = pos + 1; i < close; i++) {
                    if (tokens[i].kind == '<') unsupported = true;
                    if (async && ((tokens[i].kind == '[' && tokens[i + 1].kind == ']') ||
                                  vala_word(tokens[i], CF_STR_LIT("ref")) ||
                                  vala_word(tokens[i], CF_STR_LIT("out"))))
                        unsupported = true;
                    if (i + 2 < close && vala_word(tokens[i], CF_STR_LIT("array_length_type")) &&
                        tokens[i + 1].kind == '=' && !cf_str_eq(tokens[i + 2].text, CF_STR_LIT("int")) &&
                        !cf_str_eq(tokens[i + 2].text, CF_STR_LIT("gint")))
                        unsupported = true;
                }
                arguments = true;
                pos = close;
            } else if (token.kind == '{') {
                body = pos;
                pos = close_group(tokens, pos, '}');
                if (!initializer) break;
            } else if (token.kind == '[') {
                if (async && tokens[pos + 1].kind == ']') unsupported = true;
                pos = close_group(tokens, pos, ']');
            } else {
                if (token.kind == '=') initializer = true;
                if (token.kind == '<') unsupported = true;
                pos++;
            }
        }
        if (pos == decl.first) cf_die(tokens[pos].line, "Vala: expected a binding declaration");
        if (tokens[pos].kind == ';') pos++;
        if (decl.kind == B_OTHER && arguments && !initializer) decl.kind = B_METHOD;
        if (decl.kind == B_METHOD || decl.kind == B_DELEGATE) decl.usable &= !unsupported && !body;
        if (decl.kind == B_METHOD && parent >= 0 && index->items[parent].kind == B_NAMESPACE) {
            CfStr owner = index->items[parent].name;
            bool glib = cf_str_eq(owner, CF_STR_LIT("GLib"));
            if (((glib || cf_str_eq(owner, CF_STR_LIT("Posix"))) && cf_str_eq(decl.name, CF_STR_LIT("assert"))) ||
                (glib && cf_str_eq(decl.name, CF_STR_LIT("assert_not_reached"))))
                decl.usable = false;
        }
        if (async) decl.required = false;
        decl.end = pos;
        if (body && decl.kind >= B_NAMESPACE && decl.kind <= B_INTERFACE) decl.signature = body;
        int id = (int)index->count;
        index->items = vala_grow(index->items, &index->capacity, sizeof(*index->items), index->count + 1);
        index->items[index->count++] = decl;
        if (body && decl.kind >= B_NAMESPACE && decl.kind <= B_INTERFACE)
            index_scope(index, body + 1, close_group(tokens, body, '}') - 1, id);
    }
}

static void demand_types(Demand *demand, const VToken *tokens, uint32_t first, uint32_t end) {
    for (uint32_t i = first; i < end; i++)
        if (tokens[i].kind == V_ID) demand_add(demand, tokens[i].text, DEMAND_TYPE);
}

static bool supported_owned_parameters(const BindingDeclaration *decl, const VToken *tokens, Demand *delegates) {
    for (uint32_t i = decl->signature; i < decl->end; i++) {
        if (!vala_word(tokens[i], CF_STR_LIT("owned"))) continue;
        uint32_t type = i + 1;
        while (type + 2 < decl->end && tokens[type + 1].kind == '.') type += 2;
        uint32_t suffix = type + 1;
        while (suffix < decl->end && (tokens[suffix].kind == '*' || tokens[suffix].kind == '?')) suffix++;
        bool array = suffix + 1 < decl->end && tokens[suffix].kind == '[' && tokens[suffix + 1].kind == ']';
        if (!array && !demanded(delegates, tokens[type].text, DEMAND_TYPE)) return false;
        i = type;
    }
    return true;
}

static bool iterator_method(CfStr name) {
    return cf_str_eq(name, CF_STR_LIT("next")) || cf_str_eq(name, CF_STR_LIT("get")) ||
           cf_str_eq(name, CF_STR_LIT("next_value"));
}

static void demand_iterator_bases(Demand *demand, const VToken *tokens, BindingDeclaration *decl) {
    uint32_t pos = decl->first;
    while (tokens[pos].kind == '[') pos = close_group(tokens, pos, ']');
    while (pos < decl->signature && tokens[pos].kind != ':') pos++;
    for (pos++; pos < decl->signature; pos++)
        if (tokens[pos].kind == V_ID) demand_add(demand, tokens[pos].text, DEMAND_ITERATOR);
    decl->iterator_bases = true;
}

void vala_project_bindings(VUnit *unit, uint32_t source_end) {
    unit->binding_skip = vala_grow(unit->binding_skip, &unit->binding_skip_capacity,
                                   sizeof(*unit->binding_skip), unit->token_count);
    memset(unit->binding_skip, 0, unit->token_count * sizeof(*unit->binding_skip));
    BindingIndex index = {.unit = unit};
    for (size_t i = 0; i < unit->source_count; i++) {
        const VBindingSource *source = &unit->sources[i];
        if (!source->project) continue;
        uint32_t end = source->first;
        while (unit->tokens[end].kind != V_EOF) end++;
        index_scope(&index, source->first, end, -1);
    }
    if (!index.count) return;
    Demand demand = {0};
    Demand delegates = {0};
    for (size_t i = 0; i < index.count; i++)
        if (index.items[i].kind == B_DELEGATE)
            demand_add(&delegates, index.items[i].name, DEMAND_TYPE);
    for (size_t i = 0; i < index.count; i++)
        if (index.items[i].kind == B_METHOD && index.items[i].usable)
            index.items[i].usable = supported_owned_parameters(&index.items[i], unit->tokens, &delegates);
    free(delegates.entries);
    demand_add(&demand, CF_STR_LIT("Object"), DEMAND_TYPE);
    demand_add(&demand, CF_STR_LIT("GLib"), DEMAND_TYPE);
    bool foreach = false;
    for (uint32_t i = 0; i < source_end; i++) {
        const VToken *token = unit->tokens + i;
        if (token->kind == V_ID) demand_add(&demand, token->text, DEMAND_SOURCE | DEMAND_TYPE);
        foreach |= vala_word(*token, CF_STR_LIT("foreach"));
        if (!vala_word(*token, CF_STR_LIT("class")) || i + 2 >= source_end ||
            token[1].kind != V_ID || token[2].kind != ':') continue;
        for (uint32_t base = i + 3; base < source_end; base++) {
            int kind = unit->tokens[base].kind;
            if (kind == V_ID) demand_add(&demand, unit->tokens[base].text, DEMAND_IMPLEMENT);
            else if (kind != '.' && kind != ',') break;
        }
    }

    bool progress;
    do {
        progress = false;
        for (size_t i = 0; i < index.count; i++) {
            BindingDeclaration *decl = &index.items[i];
            if (decl->selected && !decl->iterator_bases &&
                (decl->kind == B_CLASS || decl->kind == B_INTERFACE) &&
                demanded(&demand, decl->name, DEMAND_ITERATOR)) {
                demand_iterator_bases(&demand, unit->tokens, decl);
                progress = true;
            }
            if (decl->selected || !decl->usable) continue;
            if (decl->parent >= 0 && !index.items[decl->parent].selected) continue;
            if (decl->kind == B_NAMESPACE) {
                if (demanded(&demand, decl->name, DEMAND_TYPE)) {
                    decl->selected = true;
                    progress = true;
                }
                continue;
            }
            if (decl->kind == B_OTHER) continue;
            unsigned flags = decl->kind == B_METHOD ? DEMAND_SOURCE : DEMAND_TYPE;
            bool required = decl->required && decl->kind == B_METHOD && decl->parent >= 0 &&
                index.items[decl->parent].kind == B_INTERFACE &&
                demanded(&demand, index.items[decl->parent].name, DEMAND_IMPLEMENT);
            const BindingDeclaration *owner = decl->parent >= 0 ? &index.items[decl->parent] : NULL;
            bool member = decl->kind == B_METHOD && owner && (owner->kind == B_CLASS || owner->kind == B_INTERFACE);
            bool factory = foreach && member && cf_str_eq(decl->name, CF_STR_LIT("iterator"));
            bool step = member && iterator_method(decl->name) && demanded(&demand, owner->name, DEMAND_ITERATOR);
            if (!required && !factory && !step && !demanded(&demand, decl->name, flags)) continue;
            decl->selected = true;
            progress = true;
            if (factory && decl->parameters > decl->signature + 1) {
                const VToken *result = &unit->tokens[decl->parameters - 2];
                if (result->kind == '?') result--;
                if (result->kind == V_ID) demand_add(&demand, result->text, DEMAND_ITERATOR);
            }
            if (decl->kind != B_ENUM && decl->kind != B_ERROR)
                demand_types(&demand, unit->tokens, decl->first,
                    decl->kind == B_CLASS || decl->kind == B_INTERFACE ? decl->signature : decl->end);
        }
    } while (progress);
    for (size_t i = 0; i < index.count; i++) {
        const BindingDeclaration *decl = &index.items[i];
        if (!decl->selected) unit->binding_skip[decl->first] = decl->end;
    }
    free(demand.entries);
    free(index.items);
}
