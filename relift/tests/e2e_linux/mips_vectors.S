.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#if ABI_BITS == 64
#define ADRADD daddiu
#define PUT sd
#define WORD 8
#define SYS_READV 5018
#define SYS_WRITEV 5019
#elif ABI_BITS == 32
#define ADRADD daddiu
#define PUT sw
#define WORD 4
#define SYS_READV 6018
#define SYS_WRITEV 6019
#else
#define ADRADD addiu
#define PUT sw
#define WORD 4
#define SYS_READV 4145
#define SYS_WRITEV 4146
#endif
.macro call nr
    addiu $2, $zero, \nr
    syscall
.endm
.macro expect a, b
    bne \a, \b, fail
    nop
.endm
_start:
    ADRADD $sp, $sp, -64
    ADRADD $8, $sp, 48
    PUT $8, 0($sp)
    addiu $9, $zero, 2
    PUT $9, WORD($sp)
    ADRADD $10, $sp, 56
    PUT $10, (2 * WORD)($sp)
    addiu $11, $zero, 5
    PUT $11, (3 * WORD)($sp)
    sw $zero, 48($sp)
    sw $zero, 56($sp)
    ADRADD $4, $zero, 0
    ADRADD $5, $sp, 0
    addiu $6, $zero, 2
    call SYS_READV
    expect $7, $zero
    addiu $8, $zero, 4
    expect $2, $8
    lbu $8, 58($sp)
    expect $8, $zero
    lbu $8, 50($sp)
    expect $8, $zero
    addiu $4, $zero, 1
    addiu $5, $zero, 0
    addiu $6, $zero, 1
    call SYS_WRITEV
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 14
    expect $2, $8
    ADRADD $8, $sp, 56
    PUT $8, 0($sp)
    ADRADD $8, $sp, 48
    PUT $8, (2 * WORD)($sp)
    addiu $8, $zero, 2
    PUT $8, (3 * WORD)($sp)
    addiu $4, $zero, 1
    ADRADD $5, $sp, 0
    addiu $6, $zero, 2
    call SYS_WRITEV
    expect $7, $zero
    addiu $8, $zero, 4
    expect $2, $8
    addiu $4, $zero, 42
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
