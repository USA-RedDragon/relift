.set noreorder
.set noat
#if ABI_BITS == 64
#define ACTION 5013
#define RETURN 5211
#define ADDR dla
#define EPC 768
#define FCSR 776
#elif ABI_BITS == 32
#define ACTION 6013
#define RETURN 6211
#define ADDR la
#define EPC 752
#define FCSR 760
#else
#define ACTION 4194
#define RETURN 4193
#define ADDR la
#define EPC 184
#define FCSR 708
#define WRITE_NR 4004
#endif
#ifdef __MIPSEB__
#define LOW 4
#else
#define LOW 0
#endif
.macro trapcase flag, code, op, src, other
    addiu $16, $zero, \code
    addiu $17, $zero, \flag
    ADDR $18, 1f
    sll $9, $17, 7
    ctc1 $9, $31
1:
    \op $f8, \src, \other
    ctc1 $zero, $31
    mfc1 $8, $f8
    lui $9, 0x4000
    bne $8, $9, fail
    nop
.endm
.text
.globl _start
.type _start, @function
_start:
    addiu $4, $zero, 8
    ADDR $5, action
    move $6, $zero
    addiu $7, $zero, 16
    addiu $2, $zero, ACTION
    syscall
    bne $7, $zero, fail
    nop
    mtc1 $zero, $f0
    lui $8, 0x3f80
    mtc1 $8, $f2
    lui $8, 0x4040
    mtc1 $8, $f4
    lui $8, 0x7f00
    mtc1 $8, $f6
    lui $8, 0x0080
    mtc1 $8, $f10
    lui $8, 0x4000
    mtc1 $8, $f8
    move $19, $zero
    trapcase 8, 3, div.s, $f2, $f0
    trapcase 16, 7, div.s, $f0, $f0
    trapcase 4, 4, mul.s, $f6, $f6
    trapcase 2, 5, div.s, $f10, $f4
    trapcase 1, 6, div.s, $f2, $f4
    addiu $8, $zero, 5
    bne $19, $8, fail
    mfc1 $8, $f8
    lui $9, 0x4000
    bne $8, $9, fail
    nop
    addiu $4, $zero, 1
    ADDR $5, msg
    addiu $6, $zero, 1
    addiu $2, $zero, WRITE_NR
    syscall
    addiu $4, $zero, 60
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.type handler, @function
handler:
#if ABI_BITS == 32
    lw $8, 176 + 256 + 64 + LOW($sp)
#else
    lw $8, 192 + 256 + 64 + LOW($sp)
#endif
    lui $9, 0x4000
    bne $8, $9, fail
    lw $8, 4($5)
    bne $8, $16, fail
    nop
#if ABI_BITS == 64
    ld $8, 16($5)
#else
    lw $8, 12($5)
#endif
    bne $8, $18, fail
#if ABI_BITS == 64
    ld $8, EPC($sp)
#else
    lw $8, EPC + LOW($sp)
#endif
    bne $8, $18, fail
    lw $8, FCSR($sp)
    srl $9, $8, 12
    and $9, $9, $17
    beq $9, $zero, fail
    nop
    sw $zero, FCSR($sp)
#if ABI_BITS == 64
    daddiu $8, $18, 4
    sd $8, EPC($sp)
#else
    addiu $8, $18, 4
    sw $8, EPC + LOW($sp)
#endif
    addiu $8, $19, 1
#if ABI_BITS == 32
    sw $8, 176 + 152 + LOW($sp)
#else
    sw $8, 192 + 152 + LOW($sp)
#endif
    addiu $2, $zero, RETURN
    syscall
    j fail
    nop
.size handler, .-handler
.section .rodata
.balign 8
action:
#if ABI_BITS == 64
    .word 8, 0
    .dword handler, 0, 0
#else
    .word 8, handler, 0, 0, 0, 0
#endif
msg: .ascii "E"
