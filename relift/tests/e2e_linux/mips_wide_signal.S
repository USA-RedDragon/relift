.set noreorder
.set noat
#if ABI_BITS == 64
#define ACTION 5013
#define RETURN 5211
#define GETTID 5178
#define TKILL 5192
#define KILL 5060
#define TGKILL 5225
#define GPRS 192
#define ADDR dla
#else
#define ACTION 6013
#define RETURN 6211
#define GETTID 6178
#define TKILL 6192
#define KILL 6060
#define TGKILL 6229
#define GPRS 176
#define ADDR la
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
    addiu $4, $zero, 16
    ADDR $5, action
    addiu $6, $zero, 0
    addiu $7, $zero, 16
    call ACTION
    call GETTID
    daddu $16, $2, $zero
    daddu $17, $sp, $zero
    addiu $18, $zero, 0
send:
    lui $8, 0x3fc0
    mtc1 $8, $f4
    cvt.d.s $f6, $f4
    addiu $8, $zero, 2
    ctc1 $8, $31
    daddu $4, $16, $zero
    addiu $5, $zero, 16
    addiu $19, $zero, 0
    beq $18, $zero, deliver
    addiu $2, $zero, TKILL
    addiu $8, $zero, 2
    beq $18, $8, deliver
    addiu $2, $zero, KILL
    move $5, $16
    addiu $6, $zero, 16
    addiu $2, $zero, TGKILL
deliver:
    syscall
resume:
    cfc1 $8, $31
    andi $8, $8, 3
    addiu $9, $zero, 3
    bne $8, $9, fail
    nop
    mfc1 $8, $f4
    lui $9, 0x4000
    bne $8, $9, fail
    nop
    cvt.s.d $f8, $f6
    mfc1 $8, $f8
    lui $9, 0x3fc0
    bne $8, $9, fail
    nop
    bne $7, $zero, fail
    nop
    addiu $8, $zero, 42
    bne $19, $8, fail
    addiu $18, $18, 1
    addiu $8, $zero, 3
    bne $18, $8, send
    nop
    addiu $4, $zero, 1
    ADDR $5, message
    addiu $6, $zero, 1
    call WRITE_NR
    addiu $4, $zero, 49
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.type handler, @function
#ifdef __MIPSEB__
.equ LOW32, 4
#else
.equ LOW32, 0
#endif
.equ FCSR, GPRS + 584
.equ F4, GPRS + 256 + 32 + LOW32
handler:
    lw $8, F4($sp)
    lui $9, 0x3fc0
    bne $8, $9, fail
    nop
    lw $8, FCSR($sp)
    andi $8, $8, 3
    addiu $9, $zero, 2
    bne $8, $9, fail
    nop
    lui $8, 0x4000
    sw $8, F4($sp)
    addiu $8, $zero, 3
    sw $8, FCSR($sp)
    mtc1 $zero, $f4
    cvt.d.s $f6, $f4
    ctc1 $zero, $31
    addiu $8, $zero, 16
    bne $4, $8, fail
    lw $9, 0($5)
    bne $9, $8, fail
    daddiu $8, $sp, 24
    bne $5, $8, fail
    daddiu $8, $sp, 152
    bne $6, $8, fail
    lw $9, 4($5)
    addiu $10, $zero, 2
    addiu $8, $zero, -6
    subu $10, $10, $18
    movz $8, $zero, $10
    bne $9, $8, fail
    nop
#if ABI_BITS == 64
    lw $9, 16($5)
#else
    lw $9, 12($5)
#endif
    bne $9, $16, fail
    nop
    ADDR $8, resume
    ld $9, GPRS + 576($sp)
    bne $9, $8, fail
    nop
    ld $9, GPRS + 600($sp)
    bne $9, $zero, fail
    nop
    ld $9, GPRS + 608($sp)
    bne $9, $zero, fail
    nop
    ld $9, GPRS + 29 * 8($sp)
    bne $17, $9, fail
    addiu $8, $zero, 42
    sd $8, GPRS + 19 * 8($sp)
    bne $18, $zero, explicit
    nop
    jr $31
    nop
explicit:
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
message:
    .ascii "S"
