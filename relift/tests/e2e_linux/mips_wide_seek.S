.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#if ABI_BITS == 64
#define SYS_OPEN 5002
#define SYS_CLOSE 5003
#define SYS_LSEEK 5008
#define SYS_READ 5000
#else
#define SYS_OPEN 6002
#define SYS_CLOSE 6003
#define SYS_LSEEK 6008
#define SYS_READ 6000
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
    daddiu $sp, $sp, -32
#if ABI_BITS == 64
    dla $4, filename
#else
    la $4, filename
#endif
    addiu $5, $zero, 0x2000
    addiu $6, $zero, 0
    call SYS_OPEN
    expect $7, $zero
    daddu $16, $2, $zero
    daddu $4, $16, $zero
    addiu $5, $zero, -2
    addiu $6, $zero, 2
    call SYS_LSEEK
    expect $7, $zero
    addiu $8, $zero, 2
    expect $2, $8
    daddu $4, $16, $zero
    daddu $5, $sp, $zero
    addiu $6, $zero, 2
    call SYS_READ
    expect $7, $zero
    addiu $8, $zero, 2
    expect $2, $8
#if ABI_BITS == 64
    addiu $8, $zero, 1
    dsll32 $8, $8, 0
    ori $17, $8, 0x9234
    daddu $4, $16, $zero
    daddu $5, $17, $zero
    addiu $6, $zero, 0
    call SYS_LSEEK
    expect $7, $zero
    expect $2, $17
    daddu $4, $16, $zero
    daddu $5, $zero, $zero
    addiu $6, $zero, 1
    call SYS_LSEEK
    expect $7, $zero
    expect $2, $17
#endif
    daddu $4, $16, $zero
    addiu $5, $zero, -1
    addiu $6, $zero, 0
    call SYS_LSEEK
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 22
    expect $2, $8
    daddu $4, $16, $zero
    call SYS_CLOSE
    expect $7, $zero
    addiu $4, $zero, 1
    daddu $5, $sp, $zero
    addiu $6, $zero, 2
    call WRITE_NR
    expect $7, $zero
    addiu $4, $zero, 41
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
.section .rodata
filename:
    .asciz "stdin"
