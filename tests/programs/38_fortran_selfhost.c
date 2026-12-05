/* ============================================================================
 * 38_fortran_selfhost.c — Self-Hosting Mini-Fortran Compiler + Stack VM
 *
 * 3-Stage Fixed-Point Bootstrap:
 *   Stage 0 (C99 compiled by CFabric): compiles F_COMPILER_SRC -> BC_1
 *   Stage 1 (BC_1 on Stack VM):        compiles F_COMPILER_SRC -> BC_2
 *   Fixed-Point Verification:          asserts BC_1 == BC_2 word-for-word!
 *   Stage 2 (BC_2 on Stack VM):        compiles F_TEST_PROG    -> P_2
 *   Payload Verification:              asserts P_0 == P_2 and runs P_2 on VM.
 *
 * Also supports -DBENCH_ITERS=N for hot-P-core self-host runtime benchmarking.
 * ============================================================================ */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef BENCH_ITERS
#include <time.h>
#endif

/* ---- Stack VM ISA (19 opcodes) -------------------------------------------- */
enum {
    OP_HALT  = 0,
    OP_PUSH  = 1,  /* imm */
    OP_LOAD  = 2,  /* var 0..25 */
    OP_STORE = 3,  /* var 0..25 */
    OP_SRCLD = 4,  /* pop i -> push src[i] */
    OP_MEMLD = 5,  /* pop i -> push mem[i] */
    OP_MEMST = 6,  /* pop val, pop i -> mem[i] = val */
    OP_ADD   = 7,
    OP_SUB   = 8,
    OP_MUL   = 9,
    OP_DIV   = 10,
    OP_EQ    = 11,
    OP_NE    = 12,
    OP_LT    = 13,
    OP_GT    = 14,
    OP_JMP   = 15, /* target */
    OP_JZ    = 16, /* target */
    OP_EMIT  = 17, /* pop w -> out[out_len++] = w */
    OP_PATCH = 18, /* pop val, pop addr -> out[addr] = val */
    OP_PRINT = 19  /* pop val -> fold into checksum */
};

#define MAX_BC   8192
#define MAX_MEM  4096
#define MAX_STK  256

typedef struct {
    int64_t  out[MAX_BC];
    int      out_len;
    uint64_t print_hash;
    int      print_cnt;
    int64_t  last_print;
} VmResult;

static int64_t g_vm_mem[MAX_MEM];

static void vm_exec(const int64_t *code, int code_len,
                    const char *src, int src_len, VmResult *res) {
    int64_t vars[26];
    int64_t stk[MAX_STK];
    for (int i = 0; i < 26; i++) vars[i] = 0;
    int sp = 0, pc = 0;
    res->out_len = 0;
    res->print_hash = 1469598103934665603ULL;
    res->print_cnt = 0;
    res->last_print = 0;

    for (;;) {
        if (pc < 0 || pc >= code_len) break;
        int64_t op = code[pc++];
        switch (op) {
        case OP_HALT:
            return;
        case OP_PUSH:
            stk[sp++] = code[pc++];
            break;
        case OP_LOAD:
            stk[sp++] = vars[code[pc++]];
            break;
        case OP_STORE:
            vars[code[pc++]] = stk[--sp];
            break;
        case OP_SRCLD: {
            int64_t idx = stk[--sp];
            stk[sp++] = (idx >= 0 && idx < src_len) ? (int64_t)(unsigned char)src[idx] : 0;
            break;
        }
        case OP_MEMLD: {
            int64_t idx = stk[--sp];
            stk[sp++] = g_vm_mem[idx];
            break;
        }
        case OP_MEMST: {
            int64_t val = stk[--sp];
            int64_t idx = stk[--sp];
            g_vm_mem[idx] = val;
            break;
        }
        case OP_ADD: { int64_t b = stk[--sp]; stk[sp - 1] += b; break; }
        case OP_SUB: { int64_t b = stk[--sp]; stk[sp - 1] -= b; break; }
        case OP_MUL: { int64_t b = stk[--sp]; stk[sp - 1] *= b; break; }
        case OP_DIV: { int64_t b = stk[--sp]; stk[sp - 1] /= b; break; }
        case OP_EQ:  { int64_t b = stk[--sp]; stk[sp - 1] = (stk[sp - 1] == b) ? 1 : 0; break; }
        case OP_NE:  { int64_t b = stk[--sp]; stk[sp - 1] = (stk[sp - 1] != b) ? 1 : 0; break; }
        case OP_LT:  { int64_t b = stk[--sp]; stk[sp - 1] = (stk[sp - 1] <  b) ? 1 : 0; break; }
        case OP_GT:  { int64_t b = stk[--sp]; stk[sp - 1] = (stk[sp - 1] >  b) ? 1 : 0; break; }
        case OP_JMP:
            pc = (int)code[pc];
            break;
        case OP_JZ: {
            int64_t tgt = code[pc++];
            if (stk[--sp] == 0) pc = (int)tgt;
            break;
        }
        case OP_EMIT:
            res->out[res->out_len++] = stk[--sp];
            break;
        case OP_PATCH: {
            int64_t val = stk[--sp];
            int64_t addr = stk[--sp];
            res->out[addr] = val;
            break;
        }
        case OP_PRINT: {
            int64_t val = stk[--sp];
            res->last_print = val;
            res->print_cnt++;
            res->print_hash ^= (uint64_t)val;
            res->print_hash *= 1099511628211ULL;
            break;
        }
        default:
            return;
        }
    }
}

