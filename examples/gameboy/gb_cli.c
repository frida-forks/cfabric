/* ============================================================================
 * GB_CLI.C — headless runner for the Game Boy core (tests and benchmarks).
 *
 *   ./gb_cli --rom path.gb [--cycles N] [--quiet]
 *
 * Loads the ROM, runs until the cycle budget or a serial verdict, prints the
 * captured serial stream and a state hash, and exits with:
 *   0  serial said  "Passed"      1  serial said "Failed"
 *   2  neither (cycle budget reached)
 * The hash (FNV-1a over VRAM/WRAM/HRAM/OAM/registers/IF/IE/TIMA/PC/SP) is what
 * makes CFabric-vs-clang parity assertable byte-for-byte.
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "gb_core.c"

static uint8_t rombuf[1024 * 1024];

static unsigned long long gb_state_hash(void) {
    unsigned long long h = 0xcbf29ce484222325ULL;
    int i;
    uint32_t k;
    for (k = 0; k < 8192; k++) {
        h ^= vram[k];  h *= 0x100000001b3ULL;
        h ^= wram[k];  h *= 0x100000001b3ULL;
    }
    for (k = 0; k < 160; k++) { h ^= oam[k];  h *= 0x100000001b3ULL; }
    for (k = 0; k < 128; k++) { h ^= hram[k]; h *= 0x100000001b3ULL; }
    for (k = 0; k < 0x80; k++) { h ^= io[k];  h *= 0x100000001b3ULL; }
    { uint8_t regs[12];
      regs[0] = rA; regs[1] = rF; regs[2] = rB; regs[3] = rC;
      regs[4] = rD; regs[5] = rE; regs[6] = rH; regs[7] = rL;
      regs[8] = (uint8_t)rSP; regs[9] = (uint8_t)(rSP >> 8);
      regs[10] = (uint8_t)rPC; regs[11] = (uint8_t)(rPC >> 8);
      for (i = 0; i < 12; i++) { h ^= regs[i]; h *= 0x100000001b3ULL; } }
    { uint8_t t2[4];
      t2[0] = tima; t2[1] = tma; t2[2] = io[7]; t2[3] = (uint8_t)(rIME | (rHalted << 1));
      for (i = 0; i < 4; i++) { h ^= t2[i]; h *= 0x100000001b3ULL; } }
    return h;
}

int main(int argc, char **argv) {
    const char *rom = NULL;
    long long cycles = 4000000000LL;
    int quiet = 0, i;
    FILE *f;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--rom") == 0 && i + 1 < argc) rom = argv[++i];
        else if (strcmp(argv[i], "--cycles") == 0 && i + 1 < argc) cycles = atoll(argv[++i]);
        else if (strcmp(argv[i], "--quiet") == 0) quiet = 1;
        else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) gb_trace_left = (uint32_t)atol(argv[++i]);
        else { printf("usage: gb_cli --rom x.gb [--cycles N] [--quiet]\n"); return 3; }
    }
    if (!rom) { printf("usage: gb_cli --rom x.gb\n"); return 3; }

    f = fopen(rom, "rb");
    if (!f) { printf("gb_cli: cannot open %s\n", rom); return 3; }
    {
        size_t got = fread(rombuf, 1, sizeof(rombuf), f);
        fclose(f);
        if (got == 0) { printf("gb_cli: empty ROM\n"); return 3; }
        gb_attach_rom(rombuf, (uint32_t)got);
    }

    gb_reset();
    {
        int v = gb_run((uint64_t)cycles);
        if (!quiet) {
            printf("%s", (const char *)gb_serial);
            printf("hash=0x%016llx cycles=%llu verdict=%d\n",
                   gb_state_hash(), gb_cyc, v);
            if (gb_trace_n) {
                uint32_t ti, st2;
                printf("trace:");
                st2 = (gb_trace_n > 64) ? (gb_trace_n - 64) : 0;
                for (ti = st2; ti < gb_trace_n; ti++) {
                    if ((ti - st2) % 8 == 0) printf("\n");
                    printf("%04X/%02X ", gb_trace_pc[ti & 255], gb_trace_op[ti & 255]);
                }
                printf("\n");
            }
            printf("final pc=0x%04X sp=0x%04X a=%02X f=%02X b=%02X c=%02X hl=%02X%02X if=%02X ie=%02X ime=%d halted=%d serial_len=%u\n",
                   rPC, rSP, rA, rF, rB, rC, rH, rL, IF_REG, IE_REG, rIME, rHalted, gb_serial_len);
        }
        return v == 1 ? 0 : (v == -1 ? 1 : 2);
    }
}
