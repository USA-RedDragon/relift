.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define LOAD ld
#define STORE sd
.equ SYS_io_setup, 5200
.equ SYS_io_destroy, 5201
.equ SYS_io_submit, 5203
.equ SYS_io_cancel, 5204
.equ SYS_io_getevents, 5202
.equ SYS_io_pgetevents, 5328
.equ SYS_open, 5002
.equ SYS_close, 5003
#elif ABI_BITS == 32
#define PTR la
#define LOAD lw
#define STORE sw
.equ SYS_io_setup, 6200
.equ SYS_io_destroy, 6201
.equ SYS_io_submit, 6203
.equ SYS_io_cancel, 6204
.equ SYS_io_getevents, 6202
.equ SYS_io_pgetevents, 6332
.equ SYS_io_pgetevents_time64, 6416
.equ SYS_open, 6002
.equ SYS_close, 6003
#else
#define PTR la
#define LOAD lw
#define STORE sw
#define WRITE_NR 4004
.equ SYS_io_setup, 4241
.equ SYS_io_destroy, 4242
.equ SYS_io_submit, 4244
.equ SYS_io_cancel, 4245
.equ SYS_io_getevents, 4243
.equ SYS_io_pgetevents, 4368
.equ SYS_io_pgetevents_time64, 4416
.equ SYS_open, 4005
.equ SYS_close, 4006
#endif
#if defined(__MIPSEB__) && ABI_BITS != 64
#define LO 4
#else
#define LO 0
#endif
.macro check reg, val
    addiu $12, $zero, \val
    bne \reg, $12, fail
    nop
.endm
.macro call nr
    addiu $2, $zero, \nr
    syscall
    bne $7, $zero, fail
    nop
.endm
.macro events nr, count
    move $4, $16
    addiu $5, $zero, \count
    addiu $6, $zero, 1
    PTR $7, event
    PTR $8, timeout
    move $9, $zero
#if !ABI_BITS
    sw $8, 16($sp)
    sw $9, 20($sp)
#endif
    call \nr
    check $2, \count
.endm
.text
.globl _start
.type _start, @function
_start:
    addiu $4, $zero, 2
    PTR $5, ctx
    addiu $2, $zero, SYS_io_setup
    syscall
    beq $7, $zero, ready
    nop
    check $2, 89
    b output
    addiu $10, $zero, 81
ready:
    PTR $8, ctx
    LOAD $16, 0($8)
    PTR $4, file
    move $5, $zero
    move $6, $zero
    call SYS_open
    move $17, $2
    PTR $18, request
    sw $17, 20($18)
    PTR $8, buf
    STORE $8, 24 + LO($18)
    move $4, $16
    addiu $5, $zero, 1
    PTR $6, vector
    STORE $18, 0($6)
    call SYS_io_submit
    check $2, 1
    events SYS_io_getevents, 1
    PTR $8, event
    LOAD $9, LO($8)
    check $9, 73
    LOAD $9, 8 + LO($8)
    bne $9, $18, fail
    LOAD $9, 16 + LO($8)
    check $9, 4
    PTR $8, buf
    lbu $9, 0($8)
    check $9, 127
    lbu $9, 3($8)
    check $9, 70
    move $4, $16
    move $5, $18
    PTR $6, event
    addiu $2, $zero, SYS_io_cancel
    syscall
    check $7, 1
    check $2, 22
    events SYS_io_pgetevents, 0
#if ABI_BITS != 64
    events SYS_io_pgetevents_time64, 0
#endif
    move $4, $17
    call SYS_close
    move $4, $16
    call SYS_io_destroy
    check $2, 0
    addiu $10, $zero, 65
output:
    addiu $4, $zero, 1
    PTR $5, buf
    sb $10, 0($5)
    addiu $6, $zero, 1
    call WRITE_NR
    addiu $4, $zero, 63
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
file: .asciz "start"
.data
.balign 8
request: .dword 73, 0, 0, 0, 4, 0, 0, 0
.bss
.balign 8
ctx: .space 8
vector: .space 8
event: .space 32
timeout: .space 16
buf: .space 4
