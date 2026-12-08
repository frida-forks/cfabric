/* Native Linux ARM64 objects use the emitter's machine code and fixups. */
#ifdef __APPLE__
#include "cf_elf.h"
#else
#include <elf.h>
#endif

enum {
    E_NULL, E_TEXT, E_RODATA, E_DATA, E_BSS, E_INIT, E_STACK,
    E_RELA_TEXT, E_RELA_DATA, E_RELA_INIT, E_SYMTAB, E_STRTAB, E_SHSTRTAB, E_COUNT
};

typedef struct {
    Elf64_Shdr header;
    void *data;
    size_t capacity;
} ArmElfSection;

typedef struct {
    ArmElfSection sections[E_COUNT];
    Elf64_Sym *symbols;
    uint32_t *index;
    size_t index_capacity;
    uint32_t symbol_count;
    unsigned current;
} ArmElfObject;

static void elf_append(ArmElfSection *section, const void *data, size_t size) {
    size_t offset = section->header.sh_size;
    section->header.sh_size += size;
    if (!size || section->header.sh_type == SHT_NOBITS) return;
    section->data = object_reserve(section->data, &section->capacity, offset + size, 1);
    char *dest = (char *)section->data + offset;
    if (data) memcpy(dest, data, size);
    else memset(dest, 0, size);
}

static uint32_t elf_string(ArmElfSection *section, const char *name) {
    uint32_t offset = (uint32_t)section->header.sh_size;
    elf_append(section, name, strlen(name) + 1);
    return offset;
}

static uint32_t elf_symbol(ArmElfObject *obj, const char *name) {
    ArmElfSection *strings = &obj->sections[E_STRTAB];
    size_t slot = cf_str_hash(cf_str_cstr(name)) & (obj->index_capacity - 1);
    while (obj->index[slot]) {
        uint32_t id = obj->index[slot];
        if (!strcmp((const char *)strings->data + obj->symbols[id].st_name, name)) return id;
        slot = (slot + 1) & (obj->index_capacity - 1);
    }
    uint32_t id = obj->symbol_count++;
    if (id >= obj->index_capacity / 2) cf_die(0, "too many ELF symbols");
    obj->index[slot] = id;
    obj->symbols[id] = (Elf64_Sym){ .st_name = elf_string(strings, name),
                                   .st_info = ELF64_ST_INFO(STB_GLOBAL, STT_NOTYPE) };
    return id;
}

static unsigned elf_visibility(uint8_t visibility) {
    switch (visibility) {
    case VIS_HIDDEN: return STV_HIDDEN;
    case VIS_PROTECTED: return STV_PROTECTED;
    case VIS_INTERNAL: return STV_INTERNAL;
    default: return STV_DEFAULT;
    }
}

static void elf_define(ArmElfObject *obj, const char *name, unsigned section, unsigned binding,
                       unsigned type, uint8_t visibility, uint64_t value, uint64_t size) {
    Elf64_Sym *sym = &obj->symbols[elf_symbol(obj, name)];
    sym->st_shndx = (Elf64_Section)section;
    sym->st_info = ELF64_ST_INFO(binding, type);
    sym->st_other = (unsigned char)elf_visibility(visibility);
    sym->st_value = value;
    sym->st_size = size;
}

static uint32_t elf_reference(ArmElfObject *obj, ArmSymbolRef target) {
    uint32_t id = elf_symbol(obj, target.name);
    Elf64_Sym *sym = &obj->symbols[id];
    if (target.external && sym->st_shndx == SHN_UNDEF) {
        if (target.external->visibility > VIS_DEFAULT)
            sym->st_other = (unsigned char)elf_visibility(target.external->visibility);
        if (target.external->weak_undefined)
            sym->st_info = ELF64_ST_INFO(STB_WEAK, STT_NOTYPE);
    }
    return id;
}

static void elf_reloc(ArmElfSection *section, uint64_t offset, uint32_t symbol,
                      unsigned type, int64_t addend) {
    Elf64_Rela reloc = { .r_offset = offset, .r_info = ELF64_R_INFO(symbol, type), .r_addend = addend };
    elf_append(section, &reloc, sizeof(reloc));
}

