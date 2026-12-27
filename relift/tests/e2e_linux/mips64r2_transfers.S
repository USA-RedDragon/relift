.set noreorder
.set noat
.text
.macro addr dest, label
#if ABI_BITS == 64
    dla \dest, \label
#else
    la \dest, \label
#endif
.endm
.globl _start
.type _start, @function
_start:
    daddiu $16, $zero, 0
    j 1f
    daddiu $16, $16, 1
    daddiu $16, $16, 32
1:
    addr $17, direct_resume
    jal direct
    daddiu $4, $zero, 4
direct_resume:
    daddiu $15, $zero, 8
    bne $2, $15, fail
    nop
    addr $25, indirect
    addr $17, indirect_resume
    daddiu $4, $2, 1
    jalr $31, $25
    daddiu $25, $zero, 0
indirect_resume:
    daddiu $15, $zero, 10
    bne $2, $15, fail
    nop
    daddiu $15, $zero, 1
    bne $16, $15, fail
    nop
    daddiu $4, $zero, 1
    addr $5, message
    daddiu $6, $zero, 15
    daddiu $2, $zero, WRITE_NR
    syscall
    bne $7, $zero, fail
    daddiu $4, $zero, 36
    daddiu $2, $zero, EXIT_NR
    syscall
fail:
    daddiu $4, $zero, 99
    daddiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.type direct, @function
direct:
    bne $31, $17, fail
    nop
    jr $31
    daddu $2, $4, $4
.size direct, .-direct
.type indirect, @function
indirect:
    bne $31, $17, fail
    nop
    bne $25, $zero, fail
    nop
    jr $31
    daddiu $2, $4, 1
.size indirect, .-indirect
.section .rodata
message:
    .ascii "mips transfers\n"
