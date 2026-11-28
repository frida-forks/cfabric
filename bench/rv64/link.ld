/* Linker script for the RV64 benchmark harness (gcc/clang reference builds).
 * Mirrors the CFabric bare-metal memory map so both sides run under the same
 * QEMU virt machine limits:
 *   0x80000000  .text (entry _start)
 *   ...         .rodata / .data / .bss grow upward
 *   0x81000000  stack top (grows down)
 * The global data arena lives between .bss and the stack, so keep .bss < 12 MB.
 */
ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x80000000, LENGTH = 16M
}

SECTIONS
{
    .text : {
        KEEP(*(.text.start))
        *(.text .text.*)
    } > RAM

    .rodata : ALIGN(8) {
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
    } > RAM

    .data : ALIGN(8) {
        *(.data .data.*)
        *(.sdata .sdata.*)
    } > RAM

    .bss : ALIGN(8) {
        __bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > RAM

    . = ALIGN(16);
    _stack_top = 0x81000000;

    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame) }
}
