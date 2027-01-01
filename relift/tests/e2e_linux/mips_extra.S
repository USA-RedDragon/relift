.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_mknod, 5131
.equ SYS_mknodat, 5249
.equ SYS_unlink, 5085
.equ SYS_open, 5002
.equ SYS_utime, 5130
.equ SYS_utimes, 5226
.equ SYS_futimesat, 5251
.equ SYS_chown, 5090
.equ SYS_fchown, 5091
.equ SYS_lchown, 5092
.equ SYS_fchownat, 5250
.equ SYS_statx, 5326
.equ SYS_creat, 5083
.equ SYS_setxattr, 5180
.equ SYS_getxattr, 5183
.equ SYS_listxattr, 5186
.equ SYS_removexattr, 5189
.equ SYS_lsetxattr, 5181
.equ SYS_lgetxattr, 5184
.equ SYS_llistxattr, 5187
.equ SYS_lremovexattr, 5190
.equ SYS_fsetxattr, 5182
.equ SYS_fgetxattr, 5185
.equ SYS_flistxattr, 5188
.equ SYS_fremovexattr, 5191
.equ SYS_close, 5003
.equ SYS_fallocate, 5279
.equ SYS_lseek, 5008
.equ SYS_utimensat, 5275
.equ SYS_close_range, 5436
.equ SYS_syncfs, 5301
.equ SYS_setns, 5303
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_mknod, 6131
.equ SYS_mknodat, 6253
.equ SYS_unlink, 6085
.equ SYS_open, 6002
.equ SYS_utime, 6130
.equ SYS_utimes, 6230
.equ SYS_futimesat, 6255
.equ SYS_chown, 6090
.equ SYS_fchown, 6091
.equ SYS_lchown, 6092
.equ SYS_fchownat, 6254
.equ SYS_statx, 6330
.equ SYS_creat, 6083
.equ SYS_setxattr, 6180
.equ SYS_getxattr, 6183
.equ SYS_listxattr, 6186
.equ SYS_removexattr, 6189
.equ SYS_lsetxattr, 6181
.equ SYS_lgetxattr, 6184
.equ SYS_llistxattr, 6187
.equ SYS_lremovexattr, 6190
.equ SYS_fsetxattr, 6182
.equ SYS_fgetxattr, 6185
.equ SYS_flistxattr, 6188
.equ SYS_fremovexattr, 6191
.equ SYS_close, 6003
.equ SYS_fallocate, 6283
.equ SYS_lseek, 6008
.equ SYS_utimensat, 6279
.equ SYS_utimensat_time64, 6412
.equ SYS_close_range, 6436
.equ SYS_syncfs, 6306
.equ SYS_setns, 6308
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_mknod, 4014
.equ SYS_mknodat, 4290
.equ SYS_unlink, 4010
.equ SYS_open, 4005
.equ SYS_utime, 4030
.equ SYS_utimes, 4267
.equ SYS_futimesat, 4292
.equ SYS_chown, 4202
.equ SYS_fchown, 4095
.equ SYS_lchown, 4016
.equ SYS_fchownat, 4291
.equ SYS_statx, 4366
.equ SYS_creat, 4008
.equ SYS_setxattr, 4224
.equ SYS_getxattr, 4227
.equ SYS_listxattr, 4230
.equ SYS_removexattr, 4233
.equ SYS_lsetxattr, 4225
.equ SYS_lgetxattr, 4228
.equ SYS_llistxattr, 4231
.equ SYS_lremovexattr, 4234
.equ SYS_fsetxattr, 4226
.equ SYS_fgetxattr, 4229
.equ SYS_flistxattr, 4232
.equ SYS_fremovexattr, 4235
.equ SYS_close, 4006
.equ SYS_fallocate, 4320
.equ SYS_lseek, 4019
.equ SYS_utimensat, 4316
.equ SYS_utimensat_time64, 4412
.equ SYS_close_range, 4436
.equ SYS_syncfs, 4342
.equ SYS_setns, 4344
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
    ori $5, $zero, 0x8180
    move $6, $zero
    call SYS_mknod
    PTR $4, file
    call SYS_unlink
    addiu $4, $zero, -100
    PTR $5, file
    ori $6, $zero, 0x8180
    move $7, $zero
    call SYS_mknodat
    PTR $4, file
    addiu $5, $zero, 2
    move $6, $zero
    call SYS_open
    move $16, $2
    addiu $4, $zero, -1
    move $5, $zero
    addiu $2, $zero, SYS_setns
    syscall
    check $7, 1
    check $2, 9
    move $4, $16
    move $5, $zero
    addiu $2, $zero, SYS_setns
    syscall
    check $7, 1
    check $2, 22
    move $4, $16
    move $5, $zero
#if ABI_BITS
    addiu $6, $zero, 10
    addiu $7, $zero, 17
