.set noreorder
.set noat
.text
.macro test_rr branch, lhs, yes, no
    \branch \lhs, \yes, .Ltaken\@
    addiu $s0, $s0, 1
    bne $t0, $zero, fail
    sll $zero, $zero, 0
.Ltaken\@:
    \branch \lhs, \no, fail
    addiu $s0, $s0, 1
.endm
.macro test_r branch, yes, no
    \branch \yes, .Ltaken\@
    addiu $s0, $s0, 1
    bne $t0, $zero, fail
    sll $zero, $zero, 0
.Ltaken\@:
    \branch \no, fail
    addiu $s0, $s0, 1
.endm
.macro test_link branch, yes, no
    \branch \yes, .Ltaken\@
    addiu $s0, $s0, 1
.Lreturn_yes\@:
    bne $t0, $zero, fail
    sll $zero, $zero, 0
.Ltaken\@:
    lui $t3, %hi(.Lreturn_yes\@)
    addiu $t3, $t3, %lo(.Lreturn_yes\@)
    bne $ra, $t3, fail
    sll $zero, $zero, 0
    \branch \no, fail
    addiu $s0, $s0, 1
.Lreturn_no\@:
    lui $t3, %hi(.Lreturn_no\@)
    addiu $t3, $t3, %lo(.Lreturn_no\@)
    bne $ra, $t3, fail
    sll $zero, $zero, 0
.endm
.globl _start
_start:
    addiu $t0, $zero, 1
    addiu $t1, $zero, -1
    addiu $s0, $zero, 0
    beql $t0, $zero, fail
    lw $s1, 0($zero)
    test_rr beql, $t0, $t0, $zero
    test_rr bnel, $t0, $zero, $t0
    test_r blezl, $zero, $t0
    test_r bgtzl, $t0, $zero
    test_r bltzl, $t1, $zero
    test_r bgezl, $zero, $t1
    test_link bltzall, $t1, $zero
    test_link bgezall, $zero, $t1
    addiu $t2, $zero, 8
    bne $s0, $t2, fail
    sll $zero, $zero, 0
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 12
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 19
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.section .rodata
message:
    .ascii "mips likely\n"
