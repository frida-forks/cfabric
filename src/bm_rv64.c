/* ============================================================================
 * CFabric — Bare-Metal RISC-V 64-bit M-Mode ELF64 Writer (--bare-metal --arch=rv64)
 * Produces a minimal ELF64 (EM_RISCV) kernel bootable directly under:
 *   qemu-system-riscv64 -M virt -bios none -nographic -kernel out.elf
 * Memory map (QEMU virt DRAM @ 0x80000000):
 *   0x80000000 : 128-byte M-mode boot stub (park secondary harts, enable FPU
 *                mstatus.FS=Dirty, set sp=0x81000000, zero .bss globals,
 *                call init_core + kmain/main, SiFive Test Finisher poweroff)
 *   0x80000080 : Compiled RV64IMAFD machine code + literal pool
 *   0x80180000 : String literal pool (BM_RV64_STR_BASE)
 *   0x80200000 : Zero-initialized global/static data arena (BM_RV64_DATA_BASE)
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64Phdr;

static inline void put32(uint8_t *b, uint32_t *p, uint32_t w) {
    memcpy(b + *p, &w, 4);
    *p += 4;
}

static inline uint32_t rv_j(int32_t off, uint32_t rd) {
    uint32_t u = (uint32_t)off;
    return (((u >> 20) & 1u) << 31) | (((u >> 1) & 0x3FFu) << 21) |
           (((u >> 11) & 1u) << 20) | (((u >> 12) & 0xFFu) << 12) | (rd << 7) | 0x6Fu;
}

static inline uint32_t rv_lui(uint32_t rd, uint32_t imm20) {
    return ((imm20 & 0xFFFFFu) << 12) | (rd << 7) | 0x37u;
}

static inline uint32_t rv_addi(uint32_t rd, uint32_t r1, int32_t imm) {
    return (((uint32_t)imm & 0xFFFu) << 20) | (r1 << 15) | (rd << 7) | 0x13u;
}

void cf_bm_rv64_write_elf(const char *out_path, const uint8_t *code, uint32_t code_len,
                          uint32_t entry_off, uint32_t init_off, bool has_init,
                          const uint8_t *str_pool, uint32_t str_len, uint32_t data_used) {
    /* Build 128-byte M-mode boot stub placed at 0x80000000 */
    uint8_t stub[128];
    memset(stub, 0, sizeof(stub));
    for (uint32_t i = 0; i < sizeof(stub); i += 4) {
        uint32_t nop = 0x00000013u;
        memcpy(stub + i, &nop, 4);
    }

    uint32_t p = 0;

    /* 1. Park secondary harts: csrr t0, mhartid; bnez t0, .park (offset 0x78) */
    put32(stub, &p, (0xF14u << 20) | (2u << 12) | (5u << 7) | 0x73u); /* csrr t0, mhartid */
    {
        int32_t rel = 0x78 - (int32_t)p;
        uint32_t u = (uint32_t)rel;
        uint32_t bne = (((u >> 12) & 1u) << 31) | (((u >> 5) & 0x3Fu) << 25) |
                       (0u << 20) | (5u << 15) | (1u << 12) |
                       (((u >> 1) & 0xFu) << 8) | (((u >> 11) & 1u) << 7) | 0x63u;
        put32(stub, &p, bne);
    }

    /* 2. Enable FPU: mstatus.FS = 0b11 (0x6000) */
    put32(stub, &p, rv_lui(5, 6u));                                    /* lui t0, 0x6 (0x6000) */
    put32(stub, &p, (0x300u << 20) | (5u << 15) | (2u << 12) | 0x73u); /* csrs mstatus, t0 */

    /* 3. Set 16 MB stack pointer: sp = 0x81000000 (lui sp, 0x81000; slli? Wait: lui sign-extends bit 31!
     * CRITICAL: 0x81000000 has bit 31 = 1! lui sp, 0x81000 would sign-extend to 0xFFFFFFFF81000000!
     * Zero-extend to 64-bit physical 0x0000000081000000 via slli/srli (or lui 0x00810 + slli 8)! */
    put32(stub, &p, rv_lui(2, 0x00810u));                              /* sp = 0x00810000 */
    put32(stub, &p, (8u << 20) | (2u << 15) | (1u << 12) | (2u << 7) | 0x13u); /* slli sp, sp, 8 -> 0x81000000! */

    /* 4. Zero global data arena [0x80200000 .. 0x80200000 + aligned_data) if data_used > 0 */
    if (data_used > 0) {
        uint32_t dsz = (data_used + 7u) & ~7u;
        /* t0 = 0x80200000 */
        put32(stub, &p, rv_lui(5, 0x00802u));
        put32(stub, &p, (8u << 20) | (5u << 15) | (1u << 12) | (5u << 7) | 0x13u); /* slli t0, t0, 8 */
        /* t1 = t0 + dsz */
        if (dsz <= 2047u) {
            put32(stub, &p, rv_addi(6, 5, (int32_t)dsz));
        } else {
            int32_t lo12 = ((int32_t)dsz << 20) >> 20;
            uint32_t hi20 = (uint32_t)((int32_t)dsz - lo12) >> 12;
            put32(stub, &p, rv_lui(6, hi20));
            if (lo12 != 0) put32(stub, &p, rv_addi(6, 6, lo12));
            put32(stub, &p, (6u << 20) | (5u << 15) | (6u << 7) | 0x33u); /* add t1, t0, t1 */
        }
        /* .zloop: sd zero, 0(t0); addi t0, t0, 8; bltu t0, t1, .zloop */
        uint32_t zloop = p;
        put32(stub, &p, (0u << 20) | (5u << 15) | (3u << 12) | 0x23u); /* sd zero, 0(t0) */
        put32(stub, &p, rv_addi(5, 5, 8));
        {
            int32_t rel = (int32_t)zloop - (int32_t)p;
            uint32_t u = (uint32_t)rel;
            uint32_t bltu = (((u >> 12) & 1u) << 31) | (((u >> 5) & 0x3Fu) << 25) |
                            (6u << 20) | (5u << 15) | (6u << 12) |
                            (((u >> 1) & 0xFu) << 8) | (((u >> 11) & 1u) << 7) | 0x63u;
            put32(stub, &p, bltu);
        }
    }

    /* 5. Call global initializer core if present (code starts at 0x80000080) */
    if (has_init) {
        int32_t rel = (int32_t)(128u + init_off) - (int32_t)p;
        put32(stub, &p, rv_j(rel, 1u)); /* jal ra, init_core */
    }

    /* 6. Call kmain()/main() at 0x80000080 + entry_off */
    {
        int32_t rel = (int32_t)(128u + entry_off) - (int32_t)p;
        put32(stub, &p, rv_j(rel, 1u)); /* jal ra, main */
    }

    /* 7. Clean QEMU virt shutdown via SiFive Test Finisher @ 0x100000 (write 0x5555) */
    put32(stub, &p, rv_lui(5, 0x100u));       /* t0 = 0x100000 */
    put32(stub, &p, rv_lui(6, 5u));
    put32(stub, &p, rv_addi(6, 6, 0x555));    /* t1 = 0x5555 */
    put32(stub, &p, (6u << 20) | (5u << 15) | (2u << 12) | 0x23u); /* sw t1, 0(t0) */

    /* 0x78: .park: wfi; j .park */
    if (p > 0x78) {
        cf_die(0, "RV64 boot stub overflows its 0x78-byte slot (%u bytes used); "
                  "the secondary-hart park loop at 0x78 would be overwritten", p);
    }
    p = 0x78;
    put32(stub, &p, 0x10500073u);             /* wfi */
    put32(stub, &p, rv_j(-4, 0u));            /* j -4 */

    /* Memory-map guards: the RV64 bare-metal image is a fixed 3-region layout
     * (code @ 0x80000000, strings @ 0x80180000, data @ 0x80200000, stack top 0x81000000).
     * Overruns would silently corrupt a neighbouring region. */
    if (0x80180000ULL - 0x80000000ULL < (uint64_t)sizeof(stub) + code_len) {
        cf_die(0, "RV64 code+literal pool (%u B) overruns the string pool at 0x80180000",
               (unsigned)(sizeof(stub) + code_len));
    }
    if (str_len > 0x80200000u - 0x80180000u) {
        cf_die(0, "RV64 string pool (%u B) overruns the data arena at 0x80200000", str_len);
    }
    if (data_used > 0x81000000u - 0x80200000u) {
        cf_die(0, "RV64 global data arena (%u B) overruns the stack top at 0x81000000", data_used);
    }

    /* Assemble 2-segment ELF64 (EM_RISCV) file */
    uint32_t seg0_off = 0x1000u;
    uint32_t seg0_sz  = (uint32_t)sizeof(stub) + code_len;
    uint32_t seg1_off = (seg0_off + seg0_sz + 15u) & ~15u;
    uint32_t seg1_sz  = (str_len > 0) ? str_len : 1u;

    Elf64Ehdr eh;
    memset(&eh, 0, sizeof(eh));
    eh.e_ident[0] = 0x7F; eh.e_ident[1] = 'E'; eh.e_ident[2] = 'L'; eh.e_ident[3] = 'F';
    eh.e_ident[4] = 2;    /* ELFCLASS64 */
    eh.e_ident[5] = 1;    /* ELFDATA2LSB */
    eh.e_ident[6] = 1;    /* EV_CURRENT */
    eh.e_type      = 2;   /* ET_EXEC */
    eh.e_machine   = 243; /* EM_RISCV */
    eh.e_version   = 1;
    eh.e_entry     = 0x80000000ULL;
    eh.e_phoff     = sizeof(Elf64Ehdr);
    eh.e_flags     = 0x00000004u; /* EF_RISCV_FLOAT_ABI_DOUBLE */
    eh.e_ehsize    = sizeof(Elf64Ehdr);
    eh.e_phentsize = sizeof(Elf64Phdr);
    eh.e_phnum     = 2;

    Elf64Phdr ph[2];
    memset(ph, 0, sizeof(ph));
    /* PT_LOAD[0]: Boot stub + RV64 code + literal pool @ 0x80000000 */
    ph[0].p_type   = 1;
    ph[0].p_flags  = 7; /* RWX */
    ph[0].p_offset = seg0_off;
    ph[0].p_vaddr  = 0x80000000ULL;
    ph[0].p_paddr  = 0x80000000ULL;
    ph[0].p_filesz = seg0_sz;
    ph[0].p_memsz  = seg0_sz;
    ph[0].p_align  = 0x1000ULL;

    /* PT_LOAD[1]: String pool @ 0x80180000 (BM_RV64_STR_BASE) */
    ph[1].p_type   = 1;
    ph[1].p_flags  = 4; /* R */
    ph[1].p_offset = seg1_off;
    ph[1].p_vaddr  = 0x80180000ULL;
    ph[1].p_paddr  = 0x80180000ULL;
    ph[1].p_filesz = seg1_sz;
    ph[1].p_memsz  = seg1_sz;
    ph[1].p_align  = 0x1000ULL;

    FILE *fp = fopen(out_path, "wb");
    if (!fp) cf_die(0, "cannot open output file '%s'", out_path);

    fwrite(&eh, 1, sizeof(eh), fp);
    fwrite(ph, 1, sizeof(ph), fp);

    uint32_t cur = (uint32_t)(sizeof(eh) + sizeof(ph));
    uint8_t zero[256];
    memset(zero, 0, sizeof(zero));
    while (cur < seg0_off) {
        uint32_t chunk = (seg0_off - cur > sizeof(zero)) ? (uint32_t)sizeof(zero) : (seg0_off - cur);
        fwrite(zero, 1, chunk, fp);
        cur += chunk;
    }

    fwrite(stub, 1, sizeof(stub), fp);
    fwrite(code, 1, code_len, fp);
    cur += seg0_sz;

    while (cur < seg1_off) {
        fwrite(zero, 1, 1, fp);
        cur++;
    }
    if (str_len > 0) fwrite(str_pool, 1, str_len, fp);
    else             fwrite(zero, 1, 1, fp);

    fclose(fp);
}