static void elf_code_relocs(ArmElfObject *obj) {
    ArmElfSection *relocs = &obj->sections[E_RELA_TEXT];
    for (uint32_t i = 0; i < s_reloc_count; i++) {
        const ArmReloc *reloc = &s_relocs[i];
        char local[32];
        bool got;
        ArmSymbolRef target = arm_reloc_symbol(reloc, local, &got);
        uint32_t id = elf_reference(obj, target), offset = reloc->offset;
        if (reloc->kind == RELOC_CALL || reloc->kind == RELOC_CALL_EXTERN) {
            elf_reloc(relocs, offset, id, R_AARCH64_CALL26, target.addend);
            continue;
        }
        if (reloc->kind == RELOC_GLOBAL_LDST) {
            static const unsigned ldst_types[4] = {
                R_AARCH64_LDST8_ABS_LO12_NC, R_AARCH64_LDST16_ABS_LO12_NC,
                R_AARCH64_LDST32_ABS_LO12_NC, R_AARCH64_LDST64_ABS_LO12_NC,
            };
            elf_reloc(relocs, offset, id, R_AARCH64_ADR_PREL_PG_HI21, target.addend);
            elf_reloc(relocs, offset + 4, id, ldst_types[reloc->reg & 3u], target.addend);
            continue;
        }
        if (got) {
            uint32_t rd = reloc->reg;
            uint32_t instruction = 0xF9400000u | (rd << 5) | rd;
            memcpy(g_cf.jit_buf + offset + 4, &instruction, sizeof(instruction));
        }
        elf_reloc(relocs, offset, id, got ? R_AARCH64_ADR_GOT_PAGE : R_AARCH64_ADR_PREL_PG_HI21, target.addend);
        elf_reloc(relocs, offset + 4, id, got ? R_AARCH64_LD64_GOT_LO12_NC : R_AARCH64_ADD_ABS_LO12_NC, target.addend);
    }
}

static void elf_global_begin(void *ctx, const GlobalVar *var, bool initialized) {
    ArmElfObject *obj = ctx;
    unsigned section = initialized ? E_DATA : E_BSS;
    obj->current = section;
    ArmElfSection *out = &obj->sections[section];
    unsigned align = var->alignment ? var->alignment : cf_type_align(var->type);
    if (align > out->header.sh_addralign) out->header.sh_addralign = align;
    elf_append(out, NULL, (0u - out->header.sh_size) & (align - 1));
    char local[32];
    const char *prefix;
    const char *name = object_global_name((uint32_t)(var - g_cf.globals), local, &prefix);
    elf_define(obj, name, section, var->is_static ? STB_LOCAL : var->weak ? STB_WEAK : STB_GLOBAL,
               STT_OBJECT, var->visibility, out->header.sh_size, var->byte_size);
}

static void elf_global_zeros(void *ctx, uint32_t count) {
    ArmElfObject *obj = ctx;
    elf_append(&obj->sections[obj->current], NULL, count);
}

static void elf_global_bytes(void *ctx, const uint8_t *bytes, uint32_t count) {
    ArmElfObject *obj = ctx;
    elf_append(&obj->sections[obj->current], bytes, count);
}

static void elf_global_pointer(void *ctx, const GlobalInit *init) {
    ArmElfObject *obj = ctx;
    char local[32];
    ArmSymbolRef target = pointer_init_symbol(init, local);
    uint32_t id = elf_reference(obj, target);
    ArmElfSection *data = &obj->sections[E_DATA];
    elf_reloc(&obj->sections[E_RELA_DATA], data->header.sh_size, id, R_AARCH64_ABS64, target.addend);
    elf_append(data, NULL, sizeof(uint64_t));
}

static void elf_global_static_bss(void *ctx, uint32_t size) {
    ArmElfObject *obj = ctx;
    ArmElfSection *out = &obj->sections[E_BSS];
    if (16u > out->header.sh_addralign) out->header.sh_addralign = 16u;
    elf_append(out, NULL, (0u - out->header.sh_size) & 15u);
    elf_define(obj, ARM_ASM_LOCAL "cf_static_bss", E_BSS, STB_LOCAL,
               STT_OBJECT, VIS_DEFAULT, out->header.sh_size, size);
    elf_append(out, NULL, size);
}

static const ArmGlobalWriter elf_global_writer = {
    elf_global_begin, elf_global_zeros, elf_global_bytes, elf_global_pointer, NULL,
    elf_global_static_bss,
};

