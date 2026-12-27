.set noreorder
.set noat
.text
.macro check value
    li $t3, \value
    bne $t2, $t3, fail
    nop
.endm
.globl _start
_start:
    li $t0, 100
    li $t1, 23
    add $t2, $t0, $t1
    check 123
    addu $t2, $t0, $t1
    check 123
    sub $t2, $t0, $t1
    check 77
    subu $t2, $t1, $t0
    check -77
    addi $t2, $t0, -5
    check 95
    mul $t2, $t0, $t1
    check 2300
    li $t0, 0x01010101
    li $t1, 0x11001100
    and $t2, $t0, $t1
    check 0x01000100
    or $t2, $t0, $t1
    check 0x11011101
    xor $t2, $t0, $t1
    check 0x10011001
    nor $t2, $t0, $t1
    check 0xeefeeefe
    andi $t2, $t0, 0x8081
    check 1
    ori $t2, $t0, 0x8081
    check 0x01018181
    xori $t2, $t0, 0x8081
    check 0x01018180
    li $t0, -2
    slt $t2, $t0, $t1
    check 1
    sltu $t2, $t0, $t1
    check 0
    slti $t2, $t0, -1
    check 1
    sltiu $t2, $t0, -1
    check 1
    clz $t2, $zero
    check 32
    clo $t2, $t0
    check 31
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 9
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 22
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.section .rodata
message:
    .ascii "mips alu\n"
