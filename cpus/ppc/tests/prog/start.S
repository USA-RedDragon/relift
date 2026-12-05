    .text
    .globl _start
    .type _start, @function
_start:
#ifdef __powerpc64__
    lis 2, .TOC.@ha
    addi 2, 2, .TOC.@l
    clrrdi 1, 1, 4
    stdu 1, -128(1)
#else
    clrrwi 1, 1, 4
    stwu 1, -64(1)
#endif
    bl _start_c
    b .
