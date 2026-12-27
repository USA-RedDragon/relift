.set noreorder
.set noat
.text
.globl _start
.type _start, @function
_start:
#if ABI_BITS == 64
    ld $t0, 0($sp)
#else
    lw $t0, 0($sp)
#endif
    addiu $t1, $zero, 1
    bne $t0, $t1, fail
    nop
    dsll32 $t0, $t1, 0
    daddiu $t0, $t0, 9
    dsrl32 $t2, $t0, 0
    bne $t2, $t1, fail
    nop
    addiu $t0, $t0, 0
    addiu $t1, $zero, 9
    bne $t0, $t1, fail
    nop
#if ABI_BITS == 64
    dla $a1, message
#else
    la $a1, message
#endif
    addiu $a0, $zero, 1
    addiu $a2, $zero, 10
    addiu $v0, $zero, WRITE_NR
    syscall
    bne $a3, $zero, fail
    addiu $a0, $zero, 27
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
message:
    .ascii "mips wide\n"
