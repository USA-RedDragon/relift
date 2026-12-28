.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define FORK 5056
#define WAIT4 5059
#define WAITID 5237
#define USAGE 5096
#define INFO 16
#define RU 144
#elif ABI_BITS == 32
#define PTR la
#define FORK 6056
#define WAIT4 6059
#define WAITID 6241
#define USAGE 6096
#define INFO 12
#define RU 72
#else
#define PTR la
#define FORK 4002
#define WAIT4 4114
#define WAITID 4278
#define USAGE 4077
#define INFO 12
#define RU 72
#define WRITE_NR 4004
#endif
.macro call nr
    addiu $2, $zero, \nr
    syscall
    bne $7, $zero, fail
    nop
.endm
.text
.globl _start
.type _start, @function
_start:
    PTR $16, usage
    PTR $17, info
    PTR $18, status
    addiu $9, $zero, -1
    sw $9, RU($16)
    sw $9, RU - 4($16)
    move $4, $zero
    move $5, $16
    call USAGE
    lw $8, RU - 4($16)
    bltz $8, fail
    nop
    call FORK
    beq $2, $zero, child
    move $19, $2
    addiu $4, $zero, 1
    move $5, $19
    move $6, $17
    lui $7, 0x100
    ori $7, $7, 4
#if ABI_BITS
    move $8, $16
#else
    addiu $sp, $sp, -32
    sw $16, 16($sp)
#endif
    call WAITID
    bne $2, $zero, fail
    lw $8, 0($17)
    addiu $9, $zero, 18
    bne $8, $9, fail
    lw $8, 4($17)
    addiu $9, $zero, 1
    bne $8, $9, fail
    lw $8, 8($17)
    bne $8, $zero, fail
    lw $8, INFO($17)
    bne $8, $19, fail
    lw $8, INFO + 8($17)
    addiu $9, $zero, 23
    bne $8, $9, fail
    nop
    move $4, $19
    move $5, $18
    move $6, $zero
    move $7, $16
    call WAIT4
    bne $2, $19, fail
    lw $8, 0($18)
    addiu $9, $zero, 0x1700
    bne $8, $9, fail
    lw $8, RU($16)
    addiu $9, $zero, -1
    bne $8, $9, fail
    nop
#if !ABI_BITS
    call FORK
    beq $2, $zero, child
    move $19, $2
    sw $zero, 0($18)
    move $4, $19
    move $5, $18
    move $6, $zero
    call 4007
    bne $2, $19, fail
    lw $8, 0($18)
    addiu $9, $zero, 0x1700
    bne $8, $9, fail
    nop
#endif
    addiu $4, $zero, -1
    move $5, $18
    addiu $6, $zero, 1
    move $7, $zero
    addiu $2, $zero, WAIT4
    syscall
    beq $7, $zero, fail
    addiu $9, $zero, 10
    bne $2, $9, fail
    nop
    addiu $4, $zero, 1
    PTR $5, msg
    addiu $6, $zero, 1
    call WRITE_NR
    addiu $4, $zero, 61
    addiu $2, $zero, EXIT_NR
    syscall
child:
    addiu $4, $zero, 23
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
msg: .ascii "W"
.bss
.balign 8
usage: .space RU + 8
info: .space 128
status: .space 4
