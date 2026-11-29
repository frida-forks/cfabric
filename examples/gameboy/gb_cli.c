/* ============================================================================
 * GB_CLI.C — headless runner for the Game Boy core (tests and benchmarks).
 *
 *   ./gb_cli --rom path.gb [--cycles N] [--frames N] [--ppm out.ppm]
 *            [--audio-wav out.wav] [--audio-hash] [--cartram] [--quiet]
 *
 * --cycles: run a cycle budget (blargg suites; verdict over serial).
 * --frames: run exactly N emulated frames (60.0988 Hz each), then stop — the
 *           frame route for golden-frame parity and screenshots.
 * --ppm:    write the final 160x144 framebuffer as a PPM (DMG palette).
 * --shades: write the final framebuffer as raw 0..3 shade indices (160*144).
 * --audio-wav: write the APU stream as 44.1 kHz stereo 16-bit WAV.
 * --audio-hash: print FNV-1a over every emitted stereo sample (+ count, peak).
 * --cartram: decode blargg's result protocol from cart RAM ($A000).
 * Exit codes: 0 serial said "Passed", 1 "Failed", 2 neither;
 * with --frames the exit is always 0.
 * The hash (FNV-1a over VRAM/WRAM/HRAM/OAM/IO/registers/clocks) makes
 * CFabric-vs-clang parity assertable byte-for-byte.
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "gb_core.c"

static uint8_t rombuf[1024 * 1024];
static int16_t abuf[4096 * 2];

static void wav_header(FILE *f) {
    uint8_t h[44];
    int i;
    for (i = 0; i < 44; i++) h[i] = 0;
    h[0]='R'; h[1]='I'; h[2]='F'; h[3]='F';
    h[8]='W'; h[9]='A'; h[10]='V'; h[11]='E';
    h[12]='f'; h[13]='m'; h[14]='t'; h[15]=' ';
    h[16]=16; h[20]=1;                  /* PCM */
    h[22]=2;                            /* stereo */
    h[24]=0x44; h[25]=0xAC;                     /* 44100 Hz */
    h[28]=0x10; h[29]=0xB1; h[30]=0x02;        /* byte rate 176400 */
    h[32]=4;                                    /* block align */
    h[34]=16;                                   /* bits per sample */
    h[36]='d'; h[37]='a'; h[38]='t'; h[39]='a';
    fwrite(h, 1, 44, f);
}

static void wav_finish(FILE *f, uint32_t frames) {
    uint32_t data = frames * 4u, riff = data + 36u;
    fseek(f, 4, SEEK_SET);
    { uint8_t b[4] = { (uint8_t)riff, (uint8_t)(riff>>8), (uint8_t)(riff>>16), (uint8_t)(riff>>24) };
      fwrite(b, 1, 4, f); }
    fseek(f, 40, SEEK_SET);
    { uint8_t b[4] = { (uint8_t)data, (uint8_t)(data>>8), (uint8_t)(data>>16), (uint8_t)(data>>24) };
      fwrite(b, 1, 4, f); }
}


static const uint8_t dmg_pal[4][3] = {
    {0xE0, 0xF8, 0xD0}, {0x88, 0xC0, 0x70}, {0x34, 0x68, 0x56}, {0x08, 0x18, 0x20}
};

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

static void write_shades(const char *path) {
    FILE *f = fopen(path, "wb");
    int x, y;
    if (!f) { printf("gb_cli: cannot write %s\n", path); return; }
    for (y = 0; y < 144; y++)
        for (x = 0; x < 160; x++) {
            uint8_t s = gb_fb[y][x] & 3u;
            fwrite(&s, 1, 1, f);
        }
    fclose(f);
}

static void write_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    int x, y;
    if (!f) { printf("gb_cli: cannot write %s\n", path); return; }
    fprintf(f, "P6\n160 144\n255\n");
    for (y = 0; y < 144; y++)
        for (x = 0; x < 160; x++) {
            uint8_t s = gb_fb[y][x] & 3u;
            fwrite(dmg_pal[s], 1, 3, f);
        }
    fclose(f);
}

