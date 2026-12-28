.set noreorder
.set noat
#if ABI_BITS == 64
#define ACTION 5013
#define RETURN 5211
#define GETTID 5178
#define TKILL 5192
#define GPRS 192
#define ADDR dla
#else
#define ACTION 6013
#define RETURN 6211
#define GETTID 6178
#define TKILL 6192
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
    daddu $4, $16, $zero
    addiu $5, $zero, 16
    addiu $19, $zero, 0
    addiu $2, $zero, TKILL
    syscall
resume:
    bne $7, $zero, fail
    nop
    addiu $8, $zero, 42
    bne $19, $8, fail
    addiu $18, $18, 1
    addiu $8, $zero, 2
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
handler:
    addiu $8, $zero, 16
    bne $4, $8, fail
    lw $9, 0($5)
    bne $9, $8, fail
    daddiu $8, $sp, 24
    bne $5, $8, fail
    daddiu $8, $sp, 152
    bne $6, $8, fail
    lw $9, 4($5)
    addiu $8, $zero, -6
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
