/* Bare-Metal x86-64 Long Mode Kernel written in C and compiled by CFabric!
 * Build: ./cfabric --bare-metal --arch=x64 -o examples/c/cos_x64.elf examples/c/cos_kernel_x64.c
 * Boot:  qemu-system-x86_64 -nographic -no-reboot -kernel examples/c/cos_x64.elf
 */
#include <stdint.h>
#include <cfabric/mmio.h>

#define COM1_DATA 0x3F8
#define COM1_LSR  0x3FD

static void com1_putc(char c) {
    while ((io_inb(COM1_LSR) & 0x20) == 0) { }
    io_outb(COM1_DATA, (uint8_t)c);
}

static void com1_puts(const char *s) {
    while (*s) {
        com1_putc(*s++);
    }
}

static void com1_put_u64(uint64_t v) {
    char buf[24];
    int n = 0;
    if (v == 0) { com1_putc('0'); return; }
    while (v > 0) {
        buf[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0) com1_putc(buf[--n]);
}

int kmain(void) {
    com1_puts("CFabric x86-64 Long Mode Kernel booted!\n");
    uint64_t sum = 0;
    for (uint64_t i = 1; i <= 100; i++) sum += i;
    com1_puts("sum=");
    com1_put_u64(sum);
    com1_puts("\nShutting down QEMU...\n");
    cpu_poweroff();
    return 0;
}
