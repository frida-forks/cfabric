/*
 * waveform_tool.c - Standalone C99 VCD (Value Change Dump) parser & analyzer.
 *
 * Usage:
 *   ./waveform_tool              # Run built-in synthetic VCD benchmark
 *   ./waveform_tool <file.vcd>   # Parse a VCD file and print signal stats
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_SIGNALS 64
#define MAX_ID_LEN  16

typedef struct {
    char     id[MAX_ID_LEN];
    uint8_t  id_len;
    uint8_t  width;
    uint8_t  last_scalar; /* '0', '1', 'x', 'z' */
    uint64_t toggles;
    uint64_t high_time;
    uint64_t last_change_ts;
    uint64_t last_vec;
    uint64_t glitch_count;
} VcdSignal;

typedef struct {
    VcdSignal sigs[MAX_SIGNALS];
    int       num_sigs;
    uint64_t  cur_ts;
    uint64_t  total_events;
    uint64_t  checksum;
} VcdState;

static volatile int _bench_zero = 0;
static volatile uint64_t _bench_sink = 0;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static inline uint64_t mix64(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

static int find_signal(const VcdState *st, const char *id, size_t len) {
    for (int i = 0; i < st->num_sigs; i++) {
        if (st->sigs[i].id_len == (uint8_t)len &&
            memcmp(st->sigs[i].id, id, len) == 0) {
            return i;
        }
    }
    return -1;
}

static void add_signal(VcdState *st, const char *id, size_t len, uint8_t width) {
    if (st->num_sigs >= MAX_SIGNALS || len == 0 || len >= MAX_ID_LEN) return;
    if (find_signal(st, id, len) >= 0) return;
    VcdSignal *s = &st->sigs[st->num_sigs++];
    memset(s, 0, sizeof(*s));
    memcpy(s->id, id, len);
    s->id[len] = '\0';
    s->id_len = (uint8_t)len;
    s->width = width;
    s->last_scalar = 'x';
}

static const char *skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

static const char *skip_tok(const char *p, const char *end) {
    while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        p++;
    }
    return p;
}

static void vcd_parse(VcdState *st, const char *buf, size_t len) {
    const char *p = buf;
    const char *end = buf + len;
    int in_defs = 1;

    memset(st, 0, sizeof(*st));
    st->checksum = 0xcbf29ce484222325ULL;

    while (p < end) {
        p = skip_ws(p, end);
        if (p >= end) break;

        if (*p == '$') {
            const char *kw_start = p + 1;
            const char *kw_end = skip_tok(kw_start, end);
            size_t kw_len = (size_t)(kw_end - kw_start);

            if (kw_len == 14 && memcmp(kw_start, "enddefinitions", 14) == 0) {
                in_defs = 0;
            } else if (in_defs && kw_len == 3 && memcmp(kw_start, "var", 3) == 0) {
                /* $var <type> <width> <id> <name> $end */
                p = skip_ws(kw_end, end);
                p = skip_tok(p, end); /* type */
                p = skip_ws(p, end);
                uint8_t width = 1;
                if (p < end && *p >= '0' && *p <= '9') {
                    width = (uint8_t)strtoul(p, (char **)&p, 10);
                }
                p = skip_ws(p, end);
                const char *id_start = p;
                const char *id_end = skip_tok(id_start, end);
                add_signal(st, id_start, (size_t)(id_end - id_start), width);
                p = id_end;
                continue;
            }
            p = kw_end;
            continue;
        }

        if (in_defs) {
            p = skip_tok(p, end);
            continue;
        }

        if (*p == '#') {
            p++;
            uint64_t ts = 0;
            while (p < end && *p >= '0' && *p <= '9') {
                ts = ts * 10 + (uint64_t)(*p - '0');
                p++;
            }
            st->cur_ts = ts;
            st->checksum = mix64(st->checksum, ts);
            continue;
        }

        if (*p == 'b' || *p == 'B') {
            p++;
            uint64_t val = 0;
            while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                val = (val << 1) | (uint64_t)(*p == '1');
                p++;
            }
            p = skip_ws(p, end);
            const char *id_start = p;
            const char *id_end = skip_tok(id_start, end);
            int idx = find_signal(st, id_start, (size_t)(id_end - id_start));
            if (idx >= 0) {
                VcdSignal *s = &st->sigs[idx];
                if (s->last_vec != val) {
                    s->toggles++;
                    if (st->cur_ts - s->last_change_ts <= 1 && s->last_change_ts > 0) {
                        s->glitch_count++;
                    }
                    s->last_change_ts = st->cur_ts;
                    s->last_vec = val;
                }
                st->total_events++;
                st->checksum = mix64(st->checksum, val ^ ((uint64_t)idx << 32));
            }
            p = id_end;
            continue;
        }

        if (*p == '0' || *p == '1' || *p == 'x' || *p == 'X' || *p == 'z' || *p == 'Z') {
            uint8_t val = (uint8_t)*p++;
            const char *id_start = p;
            const char *id_end = skip_tok(id_start, end);
            int idx = find_signal(st, id_start, (size_t)(id_end - id_start));
            if (idx >= 0) {
                VcdSignal *s = &st->sigs[idx];
                if (s->last_scalar == '1' && st->cur_ts > s->last_change_ts) {
                    s->high_time += (st->cur_ts - s->last_change_ts);
                }
                if (s->last_scalar != val) {
                    s->toggles++;
                    if (st->cur_ts - s->last_change_ts <= 1 && s->last_change_ts > 0) {
                        s->glitch_count++;
                    }
                    s->last_change_ts = st->cur_ts;
                    s->last_scalar = val;
                }
                st->total_events++;
                st->checksum = mix64(st->checksum, (uint64_t)val ^ ((uint64_t)idx << 8));
            }
            p = id_end;
            continue;
        }

        p = skip_tok(p, end);
    }

    for (int i = 0; i < st->num_sigs; i++) {
        st->checksum = mix64(st->checksum, st->sigs[i].toggles);
        st->checksum = mix64(st->checksum, st->sigs[i].high_time);
        st->checksum = mix64(st->checksum, st->sigs[i].glitch_count);
    }
}