/* ---- Stage-0 Mini-Fortran Compiler in C99 --------------------------------- */
/* Exact same algorithm as F_COMPILER_SRC below so BC_1 == BC_2 word-for-word. */
static int compile_fortran_c99(const char *src, int len, int64_t *out) {
    int p = 0;        /* source cursor */
    int o = 0;        /* output bytecode length */
    int sp = 0;       /* control-flow stack pointer */
    int cf_stk[64];   /* control-flow stack (loop/if patch addresses) */

    while (p < len) {
        /* Skip spaces, tabs, CR, LF */
        while (p < len && (src[p] == ' ' || src[p] == '\n' || src[p] == '\r' || src[p] == '\t')) p++;
        if (p >= len) break;
        /* Comment line starting with '!' */
        if (src[p] == '!') {
            while (p < len && src[p] != '\n') p++;
            continue;
        }
        int c0 = (unsigned char)src[p];
        int c1 = (p + 1 < len) ? (unsigned char)src[p + 1] : 0;

        /* END (not ENDIF/ENDDO) */
        if (c0 == 'E' && c1 == 'N' && (p + 2 < len && src[p + 2] == 'D') &&
            (p + 3 >= len || src[p + 3] == '\n' || src[p + 3] == ' ' || src[p + 3] == '\r')) {
            out[o++] = OP_HALT;
            break;
        }
        /* ENDIF */
        if (c0 == 'E' && c1 == 'N' && p + 3 < len && src[p + 3] == 'I') {
            p += 5;
            sp--;
            out[cf_stk[sp]] = o;
            continue;
        }
        /* ENDDO */
        if (c0 == 'E' && c1 == 'N' && p + 3 < len && src[p + 3] == 'D') {
            p += 5;
            sp--;
            int jz_pos = cf_stk[sp];
            sp--;
            int loop_top = cf_stk[sp];
            out[o++] = OP_JMP;
            out[o++] = loop_top;
            out[jz_pos] = o;
            continue;
        }
        /* ELSE */
        if (c0 == 'E' && c1 == 'L') {
            p += 4;
            sp--;
            int jz_pos = cf_stk[sp];
            out[o++] = OP_JMP;
            cf_stk[sp++] = o;
            out[o++] = 0;
            out[jz_pos] = o;
            continue;
        }
        /* IF (V) THEN */
        if (c0 == 'I' && c1 == 'F') {
            while (p < len && src[p] != '(') p++;
            p++; /* skip '(' */
            int v = (unsigned char)src[p] - 'A';
            while (p < len && src[p] != '\n') p++;
            out[o++] = OP_LOAD;
            out[o++] = v;
            out[o++] = OP_JZ;
            cf_stk[sp++] = o;
            out[o++] = 0;
            continue;
        }
        /* DO WHILE (V) */
        if (c0 == 'D' && c1 == 'O') {
            while (p < len && src[p] != '(') p++;
            p++; /* skip '(' */
            int v = (unsigned char)src[p] - 'A';
            while (p < len && src[p] != '\n') p++;
            cf_stk[sp++] = o;
            out[o++] = OP_LOAD;
            out[o++] = v;
            out[o++] = OP_JZ;
            cf_stk[sp++] = o;
            out[o++] = 0;
            continue;
        }
        /* EMIT V */
        if (c0 == 'E' && c1 == 'M') {
            p += 5;
            int v = (unsigned char)src[p] - 'A';
            while (p < len && src[p] != '\n') p++;
            out[o++] = OP_LOAD;
            out[o++] = v;
            out[o++] = OP_EMIT;
            continue;
        }
        /* PATCH A B */
        if (c0 == 'P' && c1 == 'A') {
            p += 6;
            int a = (unsigned char)src[p] - 'A';
            p += 2;
            int b = (unsigned char)src[p] - 'A';
            while (p < len && src[p] != '\n') p++;
            out[o++] = OP_LOAD;
            out[o++] = a;
            out[o++] = OP_LOAD;
            out[o++] = b;
            out[o++] = OP_PATCH;
            continue;
        }
        /* PRINT V */
        if (c0 == 'P' && c1 == 'R') {
            p += 6;
            int v = (unsigned char)src[p] - 'A';
            while (p < len && src[p] != '\n') p++;
            out[o++] = OP_LOAD;
            out[o++] = v;
            out[o++] = OP_PRINT;
            continue;
        }
        /* MEM(I) = V */
        if (c0 == 'M' && c1 == 'E') {
            p += 4;
            int iv = (unsigned char)src[p] - 'A';
            p += 5; /* skip ") = " */
            int vv = (unsigned char)src[p] - 'A';
            while (p < len && src[p] != '\n') p++;
            out[o++] = OP_LOAD;
            out[o++] = iv;
            out[o++] = OP_LOAD;
            out[o++] = vv;
            out[o++] = OP_MEMST;
            continue;
        }
        /* Assignment: V = <rhs> */
        int lhs = c0 - 'A';
        p += 4; /* skip "V = " */
        int r0 = (unsigned char)src[p];
        int r1 = (p + 1 < len) ? (unsigned char)src[p + 1] : 0;
        if (r0 == 'S' && r1 == 'R') {
            /* SRC(I) */
            p += 4;
            int iv = (unsigned char)src[p] - 'A';
            out[o++] = OP_LOAD;
            out[o++] = iv;
            out[o++] = OP_SRCLD;
        } else if (r0 == 'M' && r1 == 'E') {
            /* MEM(I) */
            p += 4;
            int iv = (unsigned char)src[p] - 'A';
            out[o++] = OP_LOAD;
            out[o++] = iv;
            out[o++] = OP_MEMLD;
        } else if (r0 >= '0' && r0 <= '9') {
            /* Integer literal */
            int64_t num = 0;
            while (p < len && src[p] >= '0' && src[p] <= '9') {
                num = num * 10 + (src[p] - '0');
                p++;
            }
            out[o++] = OP_PUSH;
            out[o++] = num;
        } else {
            /* Variable A [op B] */
            int a = r0 - 'A';
            out[o++] = OP_LOAD;
            out[o++] = a;
            p++;
            if (p < len && src[p] == ' ') {
                p++;
                int opch = (unsigned char)src[p];
                if (opch == '+' || opch == '-' || opch == '*' || opch == '/') {
                    p += 2;
                    int b = (unsigned char)src[p] - 'A';
                    out[o++] = OP_LOAD;
                    out[o++] = b;
                    if (opch == '+') out[o++] = OP_ADD;
                    else if (opch == '-') out[o++] = OP_SUB;
                    else if (opch == '*') out[o++] = OP_MUL;
                    else out[o++] = OP_DIV;
                } else if (opch == '.') {
                    int op2 = (unsigned char)src[p + 1];
                    p += 5; /* skip ".EQ. " */
                    int b = (unsigned char)src[p] - 'A';
                    out[o++] = OP_LOAD;
                    out[o++] = b;
                    if (op2 == 'E') out[o++] = OP_EQ;
                    else if (op2 == 'N') out[o++] = OP_NE;
                    else if (op2 == 'L') out[o++] = OP_LT;
                    else out[o++] = OP_GT;
                }
            }
        }
        out[o++] = OP_STORE;
        out[o++] = lhs;
        while (p < len && src[p] != '\n') p++;
    }
    return o;
}

