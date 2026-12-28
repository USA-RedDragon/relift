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
    ll $t0, 0($s0)
    sc $t0, 0($s0)
    addiu $t1, $zero, 1
    bne $t0, $t1, fail
    nop
    addiu $t0, $zero, 55
    sc $t0, 0($s0)
    move $s1, $t0
    lui $t1, 0x8123
    addiu $t1, $t1, 0x4568
    sw $t1, 0($s0)
    ll $t0, 0($s0)
    addiu $t0, $zero, 56
    sc $t0, 4($s0)
    bne $t0, $zero, fail
    nop
    lw $t0, 4($s0)
    lui $t1, 0x8123
    addiu $t1, $t1, 0x4568
    bne $t0, $t1, fail
    nop
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    beq $s1, $zero, report
    addiu $a2, $zero, 10
    addiu $a1, $a1, 10
    addiu $a2, $zero, 1
report:
    addiu $a0, $zero, 1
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
    .word 0x81234567, 0x81234568
.section .rodata
message:
    .ascii "mips llsc\nQ"