static void elf_finish_symbols(ArmElfObject *obj) {
    ArmElfSection *out = &obj->sections[E_SYMTAB];
    uint32_t *remap = obj->index;
    uint32_t index = 0;
    for (unsigned pass = 0; pass < 2; pass++) {
        for (uint32_t id = 0; id < obj->symbol_count; id++) {
            const Elf64_Sym *sym = &obj->symbols[id];
            if ((ELF64_ST_BIND(sym->st_info) == STB_LOCAL) != (pass == 0)) continue;
            remap[id] = index++;
            elf_append(out, sym, sizeof(*sym));
        }
        if (pass == 0) out->header.sh_info = index;
    }
    for (unsigned i = E_RELA_TEXT; i <= E_RELA_INIT; i++) {
        ArmElfSection *section = &obj->sections[i];
        Elf64_Rela *relocs = section->data;
        size_t count = section->header.sh_size / sizeof(*relocs);
        for (size_t j = 0; j < count; j++) {
            uint32_t old = ELF64_R_SYM(relocs[j].r_info);
            relocs[j].r_info = ELF64_R_INFO(remap[old], ELF64_R_TYPE(relocs[j].r_info));
        }
    }
}

static uint8_t g_elf_osabi = ELFOSABI_NONE;

static bool elf_write(FILE *out, ArmElfObject *obj) {
    Elf64_Ehdr header = {
        .e_ident = { ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELFCLASS64, ELFDATA2LSB, EV_CURRENT },
        .e_type = ET_REL, .e_machine = EM_AARCH64, .e_version = EV_CURRENT,
        .e_ehsize = sizeof(Elf64_Ehdr), .e_shentsize = sizeof(Elf64_Shdr),
        .e_shnum = E_COUNT, .e_shstrndx = E_SHSTRTAB,
    };
    uint64_t offset = sizeof(header);
    for (unsigned i = 1; i < E_COUNT; i++) {
        Elf64_Shdr *sh = &obj->sections[i].header;
        uint64_t mask = sh->sh_addralign - 1;
        sh->sh_offset = (offset + mask) & ~mask;
        if (sh->sh_type != SHT_NOBITS) offset = sh->sh_offset + sh->sh_size;
    }
    header.e_ident[EI_OSABI] = g_elf_osabi;
    header.e_shoff = (offset + 7) & ~UINT64_C(7);
    fwrite(&header, sizeof(header), 1, out);
    offset = sizeof(header);
    for (unsigned i = 1; i < E_COUNT; i++) {
        const ArmElfSection *section = &obj->sections[i];
        const Elf64_Shdr *sh = &section->header;
        if (sh->sh_type == SHT_NOBITS) continue;
        cf_write_zeros(out, sh->sh_offset - offset);
        if (sh->sh_size) fwrite(section->data, 1, sh->sh_size, out);
        offset = sh->sh_offset + sh->sh_size;
    }
    cf_write_zeros(out, header.e_shoff - offset);
    for (unsigned i = 0; i < E_COUNT; i++)
        fwrite(&obj->sections[i].header, sizeof(Elf64_Shdr), 1, out);
    return !ferror(out);
}

bool cf_arm64_write_elf_osabi(FILE *out, uint8_t osabi) {
    g_elf_osabi = osabi;
    return cf_arm64_write_elf(out);
}