#else
    addiu $8, $zero, 17
#if __MIPSEB__
    move $6, $zero
    addiu $7, $zero, 10
    sw $zero, 16($sp)
    sw $8, 20($sp)
#else
    addiu $6, $zero, 10
    move $7, $zero
    sw $8, 16($sp)
    sw $zero, 20($sp)
#endif
#endif
    call SYS_fallocate
    move $4, $16
    move $5, $zero
    addiu $6, $zero, 2
    call SYS_lseek
    check $2, 27
    addiu $4, $zero, -100
    PTR $5, file
    PTR $6, times
    move $7, $zero
    call SYS_utimensat
#if ABI_BITS != 64
    addiu $4, $zero, -100
    PTR $5, file
    PTR $6, times64
    move $7, $zero
    call SYS_utimensat_time64
#endif
    PTR $4, file
    PTR $5, times
    call SYS_utime
    PTR $4, file
    PTR $5, times
    call SYS_utimes
    addiu $4, $zero, -100
    PTR $5, file
    PTR $6, times
    call SYS_futimesat
    .macro owner nr
    PTR $4, file
    addiu $5, $zero, -1
    addiu $6, $zero, -1
    call \nr
    .endm
    owner SYS_chown
    owner SYS_lchown
    move $4, $16
    addiu $5, $zero, -1
    addiu $6, $zero, -1
    call SYS_fchown
    addiu $4, $zero, -100
    PTR $5, file
    addiu $6, $zero, -1
    addiu $7, $zero, -1
    addiu $8, $zero, 256
    sw $8, 16($sp)
    call SYS_fchownat
    addiu $4, $zero, -100
    PTR $5, file
    move $6, $zero
    addiu $7, $zero, 2047
    ADD $8, $sp, 128
    sw $8, 16($sp)
    addiu $9, $zero, -1
    sw $9, 384($sp)
    call SYS_statx
    lw $8, 384($sp)
    check $8, -1
    lhu $8, 156($sp)
    andi $8, $8, 0xf000
    ori $9, $zero, 0x8000
    bne $8, $9, fail
    nop
#ifdef __MIPSEB__
    lw $8, 172($sp)
    lw $9, 244($sp)
#else
    lw $8, 168($sp)
    lw $9, 240($sp)
#endif
    check $8, 27
    lui $8, 0x4996
    ori $8, $8, 0x02d3
    bne $8, $9, fail
    nop
    lw $8, 248($sp)
    ori $9, $zero, 0x57c0
    lui $10, 1
    or $9, $9, $10
    bne $8, $9, fail
    nop
    .macro xattr_object fd
    .if \fd
    move $4, $16
    .else
    PTR $4, file
    .endif
    .endm
    .macro attributes setnr, getnr, listnr, remnr, fd
    xattr_object \fd
    PTR $5, name
    PTR $6, value
    addiu $7, $zero, 3
    addiu $8, $zero, 1
    sw $8, 16($sp)
    call \setnr
    xattr_object \fd
    PTR $5, name
    ADD $6, $sp, 400
    addiu $7, $zero, 3
    sw $zero, 400($sp)
    call \getnr
    check $2, 3
    lbu $8, 400($sp)
    check $8, 77
    lbu $8, 402($sp)
    check $8, 83
    xattr_object \fd
    ADD $5, $sp, 416
    addiu $6, $zero, 1024
    call \listnr
    sltiu $8, $2, 10
    bne $8, $zero, fail
    nop
    xattr_object \fd
    PTR $5, name
    call \remnr
    .endm
    attributes SYS_setxattr, SYS_getxattr, SYS_listxattr, SYS_removexattr, 0
    attributes SYS_lsetxattr, SYS_lgetxattr, SYS_llistxattr, SYS_lremovexattr, 0
    attributes SYS_fsetxattr, SYS_fgetxattr, SYS_flistxattr, SYS_fremovexattr, 1
    addiu $4, $zero, -1
    addiu $2, $zero, SYS_syncfs
    syscall
    check $7, 1
    check $2, 9
    addiu $4, $zero, 1
    call SYS_syncfs
    move $4, $16
    move $5, $16
    move $6, $zero
    call SYS_close_range
    PTR $4, file
    addiu $5, $zero, 384
    call SYS_creat
    move $4, $2
    call SYS_close
    PTR $4, file
    call SYS_unlink
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    addiu $8, $zero, 89
    sb $8, 64($sp)
    call WRITE_NR
    addiu $4, $zero, 58
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
.balign 8
times:
#if ABI_BITS != 64
    .word 1234567890, 77, 1234567891, 88
#endif
times64:
    .dword 1234567890, 77, 1234567891, 88
file: .asciz "more-files"
name: .asciz "user.mips"
value: .ascii "MPS"
