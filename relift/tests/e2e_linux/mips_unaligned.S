.set noreorder
.set noat
.text
.globl _start
.ent _start

.macro clone
    lw $t0, 0($s2)
    lw $t1, 4($s2)
    lw $t2, 8($s2)
    lw $t3, 12($s2)
    sw $t0, 0($s1)
    sw $t1, 4($s1)
    sw $t2, 8($s1)
    sw $t3, 12($s1)
    lw $s3, 16($s2)
.endm

.macro emit
    sw $s3, 0($s0)
    lw $t0, 0($s1)
    lw $t1, 4($s1)
    lw $t2, 8($s1)
    lw $t3, 12($s1)
    sw $t0, 4($s0)
    sw $t1, 8($s0)
    sw $t2, 12($s0)
    sw $t3, 16($s0)
    addiu $s0, $s0, 20
.endm

.macro single op, off
    clone
    \op $s3, \off($s4)
    emit
.endm

.macro singles op
    single \op, -8
    single \op, -7
    single \op, -6
    single \op, -5
    single \op, -4
    single \op, -3
    single \op, -2
    single \op, -1
.endm

.macro paired left, right, off, reverse
    clone
#if __MIPSEB__
    .if \reverse
    \right $s3, (\off + 3)($s4)
    \left $s3, \off($s4)
    .else
    \left $s3, \off($s4)
    \right $s3, (\off + 3)($s4)
    .endif
#elif __MIPSEL__
    .if \reverse
    \right $s3, \off($s4)
    \left $s3, (\off + 3)($s4)
    .else
    \left $s3, (\off + 3)($s4)
    \right $s3, \off($s4)
    .endif
#else
#error MIPS byte order missing
#endif
    emit
.endm

.macro pairs left, right, reverse
    paired \left, \right, -8, \reverse
    paired \left, \right, -7, \reverse
    paired \left, \right, -6, \reverse
    paired \left, \right, -5, \reverse
.endm

_start:
    lui $s0, %hi(records)
    addiu $s0, $s0, %lo(records)
    lui $s1, %hi(scratch)
    addiu $s1, $s1, %lo(scratch)
    lui $s2, %hi(seed)
    addiu $s2, $s2, %lo(seed)
    addiu $s4, $s1, 12

    singles lwl
    singles lwr
    singles swl
    singles swr
    pairs lwl, lwr, 0
    pairs lwl, lwr, 1
    pairs swl, swr, 0
    pairs swl, swr, 1

    li $v0, 4004
    li $a0, 1
    lui $a1, %hi(records)
    addiu $a1, $a1, %lo(records)
    li $a2, 48 * 20
    syscall
    bnez $a3, fail
    nop
    bne $v0, $a2, fail
    nop
    li $a0, 0
    li $v0, 4001
    syscall
fail:
    li $a0, 1
    li $v0, 4001
    syscall
.end _start

.section .rodata
.balign 4
seed:
    .byte 0xfd,0x8e,0x7b,0x0c, 0x11,0x83,0x25,0xe7
    .byte 0x49,0xdb,0x6d,0xff, 0xab,0x5c,0xcf,0x70
    .word 0x91a2b3c4

.bss
.balign 4
scratch:
    .space 16
records:
    .space 48 * 20

.section .note.GNU-stack,"",@progbits