/* ---- Stage-1: Mini-Fortran Compiler written IN Mini-Fortran! -------------- */
/* Registers: P=cursor, O=out_len, S=cf_sp, R=running, C=c0, D=c1, T=tmp, ... */
static const char F_COMPILER_SRC[] =
"P = 0\n"
"O = 0\n"
"S = 0\n"
"R = 1\n"
"Z = 0\n"
"U = 1\n"
"DO WHILE (R)\n"
"  C = SRC(P)\n"
"  W = 1\n"
"  DO WHILE (W)\n"
"    K = 32\n"
"    T = C .EQ. K\n"
"    K = 10\n"
"    Q = C .EQ. K\n"
"    T = T + Q\n"
"    K = 13\n"
"    Q = C .EQ. K\n"
"    T = T + Q\n"
"    K = 9\n"
"    Q = C .EQ. K\n"
"    T = T + Q\n"
"    IF (T) THEN\n"
"      P = P + U\n"
"      C = SRC(P)\n"
"    ELSE\n"
"      W = 0\n"
"    ENDIF\n"
"  ENDDO\n"
"  T = C .EQ. Z\n"
"  IF (T) THEN\n"
"    R = 0\n"
"  ELSE\n"
"    K = 33\n"
"    T = C .EQ. K\n"
"    IF (T) THEN\n"
"      W = 1\n"
"      DO WHILE (W)\n"
"        C = SRC(P)\n"
"        K = 10\n"
"        T = C .EQ. K\n"
"        Q = C .EQ. Z\n"
"        T = T + Q\n"
"        IF (T) THEN\n"
"          W = 0\n"
"        ELSE\n"
"          P = P + U\n"
"        ENDIF\n"
"      ENDDO\n"
"    ELSE\n"
"      Q = P + U\n"
"      D = SRC(Q)\n"
"      H = 0\n"
"      K = 69\n"
"      T = C .EQ. K\n"
"      K = 78\n"
"      Q = D .EQ. K\n"
"      T = T * Q\n"
"      IF (T) THEN\n"
"        H = 1\n"
"        K = 3\n"
"        Q = P + K\n"
"        E = SRC(Q)\n"
"        K = 73\n"
"        T = E .EQ. K\n"
"        IF (T) THEN\n"
"          K = 5\n"
"          P = P + K\n"
"          S = S - U\n"
"          A = MEM(S)\n"
"          PATCH A O\n"
"        ELSE\n"
"          K = 68\n"
"          T = E .EQ. K\n"
"          IF (T) THEN\n"
"            K = 5\n"
"            P = P + K\n"
"            S = S - U\n"
"            A = MEM(S)\n"
"            S = S - U\n"
"            B = MEM(S)\n"
"            K = 15\n"
"            EMIT K\n"
"            EMIT B\n"
"            K = 2\n"
"            O = O + K\n"
"            PATCH A O\n"
"          ELSE\n"
"            EMIT Z\n"
"            O = O + U\n"
"            R = 0\n"
"          ENDIF\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 69\n"
"        T = C .EQ. K\n"
"        K = 76\n"
"        Q = D .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          H = 1\n"
"          K = 4\n"
"          P = P + K\n"
"          S = S - U\n"
"          A = MEM(S)\n"
"          K = 15\n"
"          EMIT K\n"
"          O = O + U\n"
"          MEM(S) = O\n"
"          S = S + U\n"
"          EMIT Z\n"
"          O = O + U\n"
"          PATCH A O\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 73\n"
"        T = C .EQ. K\n"
"        K = 70\n"
"        Q = D .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          H = 1\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 40\n"
"            T = E .EQ. K\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          P = P + U\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          V = E - K\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 10\n"
"            T = E .EQ. K\n"
"            Q = E .EQ. Z\n"
"            T = T + Q\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          K = 2\n"
"          EMIT K\n"
"          EMIT V\n"
"          K = 16\n"
"          EMIT K\n"
"          K = 3\n"
"          O = O + K\n"
"          MEM(S) = O\n"
"          S = S + U\n"
"          EMIT Z\n"
"          O = O + U\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 68\n"
"        T = C .EQ. K\n"
"        K = 79\n"
"        Q = D .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          H = 1\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 40\n"
"            T = E .EQ. K\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          P = P + U\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          V = E - K\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 10\n"
"            T = E .EQ. K\n"
"            Q = E .EQ. Z\n"
"            T = T + Q\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          MEM(S) = O\n"
"          S = S + U\n"
"          K = 2\n"
"          EMIT K\n"
"          EMIT V\n"
"          K = 16\n"
"          EMIT K\n"
"          K = 3\n"
"          O = O + K\n"
"          MEM(S) = O\n"
"          S = S + U\n"
"          EMIT Z\n"
"          O = O + U\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 69\n"
"        T = C .EQ. K\n"
"        K = 77\n"
"        Q = D .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          H = 1\n"
"          K = 5\n"
"          P = P + K\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          V = E - K\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 10\n"
"            T = E .EQ. K\n"
"            Q = E .EQ. Z\n"
"            T = T + Q\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          K = 2\n"
"          EMIT K\n"
"          EMIT V\n"
"          K = 17\n"
"          EMIT K\n"
"          K = 3\n"
"          O = O + K\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 80\n"
"        T = C .EQ. K\n"
"        K = 65\n"
"        Q = D .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          H = 1\n"
"          K = 6\n"
"          P = P + K\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          A = E - K\n"
"          K = 2\n"
"          P = P + K\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          B = E - K\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 10\n"
"            T = E .EQ. K\n"
"            Q = E .EQ. Z\n"
"            T = T + Q\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          K = 2\n"
"          EMIT K\n"
"          EMIT A\n"
"          EMIT K\n"
"          EMIT B\n"
"          K = 18\n"
"          EMIT K\n"
"          K = 5\n"
"          O = O + K\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 80\n"
"        T = C .EQ. K\n"
"        K = 82\n"
"        Q = D .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          H = 1\n"
"          K = 6\n"
"          P = P + K\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          V = E - K\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 10\n"
"            T = E .EQ. K\n"
"            Q = E .EQ. Z\n"
"            T = T + Q\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          K = 2\n"
"          EMIT K\n"
"          EMIT V\n"
"          K = 19\n"
"          EMIT K\n"
"          K = 3\n"
"          O = O + K\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 77\n"
"        T = C .EQ. K\n"
"        K = 69\n"
"        Q = D .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          H = 1\n"
"          K = 4\n"
"          P = P + K\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          A = E - K\n"
"          K = 5\n"
"          P = P + K\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          B = E - K\n"
"          W = 1\n"
"          DO WHILE (W)\n"
"            E = SRC(P)\n"
"            K = 10\n"
"            T = E .EQ. K\n"
"            Q = E .EQ. Z\n"
"            T = T + Q\n"
"            IF (T) THEN\n"
"              W = 0\n"
"            ELSE\n"
"              P = P + U\n"
"            ENDIF\n"
"          ENDDO\n"
"          K = 2\n"
"          EMIT K\n"
"          EMIT A\n"
"          EMIT K\n"
"          EMIT B\n"
"          K = 6\n"
"          EMIT K\n"
"          K = 5\n"
"          O = O + K\n"
"        ENDIF\n"
"      ENDIF\n"
"      Q = H .EQ. Z\n"
"      IF (Q) THEN\n"
"        K = 65\n"
"        L = C - K\n"
"        K = 4\n"
"        P = P + K\n"
"        E = SRC(P)\n"
"        Q = P + U\n"
"        F = SRC(Q)\n"
"        K = 83\n"
"        T = E .EQ. K\n"
"        K = 82\n"
"        Q = F .EQ. K\n"
"        T = T * Q\n"
"        IF (T) THEN\n"
"          K = 4\n"
"          P = P + K\n"
"          E = SRC(P)\n"
"          K = 65\n"
"          V = E - K\n"
"          K = 2\n"
"          EMIT K\n"
"          EMIT V\n"
"          K = 4\n"
"          EMIT K\n"
"          K = 3\n"
"          O = O + K\n"
"        ELSE\n"
"          K = 77\n"
"          T = E .EQ. K\n"
"          K = 69\n"
"          Q = F .EQ. K\n"
"          T = T * Q\n"
"          IF (T) THEN\n"
"            K = 4\n"
"            P = P + K\n"
"            E = SRC(P)\n"
"            K = 65\n"
"            V = E - K\n"
"            K = 2\n"
"            EMIT K\n"
"            EMIT V\n"
"            K = 5\n"
"            EMIT K\n"
"            K = 3\n"
"            O = O + K\n"
"          ELSE\n"
"            K = 47\n"
"            T = E .GT. K\n"
"            K = 58\n"
"            Q = E .LT. K\n"
"            T = T * Q\n"
"            IF (T) THEN\n"
"              N = 0\n"
"              W = 1\n"
"              DO WHILE (W)\n"
"                E = SRC(P)\n"
"                K = 47\n"
"                T = E .GT. K\n"
"                K = 58\n"
"                Q = E .LT. K\n"
"                T = T * Q\n"
"                IF (T) THEN\n"
"                  K = 10\n"
"                  N = N * K\n"
"                  K = 48\n"
"                  Q = E - K\n"
"                  N = N + Q\n"
"                  P = P + U\n"
"                ELSE\n"
"                  W = 0\n"
"                ENDIF\n"
"              ENDDO\n"
"              EMIT U\n"
"              EMIT N\n"
"              K = 2\n"
"              O = O + K\n"
"            ELSE\n"
"              K = 65\n"
"              A = E - K\n"
"              K = 2\n"
"              EMIT K\n"
"              EMIT A\n"
"              O = O + K\n"
"              P = P + U\n"
"              E = SRC(P)\n"
"              K = 32\n"
"              T = E .EQ. K\n"
"              IF (T) THEN\n"
"                P = P + U\n"
"                G = SRC(P)\n"
"                K = 46\n"
"                T = G .EQ. K\n"
"                IF (T) THEN\n"
"                  Q = P + U\n"
"                  G = SRC(Q)\n"
"                  K = 5\n"
"                  P = P + K\n"
"                  E = SRC(P)\n"
"                  K = 65\n"
"                  B = E - K\n"
"                  K = 2\n"
"                  EMIT K\n"
"                  EMIT B\n"
"                  K = 69\n"
"                  T = G .EQ. K\n"
"                  IF (T) THEN\n"
"                    K = 11\n"
"                    EMIT K\n"
"                  ELSE\n"
"                    K = 78\n"
"                    T = G .EQ. K\n"
"                    IF (T) THEN\n"
"                      K = 12\n"
"                      EMIT K\n"
"                    ELSE\n"
"                      K = 76\n"
"                      T = G .EQ. K\n"
"                      IF (T) THEN\n"
"                        K = 13\n"
"                        EMIT K\n"
"                      ELSE\n"
"                        K = 14\n"
"                        EMIT K\n"
"                      ENDIF\n"
"                    ENDIF\n"
"                  ENDIF\n"
"                  K = 3\n"
"                  O = O + K\n"
"                ELSE\n"
"                  K = 2\n"
"                  P = P + K\n"
"                  E = SRC(P)\n"
"                  K = 65\n"
"                  B = E - K\n"
"                  K = 2\n"
"                  EMIT K\n"
"                  EMIT B\n"
"                  K = 43\n"
"                  T = G .EQ. K\n"
"                  IF (T) THEN\n"
"                    K = 7\n"
"                    EMIT K\n"
"                  ELSE\n"
"                    K = 45\n"
"                    T = G .EQ. K\n"
"                    IF (T) THEN\n"
"                      K = 8\n"
"                      EMIT K\n"
"                    ELSE\n"
"                      K = 42\n"
"                      T = G .EQ. K\n"
"                      IF (T) THEN\n"
"                        K = 9\n"
"                        EMIT K\n"
"                      ELSE\n"
"                        K = 10\n"
"                        EMIT K\n"
"                      ENDIF\n"
"                    ENDIF\n"
"                  ENDIF\n"
"                  K = 3\n"
"                  O = O + K\n"
"                ENDIF\n"
"              ENDIF\n"
"            ENDIF\n"
"          ENDIF\n"
"        ENDIF\n"
"        K = 3\n"
"        EMIT K\n"
"        EMIT L\n"
"        K = 2\n"
"        O = O + K\n"
"        W = 1\n"
"        DO WHILE (W)\n"
"          E = SRC(P)\n"
"          K = 10\n"
"          T = E .EQ. K\n"
"          Q = E .EQ. Z\n"
"          T = T + Q\n"
"          IF (T) THEN\n"
"            W = 0\n"
"          ELSE\n"
"            P = P + U\n"
"          ENDIF\n"
"        ENDDO\n"
"      ENDIF\n"
"    ENDIF\n"
"  ENDIF\n"
"ENDDO\n"
"END\n";