int main(int argc, char **argv) {
    const char *rom = NULL, *ppm = NULL, *wav = NULL, *shades = NULL;
    int buttons = 0, dpad = 0;
    long press_at = -1, press_len = 8, press_every = 0;
    long long cycles = 4000000000LL;
    long frames = -1;
    int quiet = 0, i, v = 2, audio_hash = 0, cartram_dump = 0;
    FILE *f, *wf = NULL;
    uint32_t wav_frames = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--rom") == 0 && i + 1 < argc) rom = argv[++i];
        else if (strcmp(argv[i], "--cycles") == 0 && i + 1 < argc) cycles = atoll(argv[++i]);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = atol(argv[++i]);
        else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) ppm = argv[++i];
        else if (strcmp(argv[i], "--shades") == 0 && i + 1 < argc) shades = argv[++i];
        else if (strcmp(argv[i], "--audio-wav") == 0 && i + 1 < argc) wav = argv[++i];
        else if (strcmp(argv[i], "--audio-hash") == 0) audio_hash = 1;
        else if (strcmp(argv[i], "--cartram") == 0) cartram_dump = 1;
        else if (strcmp(argv[i], "--buttons") == 0 && i + 1 < argc) buttons = atoi(argv[++i]);
        else if (strcmp(argv[i], "--dpad") == 0 && i + 1 < argc) dpad = atoi(argv[++i]);
        else if (strcmp(argv[i], "--press-at") == 0 && i + 1 < argc) press_at = atol(argv[++i]);
        else if (strcmp(argv[i], "--press-len") == 0 && i + 1 < argc) press_len = atol(argv[++i]);
        else if (strcmp(argv[i], "--press-every") == 0 && i + 1 < argc) press_every = atol(argv[++i]);
        else if (strcmp(argv[i], "--quiet") == 0) quiet = 1;
        else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) gb_trace_left = (uint32_t)atol(argv[++i]);
        else { printf("usage: gb_cli --rom x.gb [--cycles N | --frames N]\n"
               "               [--ppm out.ppm] [--shades out.bin] [--audio-wav out.wav]\n"
               "               [--audio-hash] [--cartram] [--quiet]\n"); return 3; }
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
    gb_keys_btn = (uint8_t)buttons;
    gb_keys_dpad = (uint8_t)dpad;
    if (wav) {
        wf = fopen(wav, "wb");
        if (wf) wav_header(wf);
    }
    if (frames >= 0) {
        long fr;
        for (fr = 0; fr < frames; fr++) {
            if (press_at >= 0 && press_every > 0)
                press_at = (fr / press_every) * press_every;
            if (press_at >= 0) {
                int held = (fr >= press_at && fr < press_at + press_len);
                gb_keys_btn  = (uint8_t)(held ? buttons : 0);
                gb_keys_dpad = (uint8_t)(held ? dpad : 0);
            }
            gb_run_frame();
            if (wf) {
                int n = gb_audio_render(abuf, 4096);
                if (n > 0) { fwrite(abuf, 4, (size_t)n, wf); wav_frames += (uint32_t)n; }
            }
        }
        v = 0;
    } else {
        v = gb_run((uint64_t)cycles);
    }
    if (wf) { wav_finish(wf, wav_frames); fclose(wf); }

    if (ppm) write_ppm(ppm);
    if (shades) write_shades(shades);
    if (cartram_dump) {
        int k;
        printf("cartram status=%02X sig=%02X%02X%02X text=\"",
               eram[0], eram[1], eram[2], eram[3]);
        for (k = 4; k < 8192 && eram[k]; k++) putchar(eram[k]);
        printf("\"\n");
    }
    if (audio_hash)
        printf("audio=0x%016llx samples=%u peak=%d\n",
               (unsigned long long)apu_hash, apu_nsamples, apu_peak);
    if (!quiet) {
        printf("%s", (const char *)gb_serial);
        printf("hash=0x%016llx cycles=%llu verdict=%d\n",
               gb_state_hash(), gb_cyc, v);
        printf("lcdc=%02X stat=%02X ly=%d lyc=%02X scy=%02X ie=%02X keybtn=%02X keysel=%02X\n",
               io[0x40], io[0x41], gb_ly, io[0x45], io[0x42], IE_REG, gb_keys_btn, io[0]);
        if (gb_trace_n) {
            uint32_t ti2, st3 = (gb_trace_n > 64) ? (gb_trace_n - 64) : 0;
            printf("trace:");
            for (ti2 = st3; ti2 < gb_trace_n; ti2++) {
                if ((ti2 - st3) % 8 == 0) printf("\n");
                printf("%04X/%02X ", gb_trace_pc[ti2 & 255], gb_trace_op[ti2 & 255]);
            }
            printf("\n");
        }
        printf("final pc=0x%04X sp=0x%04X a=%02X f=%02X b=%02X c=%02X hl=%02X%02X if=%02X ie=%02X ime=%d halted=%d serial_len=%u\n",
               rPC, rSP, rA, rF, rB, rC, rH, rL, IF_REG, IE_REG, rIME, rHalted, gb_serial_len);
    }
    return v == 1 ? 0 : (v == -1 ? 1 : (frames >= 0 ? 0 : 2));
}
