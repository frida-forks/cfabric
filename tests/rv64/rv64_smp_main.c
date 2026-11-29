/* Bare-metal RV64 SMP driver: the same kernel booted with -smp 1 (no helpers)
 * and -smp N (secondary harts join the parallel region) must print the same
 * checksum. Built with --bare-metal --arch=rv64 --parallel.
 *
 * The hot loop is data-parallel over `y` and writes only a[y], so the automatic
 * splitter accepts it; `sum` is an integer reduction folded per chunk.
 */
#include <stdint.h>

#define UART0 0x10000000ULL
/* Handshake block published by the boot stub (src/bm_rv64.c). The dispatcher
 * sets one byte per hart that actually took a chunk. */
#define SYNC_HARTS ((volatile uint8_t *)0x80000440ULL)
#define N     6000

static void uart_putc(char c) { *(volatile uint8_t *)UART0 = (uint8_t)c; }
static void uart_puts(const char *s) { while (*s) uart_putc(*s++); }
static void uart_put_hex(uint64_t v) {
    static const char digits[] = "0123456789abcdef";
    uart_puts("0x");
    for (int i = 60; i >= 0; i -= 4) uart_putc(digits[(v >> i) & 0xF]);
}

static uint64_t a[N];

int kmain(void) {
    /* Captured pointer, not a direct global store: the splitter treats a store
     * through an outer pointer as long as its index is the induction variable
     * (R1). a[y] here is disjoint across chunks, so this is a real doall. */
    uint64_t *p = a;
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < 96; x++) {
            p[y] += ((uint64_t)(y ^ x) * 3u) >> 1;
        }
    }
    /* Integer reduction: folded from per-chunk partials. */
    uint64_t sum = 0;
    for (int y = 0; y < N; y++) {
        sum += p[y];
    }
    uart_puts("sum=");
    uart_put_hex(sum);
    uint64_t mask = 0;
    for (int h = 0; h < 8; h++) {
        if (SYNC_HARTS[h]) mask |= (uint64_t)1 << h;
    }
    uart_puts(" harts=");
    uart_put_hex(mask);
    uart_puts("\nDONE\n");
    return 0;
}
