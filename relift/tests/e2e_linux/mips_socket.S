.set noreorder
.set noat
#if ABI_BITS == 64
#define ADD daddiu
.equ SYS_socket, 5040
.equ SYS_sendmmsg, 5302
.equ SYS_recvmmsg, 5294
.equ SYS_getsockopt, 5054
.equ SYS_setsockopt, 5053
.equ SYS_sendmsg, 5045
.equ SYS_recvmsg, 5046
.equ SYS_socketpair, 5052
.equ SYS_shutdown, 5047
.equ SYS_getsockname, 5050
.equ SYS_getpeername, 5051
.equ SYS_sendto, 5043
.equ SYS_recvfrom, 5044
.equ SYS_bind, 5048
.equ SYS_connect, 5041
.equ SYS_listen, 5049
.equ SYS_accept, 5042
.equ SYS_accept4, 5293
.equ SYS_close, 5003
#elif ABI_BITS == 32
#define ADD daddiu
.equ SYS_socket, 6040
.equ SYS_sendmmsg, 6307
.equ SYS_recvmmsg, 6298
.equ SYS_getsockopt, 6054
.equ SYS_setsockopt, 6053
.equ SYS_sendmsg, 6045
.equ SYS_recvmsg, 6046
.equ SYS_socketpair, 6052
.equ SYS_shutdown, 6047
.equ SYS_getsockname, 6050
.equ SYS_getpeername, 6051
.equ SYS_sendto, 6043
.equ SYS_recvfrom, 6044
.equ SYS_bind, 6048
.equ SYS_connect, 6041
.equ SYS_listen, 6049
.equ SYS_accept, 6042
.equ SYS_accept4, 6297
.equ SYS_close, 6003
#else
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_socket, 4183
.equ SYS_sendmmsg, 4343
.equ SYS_recvmmsg, 4335
.equ SYS_socketcall, 4102
.equ SYS_getsockopt, 4173
.equ SYS_setsockopt, 4181
.equ SYS_sendmsg, 4179
.equ SYS_recvmsg, 4177
.equ SYS_socketpair, 4184
.equ SYS_send, 4178
.equ SYS_recv, 4175
.equ SYS_shutdown, 4182
.equ SYS_getsockname, 4172
.equ SYS_getpeername, 4171
.equ SYS_sendto, 4180
.equ SYS_recvfrom, 4176
.equ SYS_bind, 4169
.equ SYS_connect, 4170
.equ SYS_listen, 4174
.equ SYS_accept, 4168
.equ SYS_accept4, 4334
.equ SYS_close, 4006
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
    ADD $sp, $sp, -256
    addiu $4, $zero, 1
    lui $5, 8
    ori $5, $5, 0x82
    move $6, $zero
    ADD $7, $sp, 32
    call SYS_socketpair
    lw $16, 32($sp)
    lw $17, 36($sp)
    addiu $8, $zero, 1
    sw $8, 52($sp)
    move $4, $16
    ori $5, $zero, 0xffff
    addiu $6, $zero, 4
    ADD $7, $sp, 52
    addiu $8, $zero, 4
    sw $8, 16($sp)
    call SYS_setsockopt
    .macro option name, expected
    addiu $8, $zero, 4
    sw $8, 56($sp)
    sw $zero, 52($sp)
    move $4, $16
    ori $5, $zero, 0xffff
    addiu $6, $zero, \name
    ADD $7, $sp, 52
    ADD $8, $sp, 56
    sw $8, 16($sp)
    call SYS_getsockopt
    lw $8, 52($sp)
    check $8, \expected
    lw $8, 56($sp)
    check $8, 4
    .endm
    option 4, 1
    option 0x1008, 2
#if ABI_BITS == 64
#define STORE sd
#define WORD 8
#else
#define STORE sw
#define WORD 4
#endif
    ADD $20, $sp, 128
    ADD $21, $sp, 192
    STORE $zero, 0($20)
    STORE $zero, WORD($20)
    STORE $21, 2 * WORD($20)
    addiu $8, $zero, 2
    STORE $8, 3 * WORD($20)
    STORE $zero, 4 * WORD($20)
    STORE $zero, 5 * WORD($20)
    STORE $zero, 6 * WORD($20)
    addiu $8, $zero, 1
    STORE $8, WORD($21)
    STORE $8, 3 * WORD($21)
    ADD $8, $sp, 96
    STORE $8, 0($21)
    ADD $8, $sp, 99
    STORE $8, 2 * WORD($21)
    addiu $8, $zero, 81
    sb $8, 96($sp)
    addiu $8, $zero, 82
    sb $8, 99($sp)
    move $4, $16
    move $5, $20
    move $6, $zero
    call SYS_sendmsg
    check $2, 2
    ADD $8, $sp, 98
    STORE $8, 0($21)
    ADD $8, $sp, 97
    STORE $8, 2 * WORD($21)
    addiu $8, $zero, -1
    sw $8, 6 * WORD($20)
    move $4, $17
    move $5, $20
    move $6, $zero
    call SYS_recvmsg
    check $2, 2
    lw $8, 6 * WORD($20)
    check $8, 0
    lbu $8, 98($sp)
    check $8, 81
    lbu $8, 97($sp)
    check $8, 82
    .macro batch nr
    move $4, $16
    move $5, $20
    addiu $6, $zero, 1
    move $7, $zero
    sw $zero, 7 * WORD($20)
    call SYS_sendmmsg
    check $2, 1
    lw $8, 7 * WORD($20)
    check $8, 2
    sw $zero, 7 * WORD($20)
    sb $zero, 98($sp)
    sb $zero, 97($sp)
    move $4, $17
    move $5, $20
    addiu $6, $zero, 1
    move $7, $zero
    move $8, $zero
    sw $zero, 16($sp)
    call \nr
    check $2, 1
    lw $8, 7 * WORD($20)
    check $8, 2
    lbu $8, 98($sp)
    check $8, 81
    lbu $8, 97($sp)
    check $8, 82
    .endm
    batch SYS_recvmmsg
#if !ABI_BITS
    addiu $8, $zero, 1
    sw $8, 224($sp)
    sw $8, 228($sp)
    sw $zero, 232($sp)
    ADD $8, $sp, 240
    sw $8, 236($sp)
    addiu $4, $zero, 8
    ADD $5, $sp, 224
    call SYS_socketcall
    lw $4, 240($sp)
    call SYS_close
    lw $4, 244($sp)
    call SYS_close
#endif
    addiu $8, $zero, 83
    sb $8, 40($sp)
    move $4, $16
    ADD $5, $sp, 40
    addiu $6, $zero, 1
    move $7, $zero
    move $8, $zero
    move $9, $zero
    sw $zero, 16($sp)
    sw $zero, 20($sp)
    call SYS_sendto
    check $2, 1
    move $4, $17
    ADD $5, $sp, 41
    addiu $6, $zero, 1
    addiu $7, $zero, 2
    move $8, $zero
    move $9, $zero
    call SYS_recvfrom
    check $2, 1
    lbu $8, 41($sp)
    check $8, 83
#if !ABI_BITS
    move $4, $17
    ADD $5, $sp, 41
    addiu $6, $zero, 1
    move $7, $zero
    call SYS_recv
    check $2, 1
    move $4, $16
    ADD $5, $sp, 40
    addiu $6, $zero, 1
    move $7, $zero
    call SYS_send
    check $2, 1
#endif
    move $4, $16
    addiu $5, $zero, 1
    call SYS_shutdown
    move $4, $17
    ADD $5, $sp, 42
    addiu $6, $zero, 2
    move $7, $zero
    move $8, $zero
    move $9, $zero
    call SYS_recvfrom
    check $2, 1
    move $4, $17
    ADD $5, $sp, 43
    addiu $6, $zero, 1
    move $7, $zero
    move $8, $zero
    move $9, $zero
    call SYS_recvfrom
    check $2, 0
    move $4, $16
    call SYS_close
    move $4, $17
    call SYS_close
    addiu $4, $zero, 2
    addiu $5, $zero, 2
    move $6, $zero
    call SYS_socket
    move $16, $2
    addiu $8, $zero, 2
    sh $8, 64($sp)
    sh $zero, 66($sp)
    sw $zero, 68($sp)
    addiu $8, $zero, 127
    sb $8, 68($sp)
    addiu $8, $zero, 1
    sb $8, 71($sp)
    sw $zero, 72($sp)
    sw $zero, 76($sp)
    move $4, $16
    ADD $5, $sp, 64
    addiu $6, $zero, 16
    call SYS_bind
    move $4, $16
    addiu $5, $zero, 1
    call SYS_listen
    addiu $8, $zero, 16
    sw $8, 48($sp)
    move $4, $16
    ADD $5, $sp, 64
    ADD $6, $sp, 48
    call SYS_getsockname
    lhu $8, 64($sp)
    check $8, 2
    lhu $19, 66($sp)
    beq $19, $zero, fail
    nop
    .macro client nr
    addiu $4, $zero, 2
    addiu $5, $zero, 2
    move $6, $zero
    call SYS_socket
    move $17, $2
    move $4, $17
    ADD $5, $sp, 64
    addiu $6, $zero, 16
    call SYS_connect
    move $4, $16
    move $5, $zero
    move $6, $zero
    lui $7, 8
    ori $7, $7, 128
    call \nr
    move $18, $2
    move $4, $17
    ADD $5, $sp, 80
    ADD $6, $sp, 48
    call SYS_getpeername
    lhu $8, 82($sp)
    bne $8, $19, fail
    nop
    move $4, $17
    call SYS_close
    move $4, $18
    call SYS_close
    .endm
    client SYS_accept
    client SYS_accept4
    move $4, $16
    call SYS_close
    addiu $4, $zero, 1
    ADD $5, $sp, 42
    addiu $6, $zero, 1
    call WRITE_NR
    addiu $4, $zero, 62
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
