/* ============================================================================
 * CFabric — Windows x64 COFF relocatable object writer
 *
 * Produces the object form used by `-c` for --target=x86_64-windows.  Code is
 * emitted by the x86-64 backend with its Windows ABI; this file turns the
 * recorded absolute-address fixups into ADDR64 relocations and lays out the
 * three conventional sections plus a COFF symbol/relocation/string table.
 * Cross-TU linking is left to lld-link/clang, which supplies the UCRT.
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COFF_RELOC_ADDR64 0x0001u
#define COFF_MAX_RELOCS   (MAX_NODES + MAX_GLOBALS)

typedef struct {
    char     name[CF_IDENT_SIZE];
    uint32_t value;
    int16_t  section;      /* 1-based; 0 = undefined */
    uint16_t type;
    uint8_t  storage;
    uint8_t  aux;
} CoffSym;

typedef struct {
    uint32_t offset;
    uint32_t symbol;
    uint16_t type;
} CoffReloc;

typedef struct {
    uint32_t virtual_address;
    uint32_t size_of_raw_data;
    uint32_t pointer_to_raw_data;
    uint32_t pointer_to_relocations;
    uint16_t number_of_relocations;
    uint32_t characteristics;
} CoffSection;

static uint8_t *s_string_table;
static size_t   s_string_len, s_string_cap;
static uint32_t s_name_cache_n;
static char     s_name_cache[CF_IDENT_SIZE];
static uint32_t s_name_cache_off;

static void string_table_reset(void) {
    free(s_string_table);
    s_string_table = NULL;
    s_string_len = s_string_cap = 0;
    s_name_cache_n = 0;
    s_name_cache_off = 0;
}

static uint32_t string_table_add(const char *name) {
    size_t n = strlen(name) + 1;
    if (s_string_len + n > s_string_cap) {
        size_t next = s_string_cap ? s_string_cap : 256;
        while (next < s_string_len + n) next *= 2;
        uint8_t *p = realloc(s_string_table, next);
        if (!p) cf_die(0, "cannot grow COFF string table");
        s_string_table = p;
        s_string_cap = next;
    }
    uint32_t off = (uint32_t)s_string_len;
    memcpy(s_string_table + s_string_len, name, n);
    s_string_len += n;
    return off;
}

/* COFF long names store the offset relative to the start of the string table,
 * whose first four bytes are the total size. */
static uint32_t string_table_offset(const char *name) {
    if (s_name_cache_n && !strcmp(s_name_cache, name)) return s_name_cache_off;
    snprintf(s_name_cache, sizeof(s_name_cache), "%s", name);
    s_name_cache_n = 1;
    s_name_cache_off = 4u + string_table_add(name);
    return s_name_cache_off;
}

static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }

static void write_symbol_name(uint8_t *entry, const char *name) {
    size_t n = strlen(name);
    memset(entry, 0, 8);
    if (n <= 8) {
        memcpy(entry, name, n);
    } else {
        put32(entry, 0);
        put32(entry + 4, string_table_offset(name));
    }
}

static uint32_t add_symbol(CoffSym *syms, uint32_t *count, const char *name,
                           uint32_t value, int16_t section, uint16_t type,
                           uint8_t storage) {
    if (*count >= 8192) cf_die(0, "too many COFF symbols");
    CoffSym *s = &syms[(*count)++];
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->value = value;
    s->section = section;
    s->type = type;
    s->storage = storage;
    s->aux = 0;
    return *count - 1;
}

static int find_symbol(const CoffSym *syms, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; i++)
        if (syms[i].section == 0 && !strcmp(syms[i].name, name)) return (int)i;
    return -1;
}

static uint32_t extern_symbol(CoffSym *syms, uint32_t *count, const char *name) {
    int i = find_symbol(syms, *count, name);
    if (i >= 0) return (uint32_t)i;
    return add_symbol(syms, count, name, 0, 0, 0, 2);
}

