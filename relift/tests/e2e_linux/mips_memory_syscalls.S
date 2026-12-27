.set noreorder
.set noat
.text
.globl _start
.type _start, @function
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
    addiu $sp, $sp, -32
    addiu $4, $zero, 0
    call 4045
    addu $16, $zero, $2
    addiu $17, $16, 4096
    addu $4, $zero, $17
    call 4045
    expect $2, $17
    addiu $8, $zero, 85
    sb $8, 0($16)
    lbu $9, 0($16)
    expect $8, $9
    addu $4, $zero, $16
    call 4045
    expect $2, $16
    addiu $4, $zero, 0
    addiu $5, $zero, 4096
    addiu $6, $zero, 3
    addiu $7, $zero, 0x802
    addiu $8, $zero, -1
    sw $8, 16($sp)
    sw $zero, 20($sp)
    call 4210
    addu $16, $zero, $2
    lbu $8, 0($16)
    expect $8, $zero
    addiu $8, $zero, 34
    sb $8, 0($16)
    addu $4, $zero, $16
    addiu $5, $zero, 4096
    addiu $6, $zero, 0
    call 4125
    addiu $6, $zero, 1
    call 4125
    lbu $8, 0($16)
    addiu $9, $zero, 34
    expect $8, $9
    addu $4, $zero, $16
    addiu $5, $zero, 4096
    addiu $6, $zero, 3
    lui $7, 0x10
    ori $7, $7, 0x802
    addiu $2, $zero, 4210
    syscall
    addiu $8, $zero, 1
    expect $7, $8
    addiu $8, $zero, 17
    expect $2, $8
    addu $4, $zero, $16
    addiu $5, $zero, 4096
    call 4091
    addiu $6, $zero, 1
    lui $7, 0x10
    ori $7, $7, 0x801
    call 4210
    expect $2, $16
    lbu $8, 0($16)
    expect $8, $zero
    call 4091
    addu $4, $zero, $zero
    addiu $5, $zero, 4096
    addiu $6, $zero, 1
    addiu $7, $zero, 2
    sw $zero, 16($sp)
    addiu $8, $zero, 1
    sw $8, 20($sp)
    call 4210
    addu $16, $zero, $2
    lbu $8, 0($16)
    addiu $9, $zero, 90
    expect $8, $9
    addiu $4, $zero, 1
    addu $5, $zero, $16
    addiu $6, $zero, 1
    call 4004
    addu $4, $zero, $16
    addiu $5, $zero, 4096
    call 4091
    addiu $4, $zero, 38
    addiu $2, $zero, EXIT_NR
    syscall
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
