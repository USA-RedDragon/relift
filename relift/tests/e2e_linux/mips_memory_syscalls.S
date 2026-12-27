.set noreorder
.set noat
.text
.globl _start
.type _start, @function
#ifdef ABI_BITS
#define ADDPTR daddiu
#define MOVEPTR daddu
#if ABI_BITS == 64
#define SYS_MMAP 5009
#define SYS_MPROTECT 5010
#define SYS_MUNMAP 5011
#define SYS_BRK 5012
#else
#define SYS_MMAP 6009
#define SYS_MPROTECT 6010
#define SYS_MUNMAP 6011
#define SYS_BRK 6012
#endif
#else
#define ADDPTR addiu
#define MOVEPTR addu
#define SYS_MMAP 4210
#define SYS_MPROTECT 4125
#define SYS_MUNMAP 4091
#define SYS_BRK 4045
#define WRITE_NR 4004
#endif
.macro mmap_args fd, page
    addiu $8, $zero, \fd
#ifdef ABI_BITS
    daddiu $9, $zero, (4096 * \page)
#else
    sw $8, 16($sp)
    addiu $8, $zero, \page
    sw $8, 20($sp)
#endif
.endm
.macro call nr
    addiu $2, $zero, \nr
    syscall
    bne $7, $zero, fail
    nop
.endm
.macro expect a, b
    bne \a, \b, fail
    nop
.endm
_start:
    ADDPTR $sp, $sp, -32
    addiu $4, $zero, 0
    call SYS_BRK
    MOVEPTR $16, $zero, $2
    ADDPTR $17, $16, 4096
    MOVEPTR $4, $zero, $17
    call SYS_BRK
    expect $2, $17
    addiu $8, $zero, 85
    sb $8, 0($16)
    lbu $9, 0($16)
    expect $8, $9
    MOVEPTR $4, $zero, $16
    call SYS_BRK
    expect $2, $16
    addiu $4, $zero, 0
    addiu $5, $zero, 4096
    addiu $6, $zero, 3
    addiu $7, $zero, 0x802
    mmap_args -1, 0
    call SYS_MMAP
    MOVEPTR $16, $zero, $2
    lbu $8, 0($16)
    expect $8, $zero
    addiu $8, $zero, 34
    sb $8, 0($16)
    MOVEPTR $4, $zero, $16
    addiu $5, $zero, 4096
    addiu $6, $zero, 0
    call SYS_MPROTECT
    addiu $6, $zero, 1
    call SYS_MPROTECT
    lbu $8, 0($16)
    addiu $9, $zero, 34
    expect $8, $9
    MOVEPTR $4, $zero, $16
    addiu $5, $zero, 4096
    addiu $6, $zero, 3
    lui $7, 0x10
    ori $7, $7, 0x802
    mmap_args -1, 0
    addiu $2, $zero, SYS_MMAP
    syscall
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 17
    expect $2, $8
    MOVEPTR $4, $zero, $16
    addiu $5, $zero, 4096
    call SYS_MUNMAP
    addiu $6, $zero, 1
    lui $7, 0x10
    ori $7, $7, 0x801
    mmap_args -1, 0
    call SYS_MMAP
    expect $2, $16
    lbu $8, 0($16)
    expect $8, $zero
    call SYS_MUNMAP
    MOVEPTR $4, $zero, $zero
    addiu $5, $zero, 4096
    addiu $6, $zero, 1
    addiu $7, $zero, 2
    mmap_args 0, 1
    call SYS_MMAP
    MOVEPTR $16, $zero, $2
    lbu $8, 0($16)
    addiu $9, $zero, 90
    expect $8, $9
    addiu $4, $zero, 1
    MOVEPTR $5, $zero, $16
    addiu $6, $zero, 1
    call WRITE_NR
    MOVEPTR $4, $zero, $16
    addiu $5, $zero, 4096
    call SYS_MUNMAP
    addiu $4, $zero, 38
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
