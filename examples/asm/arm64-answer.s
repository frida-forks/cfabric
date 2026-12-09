.text
.globl main
.globl _main

// Keep both spellings so this runs in the JIT and links as ELF or Mach-O.
main:
_main:
    mov x0, #17
    mov x1, #25
    add x0, x0, x1
    ret
