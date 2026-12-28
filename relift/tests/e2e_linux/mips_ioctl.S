.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#if ABI_BITS == 64
#define ADRADD daddiu
#define SYS_IOCTL 5015
#elif ABI_BITS == 32
#define ADRADD daddiu
#define SYS_IOCTL 6015
#else
#define ADRADD addiu
#define SYS_IOCTL 4054
#define WRITE_NR 4004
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
    lui $8, 0x1234
    sw $8, 0($sp)
    addiu $4, $zero, 0
    addiu $5, $zero, 0x540d
    ADRADD $6, $sp, 0
    call SYS_IOCTL
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 25
    expect $2, $8
    lw $9, 0($sp)
    lui $8, 0x1234
    expect $9, $8
    addiu $4, $zero, 0
    lui $5, 0x4008
    ori $5, $5, 0x7468
    ADRADD $6, $sp, 0
    call SYS_IOCTL
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 25
    expect $2, $8
    lw $9, 0($sp)
    lui $8, 0x1234
    expect $9, $8
    addiu $4, $zero, -1
    addiu $5, $zero, 0x540d
    ADRADD $6, $sp, 0
    call SYS_IOCTL
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 9
    expect $2, $8
    addiu $4, $zero, 0
    addiu $5, $zero, 0x467f
    ADRADD $6, $sp, 0
    call SYS_IOCTL
    expect $7, $zero
    expect $2, $zero
    lw $9, 0($sp)
    addiu $8, $zero, 4
    expect $9, $8
    addiu $8, $zero, 73
    sb $8, 4($sp)
    addiu $4, $zero, 1
    ADRADD $5, $sp, 4
    addiu $6, $zero, 1
    call WRITE_NR
    expect $7, $zero
    addiu $4, $zero, 43
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
