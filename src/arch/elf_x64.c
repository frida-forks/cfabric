/* ============================================================================
 * CFabric - x86-64 ELF relocatable object writer
 *
 * Turns the x86-64 backend's absolute-address fixups into R_X86_64_64
 * relocations and lays out .text/.rodata/.data with a symbol table, so the
 * host linker can produce a native Linux x86-64 executable.  The code is
 * emitted for a non-PIE image: every absolute reference is a 64-bit immediate
 * that the linker resolves against a section or symbol.
 * ============================================================================ */
#include "cfabric_ir.h"
#include "cf_elf.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ESYM_MAX 8192

/* Section indices; 0 is the null section. */
enum {
    SEC_NULL = 0, SEC_TEXT, SEC_RODATA, SEC_DATA, SEC_NOTE,
    SEC_RELA_TEXT, SEC_RELA_DATA, SEC_SYMTAB, SEC_STRTAB, SEC_SHSTRTAB, SEC_COUNT
};

typedef struct {
    char     name[CF_IDENT_SIZE];
    uint64_t value;
    uint64_t size;
    uint32_t name_off;
    uint16_t shndx;
    uint8_t  bind;
    uint8_t  type;
    uint8_t  vis;
} ESym;

/* CFabric's SymbolVisibility -> ELF st_other visibility. */
static uint8_t elf_vis(uint8_t v) {
    switch (v) {
    case VIS_HIDDEN:    return STV_HIDDEN;
    case VIS_PROTECTED: return STV_PROTECTED;
    case VIS_INTERNAL:  return STV_INTERNAL;
    default:            return STV_DEFAULT;
    }
}

typedef struct {
    uint8_t *p;
    size_t   len, cap;
} Buf;

static ESym s_syms[ESYM_MAX];
static uint32_t s_nsym;

static void buf_add(Buf *b, const void *p, size_t n) {
    if (b->len + n > b->cap) {
        size_t next = b->cap ? b->cap : 256;
        while (next < b->len + n) next *= 2;
        uint8_t *q = realloc(b->p, next);
        if (!q) cf_die(0, "cannot grow ELF string table");
        b->p = q;
        b->cap = next;
    }
    memcpy(b->p + b->len, p, n);
    b->len += n;
}

static uint32_t str_add(Buf *b, const char *s) {
    uint32_t off = (uint32_t)b->len;
    buf_add(b, s, strlen(s) + 1);
    return off;
}

static uint32_t add_sym(const char *name, uint64_t value, uint16_t shndx,
                        uint8_t bind, uint8_t type) {
    if (s_nsym >= ESYM_MAX) cf_die(0, "too many ELF symbols");
    ESym *s = &s_syms[s_nsym];
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->value = value;
    s->size  = 0;
    s->shndx = shndx;
    s->bind  = bind;
    s->type  = type;
    s->vis   = STV_DEFAULT;
    s->name_off = 0;
    return s_nsym++;
}

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1u) & ~(a - 1u); }

static void write_zeros(FILE *out, uint64_t n) {
    static const uint8_t zero[64];
    while (n) {
        size_t chunk = n < sizeof(zero) ? (size_t)n : sizeof(zero);
        if (fwrite(zero, 1, chunk, out) != chunk) cf_die(0, "short write to ELF object");
        n -= chunk;
    }
}

