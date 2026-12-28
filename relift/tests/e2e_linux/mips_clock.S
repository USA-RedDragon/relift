.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#if ABI_BITS == 64
#define ADRADD daddiu
#define PID 5038
#define TID 5178
#define UNAME 5061
#define CLOCK64 5222
#elif ABI_BITS == 32
#define ADRADD daddiu
#define PID 6038
#define TID 6178
#define UNAME 6061
#define CLOCK32 6226
#define CLOCK64 6403
#else
#define ADRADD addiu
#define PID 4020
#define TID 4222
#define UNAME 4122
#define CLOCK32 4263
#define CLOCK64 4403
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
    ADRADD $sp, $sp, -512
    call PID
    expect $7, $zero
    slt $8, $zero, $2
    addiu $9, $zero, 1
    expect $8, $9
    addu $16, $2, $zero
    call TID
    expect $7, $zero
    expect $16, $2
    ADRADD $4, $sp, 0
    call UNAME
    expect $7, $zero
    lbu $8, 0($sp)
    addiu $9, $zero, 76
    expect $8, $9
    lbu $8, 260($sp)
    addiu $9, $zero, 109
    expect $8, $9
    .macro clock nr, nsec, bytes
    addiu $8, $zero, -1
    sw $8, 0($sp)
    sw $8, 4($sp)
    sw $8, 8($sp)
    sw $8, 12($sp)
    addiu $8, $zero, 55
    sw $8, \bytes($sp)
    addiu $4, $zero, 0
    ADRADD $5, $sp, 0
    call \nr
    expect $7, $zero
    expect $2, $zero
    lw $9, \bytes($sp)
    addiu $8, $zero, 55
    expect $9, $8
    lw $9, \nsec($sp)
    lui $8, 0x3b9a
    ori $8, $8, 0xca00
    sltu $9, $9, $8
    addiu $8, $zero, 1
    expect $9, $8
    .endm
#ifdef CLOCK32
    clock CLOCK32, 4, 8
    lw $8, 0($sp)
    slt $8, $zero, $8
    addiu $9, $zero, 1
    expect $8, $9
#endif
#ifdef __MIPSEB__
    clock CLOCK64, 12, 16
    lw $8, 0($sp)
    expect $8, $zero
    lw $8, 8($sp)
    expect $8, $zero
    lw $8, 4($sp)
#else
    clock CLOCK64, 8, 16
    lw $8, 4($sp)
    expect $8, $zero
    lw $8, 12($sp)
    expect $8, $zero
    lw $8, 0($sp)
#endif
    slt $8, $zero, $8
    addiu $9, $zero, 1
    expect $8, $9
    addiu $8, $zero, 76
    sb $8, 4($sp)
    addiu $4, $zero, 1
    ADRADD $5, $sp, 4
    addiu $6, $zero, 1
    call WRITE_NR
    expect $7, $zero
    addiu $4, $zero, 46
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    call EXIT_NR
.size _start, .-_start
