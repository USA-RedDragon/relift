.set noreorder
.set noat
.text
.macro checked_cond branch, yes, no
    \branch \yes, .Ltake\@
    addiu $s0, $s0, 1
    j fail
    nop
.Ltake\@:
    \branch \no, fail
    addiu $s0, $s0, 1
.endm
.globl _start
.type _start,@function
_start:
    addiu $t0, $zero, 1
    addiu $t1, $zero, -1
    addiu $s0, $zero, 0
    beq $t0, $t0, 1f
    addiu $s0, $s0, 1
    j fail
    nop
1:
    beq $t0, $zero, fail
    addiu $s0, $s0, 1
    checked_cond blez, $zero, $t0
    checked_cond bgtz, $t0, $zero
    checked_cond bltz, $t1, $zero
    checked_cond bgez, $zero, $t1
    bltzal $t0, fail
    addiu $s0, $s0, 1
    bgezal $t1, fail
    addiu $s0, $s0, 1
    jal direct
    addiu $a0, $zero, 4
    addiu $t7, $zero, 8
    bne $v0, $t7, fail
    nop
    lui $t9, %hi(indirect)
    addiu $t9, $t9, %lo(indirect)
    jalr $ra, $t9
    addiu $a0, $v0, 1
    addiu $t7, $zero, 10
    bne $v0, $t7, fail
    nop
    addiu $t7, $zero, 12
    bne $s0, $t7, fail
    nop
    j report
    nop
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
report:
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 13
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 23
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.type direct,@function
direct:
    jr $ra
    addu $v0, $a0, $a0
.size direct, .-direct
.type indirect,@function
indirect:
    jr $ra
    addiu $v0, $a0, 1
.size indirect, .-indirect
.section .rodata
message:
    .ascii "mips control\n"