int cf_coff_x64_write(const char *path) {
    string_table_reset();

    uint32_t text_size = g_cf.jit_len;
    uint32_t rdata_size = g_cf.str_used;
    uint32_t data_size = g_cf.data_used;

    uint8_t *text = calloc(1, text_size ? text_size : 1);
    uint8_t *rdata = calloc(1, rdata_size ? rdata_size : 1);
    uint8_t *data = calloc(1, data_size ? data_size : 1);
    CoffReloc *text_reloc = calloc(COFF_MAX_RELOCS, sizeof(*text_reloc));
    CoffReloc *data_reloc = calloc(COFF_MAX_RELOCS, sizeof(*data_reloc));
    CoffSym *syms = calloc(8192, sizeof(*syms));
    if (!text || !rdata || !data || !text_reloc || !data_reloc || !syms)
        cf_die(0, "cannot allocate COFF buffers");
    if (text_size) memcpy(text, g_cf.jit_buf, text_size);
    if (rdata_size) memcpy(rdata, g_cf.str_pool, rdata_size);
    if (data_size) memcpy(data, g_cf.data_arena, data_size);

    uint32_t sym_count = 0;
    /* Indices 0, 1 and 2 are the section symbols; long-name offsets are added
     * lazily to the string table while symbols are written. */
    add_symbol(syms, &sym_count, ".text", 0, 1, 0, 3);  syms[0].aux = 1;
    add_symbol(syms, &sym_count, ".rdata", 0, 2, 0, 3); syms[1].aux = 1;
    add_symbol(syms, &sym_count, ".data", 0, 3, 0, 3);  syms[2].aux = 1;

    /* Public cores and globals so an external linker can resolve main() and
     * cross-TU data.  Static objects get a private name. */
    char local[CF_IDENT_SIZE];
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        if (!g_cf.cores[c].is_defined) continue;
        const char *name = g_cf.cores[c].name;
        if (g_cf.cores[c].is_static) {
            snprintf(local, sizeof(local), "__cf_s_%u", c);
            name = local;
        }
        add_symbol(syms, &sym_count, name, g_cf.cores[c].jit_offset, 1, 0x20,
                   g_cf.cores[c].is_static ? 3 : 2);
    }
    for (uint32_t g = 0; g < g_cf.global_count; g++) {
        const GlobalVar *gv = &g_cf.globals[g];
        if (gv->replacement) continue;
        const char *name = gv->name;
        if (gv->is_static) {
            snprintf(local, sizeof(local), "__cf_g_%u", g);
            name = local;
        }
        add_symbol(syms, &sym_count, name, gv->data_off, 3, 0,
                   gv->is_static ? 3 : 2);
    }

    uint32_t text_reloc_count = 0;
    uint32_t fix_count = cf_x64_fixup_count();
    for (uint32_t i = 0; i < fix_count; i++) {
        uint32_t off, kind, target;
        cf_x64_fixup_get(i, &off, &kind, &target);
        uint32_t sym = 0;
        uint32_t addend = 0;
        switch (kind) {
        case CF_X64_FIX_ABS_DATA:
            sym = 2; addend = target;   /* .data + offset */
            break;
        case CF_X64_FIX_ABS_STRING:
            sym = 1; addend = target;   /* .rdata + offset */
            break;
        case CF_X64_FIX_ABS_EXTERN:
            if (target >= g_cf.extern_count) continue;
            sym = extern_symbol(syms, &sym_count, g_cf.externs[target].name);
            break;
        case CF_X64_FIX_CORE_ABS64:
            sym = 0;
            addend = (target < g_cf.core_count) ? g_cf.cores[target].jit_offset : 0;
            break;
        default:
            continue;   /* relative branch/fixups are resolved within .text */
        }
        /* COFF relocations cannot encode an addend directly.  The usual
         * convention for section-relative references is a relocation against
         * the section symbol with the addend stored at the relocated site. */
        uint64_t value = addend;
        memcpy(text + off, &value, 8);
        text_reloc[text_reloc_count++] = (CoffReloc){off, sym, COFF_RELOC_ADDR64};
    }

    uint32_t data_reloc_count = 0;
    uint32_t init_count = 0;
    const GlobalInit *inits = cf_global_initializers(&init_count);
    for (uint32_t i = 0; i < init_count; i++) {
        const GlobalInit *init = &inits[i];
        uint32_t width = cf_mem_width(init->mem_kind);
        if (init->data_off + width > data_size) continue;
        if (init->sym_kind == INIT_VALUE) {
            for (uint32_t b = 0; b < width; b++)
                data[init->data_off + b] = (uint8_t)((uint64_t)init->val >> (b * 8));
            continue;
        }
        if (init->sym_kind == INIT_MASKED_BYTE) {
            uint8_t *byte = &data[init->data_off];
            *byte = (uint8_t)((*byte & ~init->sym_id) | init->val);
            continue;
        }
        if (width != 8) continue;
        if (init->data_off + 8 > data_size) continue;
        uint32_t sym = 0;
        uint64_t addend = (uint64_t)init->val;
        switch (init->sym_kind) {
        case INIT_CORE:
            sym = 0;
            addend += (init->sym_id < g_cf.core_count) ? g_cf.cores[init->sym_id].jit_offset : 0;
            break;
        case INIT_GLOBAL:
            sym = 2;
            if (init->sym_id < g_cf.global_count)
                addend += g_cf.globals[init->sym_id].data_off;
            break;
        case INIT_EXTERN:
            if (init->sym_id >= g_cf.extern_count) continue;
            sym = extern_symbol(syms, &sym_count, g_cf.externs[init->sym_id].name);
            break;
        case INIT_STRING:
            sym = 1;
            break;
        case INIT_LABEL:
            sym = 0;
            addend += cf_x64_label_offset(init->sym_id);
            break;
        default:
            continue;
        }
        memset(data + init->data_off, 0, 8);
        memcpy(data + init->data_off, &addend, 8);
        data_reloc[data_reloc_count++] = (CoffReloc){init->data_off, sym, COFF_RELOC_ADDR64};
    }

    uint32_t text_pad = align_up(text_size, 4);
    uint32_t rdata_pad = align_up(rdata_size, 4);
    uint32_t data_pad = align_up(data_size, 4);
    uint32_t text_reloc_off = 20u + 3u * 40u + text_pad + rdata_pad + data_pad;
    uint32_t text_reloc_bytes = text_reloc_count * 10u;
    uint32_t data_reloc_off = text_reloc_off + text_reloc_bytes;
    uint32_t data_reloc_bytes = data_reloc_count * 10u;
    uint32_t symbol_off = align_up(data_reloc_off + data_reloc_bytes, 4);
    if (getenv("CF_COFF_TRACE"))
        fprintf(stderr, "[coff] text=%u rdata=%u data=%u trel=%u drel=%u sym=%u\n",
                text_size, rdata_size, data_size, text_reloc_count, data_reloc_count, symbol_off);

    /* Section symbol aux records become part of the symbol count. */
    uint32_t symbol_entries = sym_count + 3u;
    uint8_t *symbuf = calloc(symbol_entries, 18);
    if (!symbuf) cf_die(0, "cannot allocate COFF symbols");
    uint32_t spos = 0;
    for (uint32_t i = 0; i < sym_count; i++) {
        uint8_t *e = symbuf + spos;
        spos += 18;
        write_symbol_name(e, syms[i].name);
        put32(e + 8, syms[i].value);
        put16(e + 12, (uint16_t)syms[i].section);
        put16(e + 14, syms[i].type);
        e[16] = syms[i].storage;
        e[17] = syms[i].aux;
        if (syms[i].aux) {
            uint8_t *a = symbuf + spos;
            spos += 18;
            uint32_t size = i == 0 ? text_size : i == 1 ? rdata_size : data_size;
            uint32_t nrel = i == 0 ? text_reloc_count : i == 2 ? data_reloc_count : 0;
            put32(a, size);
            put16(a + 4, (uint16_t)nrel);
        }
    }
    uint32_t string_bytes = s_string_len + 4u;

    FILE *f = fopen(path, "wb");
    if (!f) cf_die(0, "cannot create '%s'", path);

    uint8_t hdr[20];
    memset(hdr, 0, sizeof(hdr));
    put16(hdr + 0, 0x8664);             /* IMAGE_FILE_MACHINE_AMD64 */
    put16(hdr + 2, 3);                  /* NumberOfSections */
    put32(hdr + 8, symbol_off);         /* PointerToSymbolTable */
    put32(hdr + 12, symbol_entries);    /* NumberOfSymbols */
    put16(hdr + 16, 0);                 /* SizeOfOptionalHeader */
    put16(hdr + 18, 0);                 /* Characteristics */
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) cf_die(0, "short write to '%s'", path);

    uint32_t raw_off = 20u + 3u * 40u;
    CoffSection sec[3] = {
        {0, text_size, raw_off, text_reloc_count ? text_reloc_off : 0,
         (uint16_t)text_reloc_count, 0x60000020u},
        {0, rdata_size, raw_off + text_pad, 0, 0, 0x40000040u},
        {0, data_size, raw_off + text_pad + rdata_pad,
         data_reloc_count ? data_reloc_off : 0,
         (uint16_t)data_reloc_count, 0xC0000040u},
    };
    const char *names[3] = {".text", ".rdata", ".data"};
    for (int s = 0; s < 3; s++) {
        uint8_t sh[40];
        memset(sh, 0, sizeof(sh));
        size_t nl = strlen(names[s]);
        memcpy(sh, names[s], nl > 8 ? 8 : nl);
        put32(sh + 16, sec[s].size_of_raw_data);
        put32(sh + 20, sec[s].pointer_to_raw_data);
        put32(sh + 24, sec[s].pointer_to_relocations);
        put16(sh + 32, sec[s].number_of_relocations);
        put32(sh + 36, sec[s].characteristics);
        if (fwrite(sh, 1, sizeof(sh), f) != sizeof(sh)) cf_die(0, "short write to '%s'", path);
    }
    if (text_size && fwrite(text, 1, text_size, f) != text_size) cf_die(0, "short write to '%s'", path);
    for (uint32_t i = text_size; i < text_pad; i++) fputc(0, f);
    if (rdata_size && fwrite(rdata, 1, rdata_size, f) != rdata_size) cf_die(0, "short write to '%s'", path);
    for (uint32_t i = rdata_size; i < rdata_pad; i++) fputc(0, f);
    if (data_size && fwrite(data, 1, data_size, f) != data_size) cf_die(0, "short write to '%s'", path);
    for (uint32_t i = data_size; i < data_pad; i++) fputc(0, f);

    for (uint32_t i = 0; i < text_reloc_count; i++) {
        uint8_t r[10];
        uint32_t sym = text_reloc[i].symbol;
        put32(r, text_reloc[i].offset);
        put32(r + 4, sym < 3 ? sym * 2u : sym + 3u);
        put16(r + 8, text_reloc[i].type);
        fwrite(r, 1, sizeof(r), f);
    }
    for (uint32_t i = 0; i < data_reloc_count; i++) {
        uint8_t r[10];
        uint32_t sym = data_reloc[i].symbol;
        put32(r, data_reloc[i].offset);
        put32(r + 4, sym < 3 ? sym * 2u : sym + 3u);
        put16(r + 8, data_reloc[i].type);
        /* .data relocations live in the section header, not after .text. */
        fwrite(r, 1, sizeof(r), f);
    }
    (void)data_reloc_off;

    /* Symbol table.  Section symbols first, each followed by one aux record. */
    long pos = ftell(f);
    while (pos >= 0 && (uint32_t)pos < symbol_off) { fputc(0, f); pos++; }
    if (symbol_entries && fwrite(symbuf, 18, symbol_entries, f) != symbol_entries)
        cf_die(0, "short write to '%s'", path);

    uint8_t st[4];
    put32(st, string_bytes);
    fwrite(st, 1, sizeof(st), f);
    if (s_string_len) fwrite(s_string_table, 1, s_string_len, f);
    if (fclose(f) != 0) cf_die(0, "cannot finish '%s'", path);

    free(text);
    free(rdata);
    free(data);
    free(text_reloc);
    free(data_reloc);
    free(syms);
    free(symbuf);
    string_table_reset();
    return 0;
}
