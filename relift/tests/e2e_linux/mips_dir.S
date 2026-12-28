.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_getcwd, 5077
.equ SYS_mkdir, 5081
.equ SYS_open, 5002
.equ SYS_getdents, 5076
.equ SYS_mkdirat, 5248
.equ SYS_access, 5020
.equ SYS_faccessat, 5259
.equ SYS_faccessat2, 5439
.equ SYS_fchmod, 5089
.equ SYS_chmod, 5088
.equ SYS_fchmodat, 5258
.equ SYS_getdents64, 5308
.equ SYS_chdir, 5078
.equ SYS_fchdir, 5079
.equ SYS_renameat, 5254
.equ SYS_renameat2, 5311
.equ SYS_unlinkat, 5253
.equ SYS_close, 5003
.equ SYS_rename, 5080
.equ SYS_rmdir, 5082
.equ SYS_link, 5084
.equ SYS_unlink, 5085
.equ SYS_linkat, 5255
.equ SYS_symlink, 5086
.equ SYS_readlink, 5087
.equ SYS_symlinkat, 5256
.equ SYS_readlinkat, 5257
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_getcwd, 6077
.equ SYS_mkdir, 6081
.equ SYS_open, 6002
.equ SYS_getdents, 6076
.equ SYS_mkdirat, 6252
.equ SYS_access, 6020
.equ SYS_faccessat, 6263
.equ SYS_faccessat2, 6439
.equ SYS_fchmod, 6089
.equ SYS_chmod, 6088
.equ SYS_fchmodat, 6262
.equ SYS_getdents64, 6299
.equ SYS_chdir, 6078
.equ SYS_fchdir, 6079
.equ SYS_renameat, 6258
.equ SYS_renameat2, 6315
.equ SYS_unlinkat, 6257
.equ SYS_close, 6003
.equ SYS_rename, 6080
.equ SYS_rmdir, 6082
.equ SYS_link, 6084
.equ SYS_unlink, 6085
.equ SYS_linkat, 6259
.equ SYS_symlink, 6086
.equ SYS_readlink, 6087
.equ SYS_symlinkat, 6260
.equ SYS_readlinkat, 6261
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_getcwd, 4203
.equ SYS_mkdir, 4039
.equ SYS_open, 4005
.equ SYS_getdents, 4141
.equ SYS_mkdirat, 4289
.equ SYS_access, 4033
.equ SYS_faccessat, 4300
.equ SYS_faccessat2, 4439
.equ SYS_fchmod, 4094
.equ SYS_chmod, 4015
.equ SYS_fchmodat, 4299
.equ SYS_getdents64, 4219
.equ SYS_chdir, 4012
.equ SYS_fchdir, 4133
.equ SYS_renameat, 4295
.equ SYS_renameat2, 4351
.equ SYS_unlinkat, 4294
.equ SYS_close, 4006
.equ SYS_rename, 4038
.equ SYS_rmdir, 4040
.equ SYS_link, 4009
.equ SYS_unlink, 4010
.equ SYS_linkat, 4296
.equ SYS_symlink, 4083
.equ SYS_readlink, 4085
.equ SYS_symlinkat, 4297
.equ SYS_readlinkat, 4298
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
    ADD $4, $sp, 128
    addiu $5, $zero, 1024
    call SYS_getcwd
    PTR $4, base
    addiu $5, $zero, 448
    call SYS_mkdir
    PTR $4, base
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    call SYS_open
    move $16, $2
    move $4, $16
    PTR $5, inner
    addiu $6, $zero, 448
    call SYS_mkdirat
    PTR $4, base
    addiu $5, $zero, 0
    call SYS_access
    move $4, $16
    PTR $5, inner
    addiu $6, $zero, 0
    call SYS_faccessat
    move $4, $16
    PTR $5, inner
    addiu $6, $zero, 0
    addiu $7, $zero, 0
    call SYS_faccessat2
    move $4, $16
    addiu $5, $zero, 448
    call SYS_fchmod
    PTR $4, base
    addiu $5, $zero, 448
    call SYS_chmod
    move $4, $16
    PTR $5, inner
    addiu $6, $zero, 448
    call SYS_fchmodat
    move $4, $16
    ADD $5, $sp, 128
    addiu $6, $zero, 1024
    call SYS_getdents64
    beq $2, $zero, fail
    nop
    sltiu $9, $2, 1025
    check $9, 1
    ADD $10, $sp, 128
