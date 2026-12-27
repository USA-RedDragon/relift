.set noreorder
.set noat
.text
.globl _start
_start:
    lui $s0, %hi(words)
    addiu $s0, $s0, %lo(words)
    addiu $t0, $zero, 42
    sc $t0, 0($s0)
    bne $t0, $zero, fail
    nop
    ll $t0, 0($s0)
    lui $t1, 0x8123
    addiu $t1, $t1, 0x4567
    bne $t0, $t1, fail
    nop
    addiu $t0, $t0, 1
    sc $t0, 0($s0)
    addiu $t1, $zero, 1
    bne $t0, $t1, fail
    nop
    lw $t0, 0($s0)
    lui $t1, 0x8123
    addiu $t1, $t1, 0x4568
    bne $t0, $t1, fail
    nop
    addiu $t0, $zero, 55
    sc $t0, 0($s0)
    bne $t0, $zero, fail
    nop
    ll $t0, 0($s0)
    sc $t0, 4($s0)
    bne $t0, $zero, fail
    nop
    lw $t0, 4($s0)
    lui $t1, 0x7284
    addiu $t1, $t1, -27483
    bne $t0, $t1, fail
    nop
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 10
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 21
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.data
.align 2
words:
    .word 0x81234567, 0x728394a5
.section .rodata
message:
    .ascii "mips llsc\n"
