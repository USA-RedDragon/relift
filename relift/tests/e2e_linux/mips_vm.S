.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_mmap, 5009
.equ SYS_madvise, 5027
.equ SYS_msync, 5025
.equ SYS_mincore, 5026
.equ SYS_mlock, 5146
.equ SYS_munlock, 5147
.equ SYS_mremap, 5024
.equ SYS_munmap, 5011
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_mmap, 6009
.equ SYS_madvise, 6027
.equ SYS_msync, 6025
.equ SYS_mincore, 6026
.equ SYS_mlock, 6146
.equ SYS_munlock, 6147
.equ SYS_mremap, 6024
.equ SYS_munmap, 6011
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_mmap, 4090
.equ SYS_mmap2, 4210
.equ SYS_madvise, 4218
.equ SYS_msync, 4144
.equ SYS_mincore, 4217
.equ SYS_mlock, 4154
.equ SYS_munlock, 4155
.equ SYS_mremap, 4167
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
    addiu $5, $zero, 8192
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
    addiu $8, $zero, 42
    sb $8, 0($16)
    move $4, $16
    addiu $5, $zero, 8192
    addiu $6, $zero, 0
    call SYS_madvise
    move $4, $16
    addiu $5, $zero, 8192
    addiu $6, $zero, 4
    call SYS_msync
    move $4, $16
    addiu $5, $zero, 8192
    ADD $6, $sp, 128
    call SYS_mincore
    lbu $8, 128($sp)
    andi $8, $8, 1
    check $8, 1
    move $4, $16
    addiu $5, $zero, 4096
    call SYS_mlock
    move $4, $16
    addiu $5, $zero, 4096
    call SYS_munlock
    move $4, $16
    addiu $5, $zero, 8192
    addiu $6, $zero, 4096
    addiu $7, $zero, 0
    call SYS_mremap
    bne $2, $16, fail
    nop
    ADD $4, $16, 4096
    addiu $5, $zero, 4096
    ADD $6, $sp, 128
    addiu $2, $zero, SYS_mincore
    syscall
    check $7, 1
    check $2, 12
    lbu $8, 0($16)
    check $8, 42
    move $4, $16
    addiu $5, $zero, 4096
    call SYS_munmap
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    addiu $8, $zero, 89
    sb $8, 64($sp)
    call WRITE_NR
    addiu $4, $zero, 53
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