bool cf_arm64_write_elf(FILE *out) {
    /* TLS_ADDR currently lowers to a Darwin TLV thunk call. Reject TLS
     * before emitting any ELF sections or relocations. */
    for (uint32_t i = 0; i < g_cf.global_count; i++) {
        if (g_cf.globals[i].thread_local) {
            fprintf(stderr, "cfabric: ELF output does not support thread-local storage ('%s')\n",
                    g_cf.globals[i].name);
            return false;
        }
    }
    for (uint32_t i = 0; i < g_cf.extern_count; i++) {
        if (g_cf.externs[i].thread_local) {
            fprintf(stderr, "cfabric: ELF output does not support thread-local storage ('%s')\n",
                    g_cf.externs[i].name);
            return false;
        }
    }
    static const char *const section_names[E_COUNT] = {
        "", ".text", ".rodata", ".data", ".bss", ".init_array", ".note.GNU-stack",
        ".rela.text", ".rela.data", ".rela.init_array", ".symtab", ".strtab", ".shstrtab",
    };
    ArmElfObject obj = {
        .sections = {
            [E_TEXT] = { { .sh_type = SHT_PROGBITS, .sh_flags = SHF_ALLOC | SHF_EXECINSTR,
                           .sh_addralign = 8, .sh_size = g_cf.jit_len }, g_cf.jit_buf, 0 },
            [E_RODATA] = { { .sh_type = SHT_PROGBITS, .sh_flags = SHF_ALLOC,
                             .sh_addralign = 16, .sh_size = g_cf.str_used }, g_cf.str_pool, 0 },
            [E_DATA] = { .header = { .sh_type = SHT_PROGBITS, .sh_flags = SHF_ALLOC | SHF_WRITE, .sh_addralign = 1 } },
            [E_BSS] = { .header = { .sh_type = SHT_NOBITS, .sh_flags = SHF_ALLOC | SHF_WRITE, .sh_addralign = 1 } },
            [E_INIT] = { .header = { .sh_type = SHT_INIT_ARRAY, .sh_flags = SHF_ALLOC | SHF_WRITE,
                           .sh_addralign = 8, .sh_entsize = 8 } },
            [E_STACK] = { .header = { .sh_type = SHT_PROGBITS, .sh_addralign = 1 } },
            [E_SYMTAB] = { .header = { .sh_type = SHT_SYMTAB, .sh_link = E_STRTAB, .sh_addralign = 8,
                             .sh_entsize = sizeof(Elf64_Sym) } },
            [E_STRTAB] = { .header = { .sh_type = SHT_STRTAB, .sh_addralign = 1 } },
            [E_SHSTRTAB] = { .header = { .sh_type = SHT_STRTAB, .sh_addralign = 1 } },
        },
    };
    for (unsigned i = E_RELA_TEXT; i <= E_RELA_INIT; i++) {
        static const unsigned targets[] = { E_TEXT, E_DATA, E_INIT };
        obj.sections[i].header = (Elf64_Shdr){
            .sh_type = SHT_RELA, .sh_flags = SHF_INFO_LINK, .sh_addralign = 8,
            .sh_entsize = sizeof(Elf64_Rela), .sh_link = E_SYMTAB,
            .sh_info = targets[i - E_RELA_TEXT],
        };
    }
    for (unsigned i = 0; i < E_COUNT; i++)
        obj.sections[i].header.sh_name = elf_string(&obj.sections[E_SHSTRTAB], section_names[i]);
    elf_string(&obj.sections[E_STRTAB], "");
    size_t symbol_limit = g_cf.global_count + g_cf.core_count + g_cf.extern_count + 8;
    obj.index_capacity = 16;
    while (obj.index_capacity < symbol_limit * 2) obj.index_capacity *= 2;
    obj.index = calloc(obj.index_capacity, sizeof(*obj.index));
    obj.symbols = malloc(obj.index_capacity / 2 * sizeof(*obj.symbols));
    if (!obj.index || !obj.symbols) cf_die(0, "cannot allocate ELF symbols");
    obj.symbols[0] = (Elf64_Sym){0};
    obj.symbol_count = 1;

    bool object = (g_cf.cli_flags & CLI_HOSTED_OBJ) != 0;
    elf_define(&obj, "$x", E_TEXT, STB_LOCAL, STT_NOTYPE, VIS_DEFAULT, 0, 0);
    elf_define(&obj, ARM_ASM_CODE, E_TEXT, STB_LOCAL, STT_NOTYPE, VIS_DEFAULT, 0, 0);
    elf_define(&obj, ARM_ASM_STRINGS, E_RODATA, STB_LOCAL, STT_NOTYPE, VIS_DEFAULT, 0, 0);
    for (uint32_t i = 0; i < g_cf.core_count; i++) {
        const IPCore *core = &g_cf.cores[i];
        if (object ? (!core->is_defined || core->is_static) : i != (uint32_t)g_cf.main_core_id) continue;
        elf_define(&obj, core->name, E_TEXT, core->weak ? STB_WEAK : STB_GLOBAL,
                   STT_FUNC, core->visibility, core->jit_offset, 0);
    }
    bool ok = true;
    if (object) {
        ok = write_object_globals(&obj, &elf_global_writer);
    } else {
        obj.sections[E_BSS].header.sh_addralign = 16;
        obj.sections[E_BSS].header.sh_size = g_cf.data_used;
        elf_define(&obj, ARM_ASM_DATA, E_BSS, STB_LOCAL, STT_NOTYPE, VIS_DEFAULT, 0, 0);
        if (g_cf.init_core_id >= 0) {
            elf_reloc(&obj.sections[E_RELA_INIT], 0, elf_symbol(&obj, ARM_ASM_CODE), R_AARCH64_ABS64,
                      g_cf.cores[g_cf.init_core_id].jit_offset);
            elf_append(&obj.sections[E_INIT], NULL, sizeof(uint64_t));
        }
    }
    if (ok) {
        cf_fabric_write_enable();
        elf_code_relocs(&obj);
        cf_fabric_exec_enable();
        elf_finish_symbols(&obj);
        ok = elf_write(out, &obj);
    }
    for (unsigned i = E_DATA; i < E_COUNT; i++) free(obj.sections[i].data);
    free(obj.symbols);
    free(obj.index);
    return ok;
}
