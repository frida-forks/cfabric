/* Bare-Metal RISC-V 64 (RV64IMAFD, M-mode) Kernel written in C and compiled by CFabric!
 * Build: ./cfabric --bare-metal --arch=rv64 -o examples/c/cos_kernel_riscv64.elf examples/c/cos_kernel_riscv64.c
 * Boot:  qemu-system-riscv64 -M virt -bios none -nographic -kernel examples/c/cos_kernel_riscv64.elf
 */
#include <stdint.h>
#include <cfabric/mmio.h>

#define NS16550A_UART0 0x10000000ULL

static void uart_putc(char c) {
    mmio_write8(NS16550A_UART0, (uint8_t)c);
}

static void uart_puts(const char *s) {
    while (*s) {
        uart_putc(*s++);
    }
}

static void uart_put_u64(uint64_t v) {
    char buf[24];
    int n = 0;
    if (v == 0) { uart_putc('0'); return; }
    while (v > 0) {
        buf[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0) uart_putc(buf[--n]);
}

int kmain(void) {
    uart_puts("CFabric RISC-V 64-bit Kernel booted!\n");
    uint64_t sum = 0;
    for (uint64_t i = 1; i <= 100; i++) sum += i;
    uart_puts("sum=");
    uart_put_u64(sum);
    uart_puts("\nShutting down via SiFive Test Finisher...\n");
    cpu_poweroff();
    return 0;
}