bool cf_x64_write_elf(FILE *out) {
    uint32_t text_size   = g_cf.jit_len;
    uint32_t rodata_size = g_cf.str_used;
    uint32_t data_size   = g_cf.data_used;

    uint8_t *text   = calloc(1, text_size ? text_size : 1);
    uint8_t *rodata = calloc(1, rodata_size ? rodata_size : 1);
    uint8_t *data   = calloc(1, data_size ? data_size : 1);
    Elf64_Rela *rel_text = calloc((size_t)MAX_NODES + MAX_GLOBALS, sizeof(*rel_text));
    Elf64_Rela *rel_data = calloc((size_t)MAX_NODES + MAX_GLOBALS, sizeof(*rel_data));
    uint32_t *core_sym = calloc(g_cf.core_count ? g_cf.core_count : 1, sizeof(*core_sym));
    uint32_t *glob_sym = calloc(g_cf.global_count ? g_cf.global_count : 1, sizeof(*glob_sym));
    uint32_t *ext_sym  = calloc(g_cf.extern_count ? g_cf.extern_count : 1, sizeof(*ext_sym));
    if (!text || !rodata || !data || !rel_text || !rel_data || !core_sym || !glob_sym || !ext_sym)
        cf_die(0, "cannot allocate ELF buffers");
    if (text_size)   memcpy(text, g_cf.jit_buf, text_size);
    if (rodata_size) memcpy(rodata, g_cf.str_pool, rodata_size);
    if (data_size)   memcpy(data, g_cf.data_arena, data_size);

    /* ---- Symbols: null, section symbols, locals, globals, externs ---- */
    s_nsym = 0;
    add_sym("", 0, SHN_UNDEF, STB_LOCAL, STT_NOTYPE);           /* 0 */
    uint32_t sym_text   = add_sym("", 0, SEC_TEXT,   STB_LOCAL, STT_SECTION);
    uint32_t sym_rodata = add_sym("", 0, SEC_RODATA, STB_LOCAL, STT_SECTION);
    uint32_t sym_data   = add_sym("", 0, SEC_DATA,   STB_LOCAL, STT_SECTION);

    char local[CF_IDENT_SIZE];
    uint32_t first_global = 0;
    for (int pass = 0; pass < 2; pass++) {
        bool want_static = pass == 0;   /* locals must all precede globals */
        if (pass == 1) first_global = s_nsym;   /* index of the first global */
        for (uint32_t c = 0; c < g_cf.core_count; c++) {
            const IPCore *core = &g_cf.cores[c];
            if (!core->is_defined || core->is_static != want_static) continue;
            const char *name = core->name;
            if (core->is_static) {
                snprintf(local, sizeof(local), "__cf_s_%u", c);
                name = local;
            }
            core_sym[c] = add_sym(name, core->jit_offset, SEC_TEXT,
                                  core->is_static ? STB_LOCAL : STB_GLOBAL, STT_FUNC);
            s_syms[core_sym[c]].vis = elf_vis(core->visibility);
        }
        for (uint32_t g = 0; g < g_cf.global_count; g++) {
            const GlobalVar *gv = &g_cf.globals[g];
            if (gv->replacement || gv->is_static != want_static) continue;
            const char *name = gv->name;
            if (gv->is_static) {
                snprintf(local, sizeof(local), "__cf_g_%u", g);
                name = local;
            }
            glob_sym[g] = add_sym(name, gv->data_off, SEC_DATA,
                                  gv->is_static ? STB_LOCAL : STB_GLOBAL, STT_OBJECT);
            s_syms[glob_sym[g]].size = gv->byte_size;   /* needed by copy relocations */
            s_syms[glob_sym[g]].vis  = elf_vis(gv->visibility);
        }
    }
    for (uint32_t e = 0; e < g_cf.extern_count; e++) {
        const ExternFn *ef = &g_cf.externs[e];
        ext_sym[e] = add_sym(ef->name, 0, SHN_UNDEF, STB_GLOBAL,
                            ef->is_var ? STT_OBJECT : STT_FUNC);
        s_syms[ext_sym[e]].vis = elf_vis(ef->visibility);
    }

    /* ---- .rela.text from the x86-64 absolute fixups ---- */
    uint32_t ntext_rel = 0;
    for (uint32_t i = 0; i < cf_x64_fixup_count(); i++) {
        uint32_t off, kind, target;
        cf_x64_fixup_get(i, &off, &kind, &target);
        uint32_t sym, type = R_X86_64_64, width = 8;
        int64_t addend;
        switch (kind) {
        case CF_X64_FIX_ABS_DATA:   sym = sym_data;   addend = (int64_t)target; break;
        case CF_X64_FIX_ABS_STRING: sym = sym_rodata; addend = (int64_t)target; break;
        case CF_X64_FIX_ABS_EXTERN:
            if (target >= g_cf.extern_count) continue;
            sym = ext_sym[target]; addend = 0;
            break;
        case CF_X64_FIX_CORE_ABS64:
            if (target >= g_cf.core_count || !g_cf.cores[target].is_defined) continue;
            sym = core_sym[target]; addend = 0;
            break;
        /* PIC forms: PC-relative displacement fields (4 bytes).  The addend is
         * -4 because the CPU adds the displacement to the end of the field. */
        case CF_X64_FIX_PC_DATA:
            sym = sym_data; addend = (int64_t)target - 4; type = R_X86_64_PC32; width = 4;
            break;
        case CF_X64_FIX_PC_STRING:
            sym = sym_rodata; addend = (int64_t)target - 4; type = R_X86_64_PC32; width = 4;
            break;
        case CF_X64_FIX_GOT_GLOBAL:
            if (target >= g_cf.global_count || !glob_sym[target]) continue;
            sym = glob_sym[target]; addend = -4; type = R_X86_64_GOTPCREL; width = 4;
            break;
        case CF_X64_FIX_GOT_CORE:
            if (target >= g_cf.core_count || !g_cf.cores[target].is_defined) continue;
            sym = core_sym[target]; addend = -4; type = R_X86_64_GOTPCREL; width = 4;
            break;
        case CF_X64_FIX_GOT_EXTERN:
            if (target >= g_cf.extern_count) continue;
            sym = ext_sym[target]; addend = -4; type = R_X86_64_GOTPCREL; width = 4;
            break;
        case CF_X64_FIX_PLT_CORE:
            if (target >= g_cf.core_count || !g_cf.cores[target].is_defined) continue;
            sym = core_sym[target]; addend = -4; type = R_X86_64_PLT32; width = 4;
            break;
        default:
            continue;   /* relative branches, labels and the FP pool are in-section */
        }
        if ((uint64_t)off + width > text_size) continue;
        memset(text + off, 0, width);
        rel_text[ntext_rel++] = (Elf64_Rela){off, ELF64_R_INFO(sym, type), addend};
    }

    /* ---- .rela.data from global pointer initializers ---- */
    uint32_t ndata_rel = 0;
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
        uint32_t sym;
        uint64_t addend = (uint64_t)init->val;
        switch (init->sym_kind) {
        case INIT_CORE:
            if (init->sym_id < g_cf.core_count && g_cf.cores[init->sym_id].is_defined)
                sym = core_sym[init->sym_id];
            else {
                sym = sym_text;
                addend += (init->sym_id < g_cf.core_count) ? g_cf.cores[init->sym_id].jit_offset : 0;
            }
            break;
        case INIT_GLOBAL:
            if (init->sym_id >= g_cf.global_count) continue;
            /* Section + offset stays valid even for a replaced (aliased) global. */
            sym = sym_data;
            addend += g_cf.globals[init->sym_id].data_off;
            break;
        case INIT_EXTERN:
            if (init->sym_id >= g_cf.extern_count) continue;
            sym = ext_sym[init->sym_id];
            break;
        case INIT_STRING:
            sym = sym_rodata;
            break;
        case INIT_LABEL:
            sym = sym_text;
            addend += cf_x64_label_offset(init->sym_id);
            break;
        default:
            continue;
        }
        memset(data + init->data_off, 0, 8);
        memcpy(data + init->data_off, &addend, 8);
        rel_data[ndata_rel++] = (Elf64_Rela){init->data_off, ELF64_R_INFO(sym, R_X86_64_64),
                                            (int64_t)addend};
    }

    /* ---- String tables ---- */
    Buf strtab = {0}, shstrtab = {0};
    buf_add(&strtab, "", 1);   /* index 0 is the empty name */
    for (uint32_t i = 0; i < s_nsym; i++)
        if (s_syms[i].name[0]) s_syms[i].name_off = str_add(&strtab, s_syms[i].name);

    const char *sec_names[SEC_COUNT] = {
        "", ".text", ".rodata", ".data", ".note.GNU-stack",
        ".rela.text", ".rela.data", ".symtab", ".strtab", ".shstrtab"
    };
    uint32_t sec_name_off[SEC_COUNT];
    buf_add(&shstrtab, "", 1);
    for (int i = 1; i < SEC_COUNT; i++) sec_name_off[i] = str_add(&shstrtab, sec_names[i]);

    /* ---- Layout ---- */
    uint64_t off = sizeof(Elf64_Ehdr);
    uint64_t text_off = align_up(off, 16);   off = text_off + text_size;
    uint64_t rodata_off = align_up(off, 8);  off = rodata_off + rodata_size;
    uint64_t data_off = align_up(off, 8);    off = data_off + data_size;
    uint64_t note_off = off;
    uint64_t rela_text_off = align_up(off, 8); off = rela_text_off + (uint64_t)ntext_rel * sizeof(Elf64_Rela);
    uint64_t rela_data_off = align_up(off, 8); off = rela_data_off + (uint64_t)ndata_rel * sizeof(Elf64_Rela);
    uint64_t symtab_off = align_up(off, 8);  off = symtab_off + (uint64_t)s_nsym * sizeof(Elf64_Sym);
    uint64_t strtab_off = off;               off = strtab_off + strtab.len;
    uint64_t shstrtab_off = off;             off = shstrtab_off + shstrtab.len;
    uint64_t shoff = align_up(off, 8);

    Elf64_Ehdr eh;
    memset(&eh, 0, sizeof(eh));
    eh.e_ident[EI_MAG0] = ELFMAG0;
    eh.e_ident[EI_MAG1] = ELFMAG1;
    eh.e_ident[EI_MAG2] = ELFMAG2;
    eh.e_ident[EI_MAG3] = ELFMAG3;
    eh.e_ident[EI_CLASS] = ELFCLASS64;
    eh.e_ident[EI_DATA] = ELFDATA2LSB;
    eh.e_ident[EI_VERSION] = EV_CURRENT;
    eh.e_ident[EI_OSABI] = ELFOSABI_NONE;
    eh.e_type = ET_REL;
    eh.e_machine = EM_X86_64;
    eh.e_version = EV_CURRENT;
    eh.e_shoff = shoff;
    eh.e_ehsize = sizeof(Elf64_Ehdr);
    eh.e_shentsize = sizeof(Elf64_Shdr);
    eh.e_shnum = SEC_COUNT;
    eh.e_shstrndx = SEC_SHSTRTAB;

    if (fwrite(&eh, sizeof(eh), 1, out) != 1) cf_die(0, "short write to ELF object");
    write_zeros(out, text_off - sizeof(eh));
    if (text_size)   fwrite(text, 1, text_size, out);
    write_zeros(out, rodata_off - (text_off + text_size));
    if (rodata_size) fwrite(rodata, 1, rodata_size, out);
    write_zeros(out, data_off - (rodata_off + rodata_size));
    if (data_size)   fwrite(data, 1, data_size, out);
    write_zeros(out, rela_text_off - (data_off + data_size));
    if (ntext_rel)   fwrite(rel_text, sizeof(Elf64_Rela), ntext_rel, out);
    write_zeros(out, rela_data_off - (rela_text_off + (uint64_t)ntext_rel * sizeof(Elf64_Rela)));
    if (ndata_rel)   fwrite(rel_data, sizeof(Elf64_Rela), ndata_rel, out);
    write_zeros(out, symtab_off - (rela_data_off + (uint64_t)ndata_rel * sizeof(Elf64_Rela)));
    for (uint32_t i = 0; i < s_nsym; i++) {
        Elf64_Sym s;
        memset(&s, 0, sizeof(s));
        s.st_name  = s_syms[i].name_off;
        s.st_info  = ELF64_ST_INFO(s_syms[i].bind, s_syms[i].type);
        s.st_shndx = s_syms[i].shndx;
        s.st_value = s_syms[i].value;
        s.st_size  = s_syms[i].size;
        s.st_other = s_syms[i].vis;
        fwrite(&s, sizeof(s), 1, out);
    }
    if (strtab.len)   fwrite(strtab.p, 1, strtab.len, out);
    if (shstrtab.len) fwrite(shstrtab.p, 1, shstrtab.len, out);
    write_zeros(out, shoff - (shstrtab_off + shstrtab.len));

    Elf64_Shdr sh[SEC_COUNT];
    memset(sh, 0, sizeof(sh));
    sh[SEC_TEXT].sh_name = sec_name_off[SEC_TEXT];
    sh[SEC_TEXT].sh_type = SHT_PROGBITS;
    sh[SEC_TEXT].sh_flags = SHF_ALLOC | SHF_EXECINSTR;
    sh[SEC_TEXT].sh_offset = text_off;
    sh[SEC_TEXT].sh_size = text_size;
    sh[SEC_TEXT].sh_addralign = 16;
    sh[SEC_RODATA].sh_name = sec_name_off[SEC_RODATA];
    sh[SEC_RODATA].sh_type = SHT_PROGBITS;
    sh[SEC_RODATA].sh_flags = SHF_ALLOC;
    sh[SEC_RODATA].sh_offset = rodata_off;
    sh[SEC_RODATA].sh_size = rodata_size;
    sh[SEC_RODATA].sh_addralign = 8;
    sh[SEC_DATA].sh_name = sec_name_off[SEC_DATA];
    sh[SEC_DATA].sh_type = SHT_PROGBITS;
    sh[SEC_DATA].sh_flags = SHF_ALLOC | SHF_WRITE;
    sh[SEC_DATA].sh_offset = data_off;
    sh[SEC_DATA].sh_size = data_size;
    sh[SEC_DATA].sh_addralign = 8;
    sh[SEC_NOTE].sh_name = sec_name_off[SEC_NOTE];
    sh[SEC_NOTE].sh_type = SHT_PROGBITS;
    sh[SEC_NOTE].sh_offset = note_off;
    sh[SEC_NOTE].sh_addralign = 1;
    sh[SEC_RELA_TEXT].sh_name = sec_name_off[SEC_RELA_TEXT];
    sh[SEC_RELA_TEXT].sh_type = SHT_RELA;
    sh[SEC_RELA_TEXT].sh_flags = SHF_INFO_LINK;
    sh[SEC_RELA_TEXT].sh_offset = rela_text_off;
    sh[SEC_RELA_TEXT].sh_size = (uint64_t)ntext_rel * sizeof(Elf64_Rela);
    sh[SEC_RELA_TEXT].sh_link = SEC_SYMTAB;
    sh[SEC_RELA_TEXT].sh_info = SEC_TEXT;
    sh[SEC_RELA_TEXT].sh_addralign = 8;
    sh[SEC_RELA_TEXT].sh_entsize = sizeof(Elf64_Rela);
    sh[SEC_RELA_DATA].sh_name = sec_name_off[SEC_RELA_DATA];
    sh[SEC_RELA_DATA].sh_type = SHT_RELA;
    sh[SEC_RELA_DATA].sh_flags = SHF_INFO_LINK;
    sh[SEC_RELA_DATA].sh_offset = rela_data_off;
    sh[SEC_RELA_DATA].sh_size = (uint64_t)ndata_rel * sizeof(Elf64_Rela);
    sh[SEC_RELA_DATA].sh_link = SEC_SYMTAB;
    sh[SEC_RELA_DATA].sh_info = SEC_DATA;
    sh[SEC_RELA_DATA].sh_addralign = 8;
    sh[SEC_RELA_DATA].sh_entsize = sizeof(Elf64_Rela);
    sh[SEC_SYMTAB].sh_name = sec_name_off[SEC_SYMTAB];
    sh[SEC_SYMTAB].sh_type = SHT_SYMTAB;
    sh[SEC_SYMTAB].sh_offset = symtab_off;
    sh[SEC_SYMTAB].sh_size = (uint64_t)s_nsym * sizeof(Elf64_Sym);
    sh[SEC_SYMTAB].sh_link = SEC_STRTAB;
    sh[SEC_SYMTAB].sh_info = first_global;
    sh[SEC_SYMTAB].sh_addralign = 8;
    sh[SEC_SYMTAB].sh_entsize = sizeof(Elf64_Sym);
    sh[SEC_STRTAB].sh_name = sec_name_off[SEC_STRTAB];
    sh[SEC_STRTAB].sh_type = SHT_STRTAB;
    sh[SEC_STRTAB].sh_offset = strtab_off;
    sh[SEC_STRTAB].sh_size = strtab.len;
    sh[SEC_STRTAB].sh_addralign = 1;
    sh[SEC_SHSTRTAB].sh_name = sec_name_off[SEC_SHSTRTAB];
    sh[SEC_SHSTRTAB].sh_type = SHT_STRTAB;
    sh[SEC_SHSTRTAB].sh_offset = shstrtab_off;
    sh[SEC_SHSTRTAB].sh_size = shstrtab.len;
    sh[SEC_SHSTRTAB].sh_addralign = 1;
    if (fwrite(sh, sizeof(sh), 1, out) != 1) cf_die(0, "short write to ELF object");

    free(text);
    free(rodata);
    free(data);
    free(rel_text);
    free(rel_data);
    free(core_sym);
    free(glob_sym);
    free(ext_sym);
    free(strtab.p);
    free(shstrtab.p);
    return true;
}
