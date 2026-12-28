.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
#define CLONE 5055
#define FUTEX 5194
#define EXIT 5058
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
#define CLONE 6055
#define FUTEX 6194
#define FUTEX64 6422
#define EXIT 6058
#else
#define PTR la
#define ADD addiu
#define CLONE 4120
#define FUTEX 4238
#define FUTEX64 4422
#define EXIT 4001
#define WRITE_NR 4004
#endif
.text
.globl _start
.type _start, @function
_start:
    ADD $sp, $sp, -64
    PTR $16, state
    PTR $17, tls
    PTR $18, child_top
    addiu $8, $zero, 1
    sw $8, 4($16)
    lui $4, 0x13d
    ori $4, $4, 0x0f00
    move $5, $18
    move $6, $16
    move $7, $17
    ADD $8, $16, 4
    sw $8, 16($sp)
    addiu $2, $zero, CLONE
    syscall
.size _start, .-_start
.globl resumed
.type resumed, @function
resumed:
    bne $7, $zero, fail
    nop
    beq $2, $zero, child
    nop
    lw $8, 0($16)
    bne $8, $2, fail
    nop
    lui $10, 0x1000
wait_set:
    lw $8, 4($16)
    addiu $9, $zero, 1
    bne $8, $9, ready
    addiu $10, $10, -1
    bne $10, $zero, wait_set
    nop
    j fail
    nop
ready:
    bne $8, $2, fail
    move $19, $2
    ADD $4, $16, 12
    move $5, $zero
    move $6, $zero
    PTR $7, timeout
    addiu $2, $zero, FUTEX
    syscall
    bne $7, $zero, fail
    nop
    bne $2, $zero, fail
    nop
    ADD $4, $16, 4
    move $5, $zero
    move $6, $19
    PTR $7, timeout
    addiu $2, $zero, FUTEX
    syscall
    beq $7, $zero, woke
    addiu $8, $zero, 11
    bne $2, $8, fail
    nop
    j cleared
    nop
woke:
    bne $2, $zero, fail
    nop
cleared:
    lw $8, 4($16)
    bne $8, $zero, fail
    lw $8, 8($16)
    addiu $9, $zero, 77
    bne $8, $9, fail
    nop
#ifdef FUTEX64
    ADD $4, $16, 4
    addiu $5, $zero, 1
    addiu $6, $zero, 1
    move $7, $zero
    addiu $2, $zero, FUTEX64
    syscall
    bne $7, $zero, fail
    nop
#endif
    addiu $4, $zero, 1
    PTR $5, msg
    addiu $6, $zero, 1
    addiu $2, $zero, WRITE_NR
    syscall
    addiu $4, $zero, 56
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
child:
    bne $sp, $18, child_fail
    nop
    rdhwr $8, $29
    bne $8, $17, child_fail
    nop
    lui $19, 16
wake:
    ADD $4, $16, 12
    addiu $5, $zero, 1
    addiu $6, $zero, 1
    move $7, $zero
    addiu $2, $zero, FUTEX
    syscall
    bne $7, $zero, child_fail
    addiu $8, $zero, 1
    beq $2, $8, released
    addiu $19, $19, -1
    bne $19, $zero, wake
    nop
    j child_fail
    nop
released:
    addiu $8, $zero, 77
    sw $8, 8($16)
child_fail:
    move $4, $zero
    addiu $2, $zero, EXIT
    syscall
.size resumed, .-resumed
.section .rodata
.balign 8
timeout:
#if ABI_BITS == 64
    .dword 2, 0
#else
    .word 2, 0
#endif
msg: .ascii "Y"
.bss
.balign 16
state: .space 16
tls: .space 16
.space 8192
child_top:
