.set noreorder
.set noat
#ifdef __MIPSEB__
.equ LOW32, 4
#else
.equ LOW32, 0
#endif
.equ SIGUSR1, 16
.equ SYS_GETTID, 4222
.equ SYS_TKILL, 4236
.equ SYS_RT_SIGACTION, 4194
.equ SYS_RT_SIGRETURN, 4193
.equ FRAME_INFO, 24
.equ FRAME_UC, 152
.equ FRAME_GPR, 192
.equ FRAME_HI, 728
.equ FRAME_LO, 736
.text
.globl _start
.type _start, @function
_start:
    lui $a1, %hi(action)
    addiu $a1, $a1, %lo(action)
    addiu $a0, $zero, SIGUSR1
    addiu $a2, $zero, 0
    addiu $a3, $zero, 16
    addiu $v0, $zero, SYS_RT_SIGACTION
    syscall
    bne $a3, $zero, fail
    nop
    addiu $v0, $zero, SYS_GETTID
    syscall
    bne $a3, $zero, fail
    addu $s4, $v0, $zero
    addu $s3, $sp, $zero
    addiu $s2, $zero, 0
send:
    lui $8, 0x3fc0
    mtc1 $8, $f4
    cvt.d.s $f6, $f4
    addiu $8, $zero, 2
    ctc1 $8, $31
    addiu $s0, $zero, 6
    mthi $s0
    mtlo $s0
    addu $a0, $s4, $zero
    addiu $a1, $zero, SIGUSR1
    beq $18, $zero, deliver
    addiu $2, $zero, SYS_TKILL
    addiu $8, $zero, 2
    beq $18, $8, deliver
    addiu $2, $zero, 4037
    move $5, $20
    addiu $6, $zero, 16
    addiu $2, $zero, 4266
deliver:
    syscall
returned:
    cfc1 $8, $31
    andi $8, $8, 3
    addiu $9, $zero, 3
    bne $8, $9, fail
    nop
    mfc1 $8, $f4
    lui $9, 0x4000
    bne $8, $9, fail
    nop
    cvt.s.d $f8, $f6
    mfc1 $8, $f8
    lui $9, 0x3fc0
    bne $8, $9, fail
    nop
    bne $a3, $zero, fail
    addiu $t0, $zero, 42
    bne $s0, $t0, fail
    mfhi $t0
    addiu $t1, $zero, 43
    bne $t0, $t1, fail
    mflo $t0
    addiu $t1, $zero, 44
    bne $t0, $t1, fail
    addiu $s2, $s2, 1
    addiu $t0, $zero, 3
    bne $s2, $t0, send
    nop
    lui $a1, %hi(message)
    addiu $a1, $a1, %lo(message)
    addiu $a0, $zero, 1
    addiu $a2, $zero, 12
    addiu $v0, $zero, 4004
    syscall
    addiu $a0, $zero, 26
    addiu $v0, $zero, EXIT_NR
    syscall
fail:
    addiu $a0, $zero, 99
    addiu $v0, $zero, EXIT_NR
    syscall
.size _start, .-_start
.type handler, @function
.equ FCSR, 708
.equ F4, FRAME_GPR + 256 + 32 + LOW32
handler:
    lw $8, F4($sp)
    lui $9, 0x3fc0
    bne $8, $9, fail
    nop
    lw $8, FCSR($sp)
    andi $8, $8, 3
    addiu $9, $zero, 2
    bne $8, $9, fail
    nop
    lui $8, 0x4000
    sw $8, F4($sp)
    addiu $8, $zero, 3
    sw $8, FCSR($sp)
    mtc1 $zero, $f4
    cvt.d.s $f6, $f4
    ctc1 $zero, $31
    addiu $t0, $zero, SIGUSR1
    bne $a0, $t0, fail
    lw $t1, 0($a1)
    bne $t1, $t0, fail
    lw $t1, 4($a1)
    addiu $10, $zero, 2
    addiu $t0, $zero, -6
    subu $10, $10, $18
    movz $t0, $zero, $10
    bne $t1, $t0, fail
    lw $t1, 8($a1)
    bne $t1, $zero, fail
    addiu $t0, $sp, FRAME_INFO
    bne $a1, $t0, fail
    addiu $t0, $sp, FRAME_UC
    bne $a2, $t0, fail
    lw $t1, FRAME_GPR + 29 * 8 + LOW32($sp)
    bne $s3, $t1, fail
    lui $t0, %hi(handler)
    addiu $t0, $t0, %lo(handler)
    bne $t9, $t0, fail
    addiu $t0, $zero, 42
    sw $t0, FRAME_GPR + 16 * 8 + LOW32($sp)
    addiu $t0, $zero, 43
    sw $t0, FRAME_HI + LOW32($sp)
    addiu $t0, $zero, 44
    sw $t0, FRAME_LO + LOW32($sp)
    bne $s2, $zero, explicit_rt_sigreturn
    nop
    jr $ra
    nop
explicit_rt_sigreturn:
    addiu $v0, $zero, SYS_RT_SIGRETURN
    syscall
    j fail
    nop
.size handler, .-handler
.section .rodata
.balign 4
action:
    .word 8, handler, 0, 0, 0, 0
message:
    .ascii "mips signal\n"
