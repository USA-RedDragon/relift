.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
#define CLONE 5055
#define RT_SIGPROCMASK 5014
#define RT_TGSIGQUEUEINFO 5291
#define RT_SIGTIMEDWAIT 5126
#define GETPID 5038
#define FUTEX 5194
#define EXIT 5058
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
#define CLONE 6055
#define RT_SIGPROCMASK 6014
#define RT_TGSIGQUEUEINFO 6295
#define RT_SIGTIMEDWAIT 6126
#define GETPID 6038
#define FUTEX 6194
#define FUTEX64 6422
#define EXIT 6058
#else
#define PTR la
#define ADD addiu
#define CLONE 4120
#define RT_SIGPROCMASK 4195
#define RT_TGSIGQUEUEINFO 4332
#define RT_SIGTIMEDWAIT 4197
#define GETPID 4020
#define FUTEX 4238
#define FUTEX64 4422
#define EXIT 4001
#define WRITE_NR 4004
#endif
#if ABI_BITS == 64
#define ACTION 5013
#define MASK_LOAD ld
#define MASK_AT 16
#elif ABI_BITS == 32
#define ACTION 6013
#define MASK_LOAD lw
#define MASK_AT 8
#else
#define ACTION 4194
#define MASK_LOAD lw
#define MASK_AT 8
#endif
.macro exchange input, output, error
    addiu $4, $zero, 14
    PTR $5, \input
    PTR $6, \output
    addiu $7, $zero, 16
    addiu $2, $zero, ACTION
    syscall
    bne $7, $zero, \error
    nop
.endm
.macro swaps input, output, error
    addiu $21, $zero, 512
1:
    exchange \input, \output, \error
    PTR $8, \output
    MASK_LOAD $9, MASK_AT($8)
    addiu $10, $zero, 2
    beq $9, $10, 2f
    addiu $10, $zero, 4
    bne $9, $10, \error
    nop
2:
    addiu $21, $21, -1
    bne $21, $zero, 1b
    nop
.endm
.text
.globl _start
.type _start, @function
_start:
    ADD $sp, $sp, -64
    addiu $4, $zero, 1
    PTR $5, signal_mask
    move $6, $zero
    addiu $7, $zero, 16
    addiu $2, $zero, RT_SIGPROCMASK
    syscall
    bne $7, $zero, fail
    nop
    addiu $2, $zero, GETPID
    syscall
    bne $7, $zero, fail
    move $20, $2
    exchange action_a, old_a, fail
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
    swaps action_a, old_a, fail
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
    exchange action_a, old_a, fail
    PTR $8, old_a
    MASK_LOAD $9, MASK_AT($8)
    addiu $10, $zero, 2
    beq $9, $10, prior_valid
    addiu $10, $zero, 4
    bne $9, $10, fail
    nop
prior_valid:
    exchange action_b, old_a, fail
    PTR $8, old_a
    MASK_LOAD $9, MASK_AT($8)
    addiu $10, $zero, 2
    bne $9, $10, fail
    nop
    PTR $4, signal_mask
    PTR $5, received
    PTR $6, timeout
    addiu $7, $zero, 16
    addiu $2, $zero, RT_SIGTIMEDWAIT
    syscall
    bne $7, $zero, fail
    addiu $8, $zero, 17
    bne $2, $8, fail
    PTR $9, received
    lw $10, 0($9)
    bne $10, $8, fail
    lw $10, 4($9)
    addiu $8, $zero, -1
    bne $10, $8, fail
    nop
#if ABI_BITS == 64
    lw $10, 16($9)
    ld $11, 24($9)
#else
    lw $10, 12($9)
    lw $11, 20($9)
#endif
    bne $10, $19, fail
    addiu $8, $zero, 123
    bne $11, $8, fail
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
    swaps action_b, old_b, child_fail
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
    move $4, $20
    move $5, $20
    addiu $6, $zero, 17
    PTR $7, queued_info
    lw $8, 0($16)
#if ABI_BITS == 64
    sw $8, 16($7)
#else
    sw $8, 12($7)
#endif
    addiu $2, $zero, RT_TGSIGQUEUEINFO
    syscall
    bne $7, $zero, child_fail
    nop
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
.balign 8
#if ABI_BITS == 64
action_a: .dword 0, 0, 2, 0
action_b: .dword 0, 0, 4, 0
#else
action_a: .word 0, 0, 2, 0, 0, 0
action_b: .word 0, 0, 4, 0, 0, 0
#endif
signal_mask:
#if ABI_BITS == 64
    .dword 65536, 0
#else
    .word 65536, 0, 0, 0
#endif
.data
.balign 8
queued_info:
    .word 17, -1, 0
#if ABI_BITS == 64
    .word 0, 0, 0
    .dword 123
    .space 96
#else
    .word 0, 0, 123
    .space 104
#endif
.bss
.balign 8
received: .space 128
.balign 16
state: .space 16
old_a: .space 32
old_b: .space 32
tls: .space 16
.space 8192
child_top:
