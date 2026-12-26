    .text
    .globl _start
    .type _start, @function
_start:
    mflr 0
    std 0, 16(1)
    stdu 1, -128(1)
    std 2, 24(1)
    li 2, 0
    oris 2, 2, .TOC.@high
    ori 2, 2, .TOC.@l
    bl prog_main
    nop
    ld 2, 24(1)
    addi 1, 1, 128
    ld 0, 16(1)
    mtlr 0
#ifdef XEX
    blr
#else
    li 0, 1
    sc
    b .
#endif
    .size _start, . - _start

#ifdef XEX
    .globl DbgPrint
    .type DbgPrint, @function
    .p2align 4
DbgPrint:
    .long 0x01000003
    nop
    nop
    blr
    .size DbgPrint, . - DbgPrint
#endif
