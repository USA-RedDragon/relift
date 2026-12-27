.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#ifdef ABI_BITS
#define ADDPTR daddiu
#define MOVEPTR daddu
#if ABI_BITS == 64
#define SYS_OPEN 5002
#define SYS_CLOSE 5003
#define SYS_OPENAT 5247
#define SYS_READ 5000
#else
#define SYS_OPEN 6002
#define SYS_CLOSE 6003
#define SYS_OPENAT 6251
#define SYS_READ 6000
#endif
#else
#define ADDPTR addiu
#define MOVEPTR addu
#define SYS_OPEN 4005
#define SYS_CLOSE 4006
#define SYS_OPENAT 4288
#define SYS_READ 4003
#define WRITE_NR 4004
#endif
.macro addr dest, label
#if defined(ABI_BITS) && ABI_BITS == 64
    dla \dest, \label
#else
    la \dest, \label
#endif
.endm
.macro call nr
    addiu $2, $zero, \nr
    syscall
.endm
.macro expect a, b
    bne \a, \b, fail
    nop
.endm
_start:
    ADDPTR $sp, $sp, -32
    addr $4, filename
    addiu $5, $zero, 0x500
    addiu $6, $zero, 0x180
    call SYS_OPEN
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 17
    expect $2, $8
    addr $4, filename
    addiu $5, $zero, 0x80
    addiu $6, $zero, 0
    call SYS_OPEN
    expect $7, $zero
    MOVEPTR $16, $2, $zero
    MOVEPTR $4, $16, $zero
    call SYS_CLOSE
    expect $7, $zero
    MOVEPTR $4, $16, $zero
    call SYS_CLOSE
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 9
    expect $2, $8
    addiu $4, $zero, -100
    addr $5, filename
    lui $6, 8
    addiu $7, $zero, 0
    call SYS_OPENAT
    expect $7, $zero
    MOVEPTR $16, $2, $zero
    MOVEPTR $4, $16, $zero
    MOVEPTR $5, $sp, $zero
    addiu $6, $zero, 4
    call SYS_READ
    expect $7, $zero
    addiu $8, $zero, 4
    expect $2, $8
    MOVEPTR $4, $16, $zero
    call SYS_CLOSE
    expect $7, $zero
    addiu $4, $zero, 1
    MOVEPTR $5, $sp, $zero
    addiu $6, $zero, 4
    call WRITE_NR
    expect $7, $zero
    addiu $4, $zero, 39
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
.section .rodata
filename:
    .asciz "stdin"