record:
    sltiu $9, $2, 20
    check $9, 0
    lhu $8, 16($10)
    sltiu $9, $8, 20
    check $9, 0
    sltu $9, $2, $8
    check $9, 0
    andi $9, $8, 7
    check $9, 0
    subu $2, $2, $8
#if ABI_BITS
    daddu $10, $10, $8
#else
    addu $10, $10, $8
#endif
    bne $2, $zero, record
    nop
    PTR $4, base
    move $5, $zero
    move $6, $zero
    call SYS_open
    move $17, $2
    move $4, $17
    ADD $5, $sp, 128
    addiu $6, $zero, 1024
    call SYS_getdents
    ADD $10, $sp, 128
    move $11, $zero
old_record:
#if ABI_BITS == 64
    lhu $8, 16($10)
    sltiu $9, $8, 21
    check $9, 0
    andi $9, $8, 7
#else
    lhu $8, 8($10)
    sltiu $9, $8, 13
    check $9, 0
    andi $9, $8, 3
#endif
    check $9, 0
    sltu $9, $2, $8
    check $9, 0
    subu $2, $2, $8
#if ABI_BITS
    daddu $10, $10, $8
#else
    addu $10, $10, $8
#endif
    bne $2, $zero, old_record
    addiu $11, $11, 1
    check $11, 3
    move $4, $17
    call SYS_close
    PTR $4, base
    call SYS_chdir
    PTR $4, up
    call SYS_chdir
    move $4, $16
    call SYS_fchdir
    PTR $4, up
    call SYS_chdir
    move $4, $16
    PTR $5, inner
    move $6, $16
    PTR $7, temp
    call SYS_renameat
    move $4, $16
    PTR $5, temp
    move $6, $16
    PTR $7, inner
    addiu $8, $zero, 0
    sw $zero, 16($sp)
    call SYS_renameat2
    move $4, $16
    PTR $5, inner
    addiu $6, $zero, 512
    call SYS_unlinkat
    move $4, $16
    call SYS_close
    PTR $4, base
    PTR $5, new_dir
    call SYS_rename
    PTR $4, new_dir
    call SYS_rmdir
    PTR $4, src
    PTR $5, base
    call SYS_link
    PTR $4, base
    call SYS_unlink
    addiu $4, $zero, -100
    PTR $5, src
    addiu $6, $zero, -100
    PTR $7, base
    addiu $8, $zero, 0
    sw $zero, 16($sp)
    call SYS_linkat
    PTR $4, base
    call SYS_unlink
    PTR $4, src
    PTR $5, base
    call SYS_symlink
    PTR $4, base
    ADD $5, $sp, 128
    addiu $6, $zero, 128
    call SYS_readlink
    check $2, 5
    lbu $8, 128($sp)
    check $8, 115
    lbu $8, 132($sp)
    check $8, 110
    sw $zero, 128($sp)
    sb $zero, 132($sp)
    PTR $4, base
    call SYS_unlink
    PTR $4, src
    addiu $5, $zero, -100
    PTR $6, base
    call SYS_symlinkat
    addiu $4, $zero, -100
    PTR $5, base
    ADD $6, $sp, 128
    addiu $7, $zero, 128
    call SYS_readlinkat
    check $2, 5
    lbu $8, 128($sp)
    check $8, 115
    lbu $8, 132($sp)
    check $8, 110
    sw $zero, 128($sp)
    sb $zero, 132($sp)
    PTR $4, base
    call SYS_unlink
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    addiu $8, $zero, 89
    sb $8, 64($sp)
    call WRITE_NR
    addiu $4, $zero, 52
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
base: .asciz "folder"
inner: .asciz "inside"
temp: .asciz "temp"
new_dir: .asciz "renamed"
up: .asciz ".."
src: .asciz "stdin"
