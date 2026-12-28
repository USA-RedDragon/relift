.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_read, 5000
.equ SYS_open, 5002
.equ SYS_statfs, 5134
.equ SYS_fstatfs, 5135
.equ SYS_sync_file_range, 5264
.equ SYS_ioprio_set, 5273
.equ SYS_ioprio_get, 5274
.equ SYS_openat2, 5437
.equ SYS_close, 5003
.equ SYS_pread64, 5016
.equ SYS_pwrite64, 5017
.equ SYS_preadv, 5289
.equ SYS_preadv2, 5321
.equ SYS_pwritev2, 5322
.equ SYS_pwritev, 5290
.equ SYS_ftruncate, 5075
.equ SYS_truncate, 5074
.equ SYS_fsync, 5072
.equ SYS_fdatasync, 5073
.equ SYS_flock, 5071
.equ SYS_dup, 5031
.equ SYS_dup2, 5032
.equ SYS_dup3, 5286
.equ SYS_unlink, 5085
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_read, 6000
.equ SYS_open, 6002
.equ SYS_statfs, 6134
.equ SYS_fstatfs, 6135
.equ SYS_statfs64, 6217
.equ SYS_fstatfs64, 6218
.equ SYS_sync_file_range, 6268
.equ SYS_ioprio_set, 6277
.equ SYS_ioprio_get, 6278
.equ SYS_openat2, 6437
.equ SYS_close, 6003
.equ SYS_pread64, 6016
.equ SYS_pwrite64, 6017
.equ SYS_preadv, 6293
.equ SYS_preadv2, 6325
.equ SYS_pwritev2, 6326
.equ SYS_pwritev, 6294
.equ SYS_ftruncate, 6075
.equ SYS_truncate, 6074
.equ SYS_fsync, 6072
.equ SYS_fdatasync, 6073
.equ SYS_flock, 6071
.equ SYS_dup, 6031
.equ SYS_dup2, 6032
.equ SYS_dup3, 6290
.equ SYS_unlink, 6085
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_read, 4003
.equ SYS_open, 4005
.equ SYS_statfs, 4099
.equ SYS_fstatfs, 4100
.equ SYS_statfs64, 4255
.equ SYS_fstatfs64, 4256
.equ SYS_sync_file_range, 4305
.equ SYS_ioprio_set, 4314
.equ SYS_ioprio_get, 4315
.equ SYS_openat2, 4437
.equ SYS_close, 4006
.equ SYS_pread64, 4200
.equ SYS_pwrite64, 4201
.equ SYS_preadv, 4330
.equ SYS_preadv2, 4361
.equ SYS_pwritev2, 4362
.equ SYS_pwritev, 4331
.equ SYS_ftruncate, 4093
.equ SYS_ftruncate64, 4212
.equ SYS_truncate, 4092
.equ SYS_truncate64, 4211
.equ SYS_fsync, 4118
.equ SYS_fdatasync, 4152
.equ SYS_flock, 4143
.equ SYS_dup, 4041
.equ SYS_dup2, 4063
.equ SYS_dup3, 4327
.equ SYS_unlink, 4010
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
    PTR $4, file
    addiu $5, $zero, 0x302
    addiu $6, $zero, 384
    call SYS_open
    move $16, $2
    .macro fs_pair path, desc, bytes, nameoff
    addiu $8, $zero, 78
    sw $8, 512 + \bytes($sp)
    sw $8, 768 + \bytes($sp)
    PTR $4, file
    .if \bytes == 96
    addiu $5, $zero, 96
    ADD $6, $sp, 512
    .else
    ADD $5, $sp, 512
    .endif
    call \path
    move $4, $16
    .if \bytes == 96
    addiu $5, $zero, 96
    ADD $6, $sp, 768
    .else
    ADD $5, $sp, 768
    .endif
    call \desc
    lw $8, 512 + \bytes($sp)
    check $8, 78
    lw $8, 768 + \bytes($sp)
    check $8, 78
#if ABI_BITS == 64
    ld $8, 520($sp)
    ld $9, 776($sp)
    ld $10, 512 + \nameoff($sp)
    ld $11, 768 + \nameoff($sp)
#else
    lw $8, 516($sp)
    lw $9, 772($sp)
    lw $10, 512 + \nameoff($sp)
    lw $11, 768 + \nameoff($sp)
#endif
    bne $8, $9, fail
    nop
    blez $8, fail
    nop
    bne $10, $11, fail
    nop
    blez $10, fail
    nop
    .endm
#if ABI_BITS == 64
    fs_pair SYS_statfs, SYS_fstatfs, 128, 72
#else
    fs_pair SYS_statfs, SYS_fstatfs, 68, 40
    fs_pair SYS_statfs64, SYS_fstatfs64, 96, 64