static char *generate_synthetic_vcd(size_t *out_len) {
    size_t cap = 512 * 1024;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    size_t pos = 0;

    pos += (size_t)snprintf(buf + pos, cap - pos,
        "$timescale 1ns $end\n"
        "$scope module top $end\n"
        "$var wire 1 ! clk $end\n"
        "$var wire 1 \" rst_n $end\n"
        "$var wire 1 # valid $end\n"
        "$var wire 1 $ ready $end\n"
        "$var wire 8 %% data $end\n"
        "$var wire 16 & addr $end\n"
        "$upscope $end\n"
        "$enddefinitions $end\n");

    uint32_t rng = 0x12345678u;
    for (uint32_t t = 0; t < 6000; t++) {
        if (pos + 256 >= cap) {
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        rng = rng * 1664525u + 1013904223u;
        pos += (size_t)snprintf(buf + pos, cap - pos, "#%u\n%c!\n",
                                t * 5u, (t & 1u) ? '1' : '0');
        if ((t % 3u) == 0) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "%c#\n",
                                    ((rng >> 8) & 1u) ? '1' : '0');
        }
        if ((t % 5u) == 0) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "%c$\n",
                                    ((rng >> 12) & 1u) ? '1' : '0');
        }
        if ((t & 1u) == 0) {
            char bits[9];
            uint32_t d = (rng >> 16) & 0xffu;
            for (int b = 7; b >= 0; b--) bits[7 - b] = ((d >> b) & 1u) ? '1' : '0';
            bits[8] = '\0';
            pos += (size_t)snprintf(buf + pos, cap - pos, "b%s %%\n", bits);
        }
        if ((t % 4u) == 0) {
            char abits[17];
            uint32_t a = (rng >> 4) & 0xffffu;
            for (int b = 15; b >= 0; b--) abits[15 - b] = ((a >> b) & 1u) ? '1' : '0';
            abits[16] = '\0';
            pos += (size_t)snprintf(buf + pos, cap - pos, "b%s &\n", abits);
        }
    }

    *out_len = pos;
    return buf;
}

static uint64_t bench_kernel(int zero, const char *vcd_buf, size_t vcd_len) {
    VcdState st;
    vcd_parse(&st, vcd_buf + zero, vcd_len);
    return st.checksum ^ st.total_events;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb");
        if (!f) {
            fprintf(stderr, "Failed to open %s\n", argv[1]);
            return 1;
        }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *buf = (char *)malloc((size_t)sz + 1);
        if (!buf) { fclose(f); return 1; }
        size_t nread = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        buf[nread] = '\0';

        VcdState st;
        vcd_parse(&st, buf, nread);
        printf("signals=%d events=%llu checksum=%016llx\n",
               st.num_sigs,
               (unsigned long long)st.total_events,
               (unsigned long long)st.checksum);
        for (int i = 0; i < st.num_sigs; i++) {
            printf("  sig[%d] id=%s width=%u toggles=%llu high_time=%llu glitches=%llu\n",
                   i, st.sigs[i].id, st.sigs[i].width,
                   (unsigned long long)st.sigs[i].toggles,
                   (unsigned long long)st.sigs[i].high_time,
                   (unsigned long long)st.sigs[i].glitch_count);
        }
        free(buf);
        return 0;
    }

    size_t vcd_len = 0;
    char *vcd_buf = generate_synthetic_vcd(&vcd_len);
    if (!vcd_buf) return 1;

    const int WARMUP = 15;
    const int TIMED = 80;

    for (int w = 0; w < WARMUP; w++) {
        _bench_sink = bench_kernel(_bench_zero, vcd_buf, vcd_len);
    }

    double t0 = now_ms();
    uint64_t chk = 0;
    for (int it = 0; it < TIMED; it++) {
        chk = bench_kernel(_bench_zero, vcd_buf, vcd_len);
        _bench_sink = chk;
    }
    double t1 = now_ms();

    printf("%llu %.6f\n", (unsigned long long)chk, (t1 - t0) / (double)TIMED);
    free(vcd_buf);
    return 0;
}
