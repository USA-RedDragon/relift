.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_mmap, 5009
.equ SYS_madvise, 5027
.equ SYS_mlock, 5146
.equ SYS_munlock, 5147
.equ SYS_munmap, 5011
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_mmap, 6009
.equ SYS_madvise, 6027
.equ SYS_mlock, 6146
.equ SYS_munlock, 6147
.equ SYS_munmap, 6011
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_mmap, 4090
.equ SYS_mmap2, 4210
.equ SYS_madvise, 4218
.equ SYS_mlock, 4154
.equ SYS_munlock, 4155
.equ SYS_munmap, 4091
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
    move $4, $zero
    lui $5, 1
    ori $5, $5, 4096
    addiu $6, $zero, 3
    addiu $7, $zero, 0x802
    addiu $8, $zero, -1
    move $9, $zero
#if ABI_BITS
    call SYS_mmap
#else
    sw $8, 16($sp)
    sw $zero, 20($sp)
    call SYS_mmap2
#endif
    move $16, $2
    move $17, $2
    addiu $18, $zero, 17
    move $19, $zero
page:
    sb $18, 0($17)
    move $4, $17
    addiu $5, $zero, 4096
    addiu $2, $zero, SYS_mlock
    syscall
    beq $7, $zero, locked
    nop
    check $7, 1
    check $2, 11
    b discard
    addiu $19, $19, 1
locked:
    check $2, 0
    move $4, $17
    addiu $5, $zero, 4096
    call SYS_munlock
discard:
    move $4, $17
    addiu $5, $zero, 4096
    addiu $6, $zero, 4
    call SYS_madvise
    check $2, 0
    addiu $18, $18, -1
    bne $18, $zero, page
    ADD $17, $17, 4096
    move $4, $16
    lui $5, 1
    ori $5, $5, 4096
    call SYS_munmap
    beq $19, $zero, report
    addiu $8, $zero, 81
    check $19, 17
    addiu $8, $zero, 89
report:
    sb $8, 64($sp)
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    call WRITE_NR
    addiu $4, $zero, 53
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