#endif
    addiu $9, $zero, 86
    sb $9, 80($sp)
.macro scalar nr, addr
    move $4, $16
    ADD $5, $sp, \addr
    addiu $6, $zero, 1
#if ABI_BITS
    addiu $7, $zero, 3
#else
    addiu $7, $zero, 0
    addiu $9, $zero, 3
#ifdef __MIPSEB__
    sw $zero, 16($sp)
    sw $9, 20($sp)
#else
    sw $9, 16($sp)
    sw $zero, 20($sp)
#endif
#endif
    call \nr
    check $2, 1
.endm
    scalar SYS_pwrite64, 80
    scalar SYS_pread64, 81
    lbu $8, 81($sp)
    check $8, 86
.macro vec nr, addr
    ADD $8, $sp, \addr
    addiu $9, $zero, 1
#if ABI_BITS == 64
    sd $8, 96($sp)
    sd $9, 104($sp)
#else
    sw $8, 96($sp)
    sw $9, 100($sp)
#endif
    move $4, $16
    ADD $5, $sp, 96
    addiu $6, $zero, 1
    addiu $7, $zero, 2
    move $8, $zero
    sw $zero, 16($sp)
    move $9, $zero
    sw $zero, 20($sp)
    call \nr
    check $2, 1
.endm
    addiu $9, $zero, 87
    sb $9, 80($sp)
    vec SYS_pwritev, 80
    vec SYS_preadv, 82
    lbu $8, 82($sp)
    check $8, 87
    addiu $8, $zero, 88
    sb $8, 80($sp)
    vec SYS_pwritev2, 80
    vec SYS_preadv2, 83
    lbu $8, 83($sp)
    check $8, 88
    move $4, $16
    ADD $5, $sp, 112
    addiu $6, $zero, 5
    call SYS_read
    check $2, 4
    lbu $8, 112($sp)
    check $8, 0
    lbu $8, 113($sp)
    check $8, 0
    lbu $8, 114($sp)
    check $8, 88
    lbu $8, 115($sp)
    check $8, 86
    move $4, $16
    call SYS_dup
    move $4, $2
    call SYS_close
    move $4, $16
    addiu $5, $zero, 33
    call SYS_dup2
    check $2, 33
    move $4, $16
    addiu $5, $zero, 34
    lui $6, 8
    call SYS_dup3
    check $2, 34
    move $4, $16
    addiu $5, $zero, 2
    call SYS_flock
    move $4, $16
    addiu $5, $zero, 8
    call SYS_flock
    move $4, $16
    addiu $5, $zero, 3
    call SYS_ftruncate
    PTR $4, file
    addiu $5, $zero, 2
    call SYS_truncate
#if !ABI_BITS
    move $4, $16
#ifdef __MIPSEB__
    move $6, $zero
    addiu $7, $zero, 3
#else
    addiu $6, $zero, 3
    move $7, $zero
#endif
    call SYS_ftruncate64
    PTR $4, file
#ifdef __MIPSEB__
    move $6, $zero
    addiu $7, $zero, 2
#else
    addiu $6, $zero, 2
    move $7, $zero
#endif
    call SYS_truncate64
#endif
    move $4, $16
#if ABI_BITS
    move $5, $zero
    addiu $6, $zero, 2
    addiu $7, $zero, 7
#else
    move $5, $zero
    move $6, $zero
    move $7, $zero
    addiu $8, $zero, 2
#ifdef __MIPSEB__
    sw $zero, 16($sp)
    sw $8, 20($sp)
#else
    sw $8, 16($sp)
    sw $zero, 20($sp)
#endif
    addiu $8, $zero, 7
    sw $8, 24($sp)
#endif
    call SYS_sync_file_range
    check $2, 0
    move $4, $16
    call SYS_fdatasync
    move $4, $16
    call SYS_fsync
    move $4, $16
    call SYS_close
    addiu $4, $zero, -100
    PTR $5, file
    PTR $6, how
    addiu $7, $zero, 24
    call SYS_openat2
    move $4, $2
    call SYS_close
    addiu $4, $zero, 1
    move $5, $zero
    call SYS_ioprio_get
    move $18, $2
    addiu $4, $zero, 1
    move $5, $zero
    move $6, $18
    call SYS_ioprio_set
    addiu $4, $zero, 1
    move $5, $zero
    call SYS_ioprio_get
    bne $2, $18, fail
    nop
    PTR $4, file
    call SYS_unlink
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    addiu $8, $zero, 89
    sb $8, 64($sp)
    call WRITE_NR
    addiu $4, $zero, 51
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
file: .asciz "positioned"
.balign 8
how: .dword 0x80000, 0, 0
