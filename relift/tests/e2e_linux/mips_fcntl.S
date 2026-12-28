.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#if ABI_BITS == 64
#define ADRADD daddiu
#define SYS_FCNTL 5070
#elif ABI_BITS == 32
#define ADRADD daddiu
#define SYS_FCNTL 6070
#define SYS_FCNTL64 6212
#else
#define ADRADD addiu
#define SYS_FCNTL 4055
#define SYS_FCNTL64 4220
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
    .macro control fd, cmd, arg
    addiu $4, $zero, \fd
    addiu $5, $zero, \cmd
    addiu $6, $zero, \arg
    call SYS_FCNTL
    expect $7, $zero
    .endm
    control 0, 0, 30
    addiu $8, $zero, 30
    expect $2, $8
    control 30, 1, 0
    expect $2, $zero
    control 30, 2, 1
    expect $2, $zero
    control 30, 1, 0
    addiu $8, $zero, 1
    expect $2, $8
    control 30, 2, 2
    expect $2, $zero
    control 30, 1, 0
    expect $2, $zero
    control 0, 3, 0
    move $16, $2
    control 30, 4, 0x80
    expect $2, $zero
    control 0, 3, 0
    ori $8, $16, 0x80
    expect $2, $8
    control 0, 4, 0
    control 30, 3, 0
    expect $2, $16
    control 0, 1030, 31
    addiu $8, $zero, 31
    expect $2, $8
    addiu $4, $zero, 31
    addiu $5, $zero, 1
#ifdef SYS_FCNTL64
    call SYS_FCNTL64
#else
    call SYS_FCNTL
#endif
    expect $7, $zero
    addiu $8, $zero, 1
    expect $2, $8
    addiu $8, $zero, 74
    sb $8, 4($sp)
    addiu $4, $zero, 1
    ADRADD $5, $sp, 4
    addiu $6, $zero, 1
    call WRITE_NR
    expect $7, $zero
    addiu $4, $zero, 44
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
