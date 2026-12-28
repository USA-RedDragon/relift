.set noreorder
.set noat
#if ABI_BITS == 64
#define LIADDR dla
#define LOAD_WORD ld
#define ALT_NR 5129
#define MASK_NR 5014
#define ACT_NR 5013
#define QUEUE_NR 5127
#define KILL_NR 5060
#define PID_NR 5038
#define INFO_PID 16
#define STACK_OFFSET 16
#define MASK_OFFSET 792
#elif ABI_BITS == 32
#define LIADDR la
#define LOAD_WORD lw
#define ALT_NR 6129
#define MASK_NR 6014
#define ACT_NR 6013
#define QUEUE_NR 6127
#define KILL_NR 6060
#define PID_NR 6038
#define INFO_PID 12
#define STACK_OFFSET 8
#define MASK_OFFSET 776
#else
#define LIADDR la
#define LOAD_WORD lw
#define ALT_NR 4206
#define MASK_NR 4195
#define ACT_NR 4194
#define QUEUE_NR 4198
#define KILL_NR 4037
#define PID_NR 4020
#define INFO_PID 12
#define STACK_OFFSET 8
#define MASK_OFFSET 768
#define WRITE_NR 4004
#endif
.macro invoke nr
    addiu $2, $zero, \nr
    syscall
    bne $7, $zero, fail
    nop
.endm
.text
.globl _start
.type _start, @function
_start:
    invoke PID_NR
    move $16, $2
    addiu $4, $zero, 9
    LIADDR $5, plain_action
    LIADDR $6, queried
    addiu $8, $zero, 73
    sw $8, 0($6)
    addiu $7, $zero, 16
    addiu $2, $zero, ACT_NR
    syscall
    addiu $8, $zero, 1
    bne $7, $8, fail
    addiu $8, $zero, 22
    bne $2, $8, fail
    nop
    LIADDR $6, queried
    lw $9, 0($6)
    addiu $8, $zero, 73
    bne $9, $8, fail
    nop
    addiu $4, $zero, 14
    LIADDR $5, plain_action
    move $6, $zero
    addiu $7, $zero, 16
    invoke ACT_NR
    move $4, $16
    addiu $5, $zero, 14
    invoke KILL_NR
    LIADDR $8, observed
    lw $9, 0($8)
    addiu $10, $zero, 14
    bne $9, $10, fail
    nop
    LIADDR $4, alternate
    move $5, $zero
    invoke ALT_NR
    addiu $4, $zero, 1
    LIADDR $5, old_mask
    move $6, $zero
    addiu $7, $zero, 16
    invoke MASK_NR
    addiu $4, $zero, 17
    LIADDR $5, queued_action
    move $6, $zero
    addiu $7, $zero, 16
    invoke ACT_NR
    addiu $4, $zero, 17
    move $5, $zero
    LIADDR $6, queried
    addiu $7, $zero, 16
    invoke ACT_NR
    LIADDR $8, queried
    lw $9, 0($8)
    lui $10, 0x0800
    ori $10, $10, 8
    bne $9, $10, fail
    LOAD_WORD $9, STACK_OFFSET($8)
    ori $10, $zero, 0x8000
    bne $9, $10, fail
    nop
    LIADDR $6, queued_info
    sw $16, INFO_PID($6)
    move $4, $16
    addiu $5, $zero, 17
    invoke QUEUE_NR
    LIADDR $8, observed
    lw $9, 0($8)
    addiu $10, $zero, 97
    bne $9, $10, fail
    nop
    addiu $4, $zero, 2
    LIADDR $5, old_mask
    LIADDR $6, observed
    addiu $7, $zero, 16
    invoke MASK_NR
    LIADDR $8, observed
    LOAD_WORD $9, 0($8)
    addiu $10, $zero, 0x4000
    bne $9, $10, fail
    nop
    addiu $4, $zero, 1
    LIADDR $5, success
    addiu $6, $zero, 1
    invoke WRITE_NR
    addiu $4, $zero, 62
    invoke EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.type plain_handler, @function
plain_handler:
    LIADDR $8, observed
    sw $4, 0($8)
    jr $31
    nop
.size plain_handler, .-plain_handler
.type queued_handler, @function
queued_handler:
    addiu $8, $zero, 17
    bne $4, $8, fail
    lw $9, 0($5)
    bne $9, $8, fail
    lw $9, 4($5)
    addiu $8, $zero, -1
    bne $9, $8, fail
    lw $9, 8($5)
    bne $9, $zero, fail
    lw $9, INFO_PID($5)
    bne $9, $16, fail
    LOAD_WORD $9, INFO_PID + 8($5)
    addiu $8, $zero, 97
    bne $9, $8, fail
    LIADDR $8, stack_buf
    subu $10, $sp, $8
    sltiu $10, $10, 8192
    beq $10, $zero, fail
    LOAD_WORD $10, STACK_OFFSET($6)
    bne $8, $10, fail
    LOAD_WORD $10, MASK_OFFSET($sp)
    addiu $8, $zero, 0x4000
    bne $10, $8, fail
    LIADDR $8, observed
    sw $9, 0($8)
    move $4, $zero
    move $5, $zero
    LIADDR $6, active_mask
    addiu $7, $zero, 16
    invoke MASK_NR
    LIADDR $8, active_mask
    LOAD_WORD $9, 0($8)
    lui $8, 1
    ori $8, $8, 0xc000
    bne $9, $8, fail
    nop
    jr $31
    nop
.size queued_handler, .-queued_handler
.data
.balign 8
plain_action:
#if ABI_BITS == 64
    .dword 0, plain_handler, 0, 0
#else
    .word 0, plain_handler, 0, 0, 0, 0
#endif
old_mask:
#if ABI_BITS == 64
    .dword 0x4000, 0
alternate:
    .dword stack_buf, 8192, 0
queued_action:
    .word 0x08000008, 0
    .dword queued_handler, 0x8000, 0
queued_info:
    .word 17, -1, 0, 0, 0, 0
    .dword 97
    .space 96
#else
    .word 0x4000, 0, 0, 0
alternate:
    .word stack_buf, 8192, 0
queued_action:
    .word 0x08000008, queued_handler, 0x8000, 0, 0, 0
queued_info:
    .word 17, -1, 0, 0, 0, 97
    .space 104
#endif
.bss
.balign 16
queried: .space 32
observed: .space 16
active_mask: .space 16
stack_buf: .space 8192
.section .rodata
success: .ascii "H"