/* ---- Payload Mini-Fortran program: Factorial(10) + Fib(20) + SumSq(50) ---- */
static const char F_TEST_PROG[] =
"! Factorial(10)\n"
"N = 10\n"
"F = 1\n"
"I = 1\n"
"U = 1\n"
"C = I .LT. N\n"
"T = I .EQ. N\n"
"C = C + T\n"
"DO WHILE (C)\n"
"  F = F * I\n"
"  I = I + U\n"
"  C = I .LT. N\n"
"  T = I .EQ. N\n"
"  C = C + T\n"
"ENDDO\n"
"PRINT F\n"
"! Fibonacci(20)\n"
"A = 0\n"
"B = 1\n"
"I = 0\n"
"N = 20\n"
"C = I .LT. N\n"
"DO WHILE (C)\n"
"  T = A + B\n"
"  A = B\n"
"  B = T\n"
"  I = I + U\n"
"  C = I .LT. N\n"
"ENDDO\n"
"PRINT A\n"
"! Sum of squares 1..50\n"
"S = 0\n"
"I = 1\n"
"N = 51\n"
"C = I .LT. N\n"
"DO WHILE (C)\n"
"  T = I * I\n"
"  S = S + T\n"
"  I = I + U\n"
"  C = I .LT. N\n"
"ENDDO\n"
"PRINT S\n"
"END\n";

static int64_t g_bc1[MAX_BC];
static int64_t g_p0[MAX_BC];
static VmResult g_res1, g_res2, g_run0, g_run2;

#ifdef BENCH_ITERS
static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}
#endif

int main(void) {
    int fcomp_len = (int)strlen(F_COMPILER_SRC);
    int ftest_len = (int)strlen(F_TEST_PROG);

    /* Stage 0: C99 compiler compiles the Mini-Fortran compiler -> BC_1 */
    int len1 = compile_fortran_c99(F_COMPILER_SRC, fcomp_len, g_bc1);

    /* Stage 1: BC_1 runs on Stack VM and compiles F_COMPILER_SRC -> BC_2 */
    vm_exec(g_bc1, len1, F_COMPILER_SRC, fcomp_len, &g_res1);

    /* Fixed-point check: BC_1 == BC_2 word-for-word! */
    int fp_ok = (len1 == g_res1.out_len) ? 1 : 0;
    for (int i = 0; fp_ok && i < len1; i++) {
        if (g_bc1[i] != g_res1.out[i]) fp_ok = 0;
    }

    /* Stage 2: BC_2 compiles F_TEST_PROG -> P_2, compare with Stage 0 -> P_0 */
    int plen0 = compile_fortran_c99(F_TEST_PROG, ftest_len, g_p0);
    vm_exec(g_res1.out, g_res1.out_len, F_TEST_PROG, ftest_len, &g_res2);

    int pay_ok = (plen0 == g_res2.out_len) ? 1 : 0;
    for (int i = 0; pay_ok && i < plen0; i++) {
        if (g_p0[i] != g_res2.out[i]) pay_ok = 0;
    }

    /* Execute P_0 and P_2 on Stack VM and verify identical output */
    vm_exec(g_p0, plen0, "", 0, &g_run0);
    vm_exec(g_res2.out, g_res2.out_len, "", 0, &g_run2);
    int run_ok = (g_run0.print_hash == g_run2.print_hash &&
                  g_run0.print_cnt == 3 && g_run0.last_print == 42925) ? 1 : 0;

#ifdef BENCH_ITERS
    /* Warmup + timed self-hosting compilations (BC_1 compiling F_COMPILER_SRC -> BC_2) */
    for (int w = 0; w < 20; w++) {
        vm_exec(g_bc1, len1, F_COMPILER_SRC, fcomp_len, &g_res1);
    }
    double t0 = now_ms();
    uint64_t chk = 0;
    for (int it = 0; it < BENCH_ITERS; it++) {
        vm_exec(g_bc1, len1, F_COMPILER_SRC, fcomp_len, &g_res1);
        chk ^= (uint64_t)g_res1.out_len + (uint64_t)g_res1.out[g_res1.out_len - 1];
    }
    double t1 = now_ms();
    printf("SELFHOST=%d PAYLOAD=%d RUN=%d BC_LEN=%d CHK=%llu MS=%.6f\n",
           fp_ok, pay_ok, run_ok, len1, (unsigned long long)(g_run2.print_hash ^ chk),
           (t1 - t0) / (double)BENCH_ITERS);
#else
    printf("stage0_bc=%d stage1_bc=%d fixed_point=%d payload_bc=%d payload_match=%d run_ok=%d hash=%llu\n",
           len1, g_res1.out_len, fp_ok, g_res2.out_len, pay_ok, run_ok,
           (unsigned long long)g_run2.print_hash);
#endif
    return (fp_ok && pay_ok && run_ok) ? 0 : 1;
}
