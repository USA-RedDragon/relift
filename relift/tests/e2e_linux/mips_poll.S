.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_pipe, 5021
.equ SYS_write, 5001
.equ SYS_poll, 5007
.equ SYS_ppoll, 5261
.equ SYS_read, 5000
.equ SYS_close, 5003
.equ SYS_pipe2, 5287
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_pipe, 6021
.equ SYS_write, 6001
.equ SYS_poll, 6007
.equ SYS_ppoll, 6265
.equ SYS_read, 6000
.equ SYS_close, 6003
.equ SYS_pipe2, 6291
.equ SYS_ppoll_time64, 6414
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_pipe, 4042
.equ SYS_write, 4004
.equ SYS_poll, 4188
.equ SYS_ppoll, 4302
.equ SYS_read, 4003
.equ SYS_close, 4006
.equ SYS_pipe2, 4328
.equ SYS_ppoll_time64, 4414
#endif
.macro call nr
    addiu $2, $zero, \nr
    syscall
    bne $7, $zero, fail
    nop
.endm
.macro check reg, val
    addiu $12, $zero, \val
    bne \reg, $12, fail
    nop
.endm
.text
.globl _start
.type _start, @function
_start:
    ADD $sp, $sp, -2048
    call SYS_pipe
    move $16, $2
    move $17, $3
    addiu $8, $zero, 76
    sb $8, 76($sp)
    move $4, $17
    ADD $5, $sp, 76
    addiu $6, $zero, 1
    call SYS_write
    sw $16, 80($sp)
    addiu $8, $zero, 1
    sh $8, 84($sp)
    sh $zero, 86($sp)
    ADD $4, $sp, 80
    addiu $5, $zero, 1
    addiu $6, $zero, 0
    call SYS_poll
    check $2, 1
    lhu $8, 86($sp)
    check $8, 1
    sw $zero, 96($sp)
    sw $zero, 100($sp)
    sw $zero, 104($sp)
    sw $zero, 108($sp)
    sw $zero, 16($sp)
    sh $zero, 86($sp)
    addiu $9, $zero, 1234
#if ABI_BITS != 64
    sw $9, 100($sp)
#elif defined(__MIPSEB__)
    sw $9, 108($sp)
#else
    sw $9, 104($sp)
#endif
    ADD $4, $sp, 80
    addiu $5, $zero, 1
    ADD $6, $sp, 96
    addiu $7, $zero, 0
    addiu $8, $zero, 0
    call SYS_ppoll
    check $2, 1
    lhu $8, 86($sp)
    check $8, 1
#if ABI_BITS != 64
    sh $zero, 86($sp)
    sw $zero, 96($sp)
    sw $zero, 100($sp)
    addiu $9, $zero, 2345
#ifdef __MIPSEB__
    sw $9, 108($sp)
#else
    sw $9, 104($sp)
#endif
    ADD $4, $sp, 80
    addiu $5, $zero, 1
    ADD $6, $sp, 96
    addiu $7, $zero, 0
    addiu $8, $zero, 0
    call SYS_ppoll_time64
    check $2, 1
    lhu $8, 86($sp)
    check $8, 1
#endif
    move $4, $16
    ADD $5, $sp, 77
    addiu $6, $zero, 1
    call SYS_read
    lbu $8, 77($sp)
    check $8, 76
    move $4, $16
    call SYS_close
    move $4, $17
    call SYS_close
    ADD $4, $sp, 80
    addiu $5, $zero, 128
    call SYS_pipe2
    lw $16, 80($sp)
    lw $17, 84($sp)
    move $4, $16
    addiu $5, $zero, 3
#if ABI_BITS == 64
    call 5070
#elif ABI_BITS == 32
    call 6070
#else
    call 4055
#endif
    andi $8, $2, 128
    check $8, 128
    sb $zero, 77($sp)
    move $4, $17
    ADD $5, $sp, 76
    addiu $6, $zero, 1
    call SYS_write
    move $4, $16
    ADD $5, $sp, 77
    addiu $6, $zero, 1
    call SYS_read
    check $2, 1
    lbu $8, 77($sp)
    check $8, 76
    move $4, $16
    call SYS_close
    move $4, $17
    call SYS_close
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    addiu $8, $zero, 89
    sb $8, 64($sp)
    call WRITE_NR
    addiu $4, $zero, 54
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
