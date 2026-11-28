# Minimal M-mode startup for the RV64 benchmark harness (gcc/clang builds).
# CFabric emits its own equivalent stub in src/bm_rv64.c, so this file is only
# used for the reference compilers; the measured region is identical.
#
#   sp = 0x81000000 (same stack top as the CFabric bare-metal layout)
#   zero .bss, call main(), then write 0x5555 to the SiFive Test Finisher.

    .section .text.start, "ax", @progbits
    .globl _start
_start:
    csrr    t0, mhartid
    bnez    t0, .Lpark

    li      t0, 0x6000
    csrs    mstatus, t0              # mstatus.FS = Dirty (enable FPU)

    la      sp, _stack_top
    la      t0, __bss_start
    la      t1, __bss_end
.Lzloop:
    bgeu    t0, t1, .Lzend
    sd      zero, 0(t0)
    addi    t0, t0, 8
    j       .Lzloop
.Lzend:
    call    main

    li      t0, 0x100000             # SiFive Test Finisher
    li      t1, 0x5555
    sw      t1, 0(t0)
.Lpark:
    wfi
    j       .Lpark
