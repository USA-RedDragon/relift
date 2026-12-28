.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_pipe, 5021
.equ SYS_timerfd_create, 5280
.equ SYS_timer_create, 5216
.equ SYS_timer_settime, 5217
.equ SYS_timer_gettime, 5218
.equ SYS_timer_getoverrun, 5219
.equ SYS_timer_delete, 5220
.equ SYS_timerfd_gettime, 5281
.equ SYS_timerfd_settime, 5282
.equ SYS_getitimer, 5035
.equ SYS_setitimer, 5036
.equ SYS_alarm, 5037
.equ SYS_eventfd, 5278
.equ SYS_eventfd2, 5284
.equ SYS_epoll_create, 5207
.equ SYS_epoll_create1, 5285
.equ SYS_epoll_ctl, 5208
.equ SYS_epoll_wait, 5209
.equ SYS_epoll_pwait, 5272
.equ SYS_epoll_pwait2, 5441
.equ SYS_inotify_init, 5243
.equ SYS_inotify_init1, 5288
.equ SYS_inotify_add_watch, 5244
.equ SYS_inotify_rm_watch, 5245
.equ SYS_memfd_create, 5314
.equ SYS_write, 5001
.equ SYS_poll, 5007
.equ SYS_vmsplice, 5266
.equ SYS_tee, 5265
.equ SYS_splice, 5263
.equ SYS_sendfile, 5039
.equ SYS_copy_file_range, 5320
.equ SYS__newselect, 5022
.equ SYS_pselect6, 5260
.equ SYS_ppoll, 5261
.equ SYS_read, 5000
.equ SYS_close, 5003
.equ SYS_pipe2, 5287
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_pipe, 6021
.equ SYS_timerfd_create, 6284
.equ SYS_timer_create, 6220
.equ SYS_timer_settime, 6221
.equ SYS_timer_gettime, 6222
.equ SYS_timer_getoverrun, 6223
.equ SYS_timer_delete, 6224
.equ SYS_timer_gettime64, 6408
.equ SYS_timer_settime64, 6409
.equ SYS_timerfd_gettime, 6285
.equ SYS_timerfd_settime, 6286
.equ SYS_timerfd_gettime64, 6410
.equ SYS_timerfd_settime64, 6411
.equ SYS_getitimer, 6035
.equ SYS_setitimer, 6036
.equ SYS_alarm, 6037
.equ SYS_eventfd, 6282
.equ SYS_eventfd2, 6288
.equ SYS_epoll_create, 6207
.equ SYS_epoll_create1, 6289
.equ SYS_epoll_ctl, 6208
.equ SYS_epoll_wait, 6209
.equ SYS_epoll_pwait, 6276
.equ SYS_epoll_pwait2, 6441
.equ SYS_inotify_init, 6247
.equ SYS_inotify_init1, 6292
.equ SYS_inotify_add_watch, 6248
.equ SYS_inotify_rm_watch, 6249
.equ SYS_memfd_create, 6318
.equ SYS_write, 6001
.equ SYS_poll, 6007
.equ SYS_vmsplice, 6270
.equ SYS_tee, 6269
.equ SYS_splice, 6267
.equ SYS_sendfile, 6039
.equ SYS_sendfile64, 6219
.equ SYS_copy_file_range, 6324
.equ SYS__newselect, 6022
.equ SYS_pselect6, 6264
.equ SYS_pselect6_time64, 6413
.equ SYS_ppoll, 6265
.equ SYS_read, 6000
.equ SYS_close, 6003
.equ SYS_pipe2, 6291
.equ SYS_ppoll_time64, 6414
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_pipe, 4042
.equ SYS_timerfd_create, 4321
.equ SYS_timer_create, 4257
.equ SYS_timer_settime, 4258
.equ SYS_timer_gettime, 4259
.equ SYS_timer_getoverrun, 4260
.equ SYS_timer_delete, 4261
.equ SYS_timer_gettime64, 4408
.equ SYS_timer_settime64, 4409
.equ SYS_timerfd_gettime, 4322
.equ SYS_timerfd_settime, 4323
.equ SYS_timerfd_gettime64, 4410
.equ SYS_timerfd_settime64, 4411
.equ SYS_getitimer, 4105
.equ SYS_setitimer, 4104
.equ SYS_alarm, 4027
.equ SYS_time, 4013
.equ SYS_eventfd, 4319
.equ SYS_eventfd2, 4325
.equ SYS_epoll_create, 4248
.equ SYS_epoll_create1, 4326
.equ SYS_epoll_ctl, 4249
.equ SYS_epoll_wait, 4250
.equ SYS_epoll_pwait, 4313
.equ SYS_epoll_pwait2, 4441
.equ SYS_inotify_init, 4284
.equ SYS_inotify_init1, 4329
.equ SYS_inotify_add_watch, 4285
.equ SYS_inotify_rm_watch, 4286
.equ SYS_memfd_create, 4354
.equ SYS_write, 4004
.equ SYS_poll, 4188
.equ SYS_vmsplice, 4307
.equ SYS_tee, 4306
.equ SYS_splice, 4304
.equ SYS_sendfile, 4207
.equ SYS_sendfile64, 4237
.equ SYS_copy_file_range, 4360
.equ SYS__newselect, 4142
.equ SYS_pselect6, 4301
.equ SYS_pselect6_time64, 4413
.equ SYS_ppoll, 4302
.equ SYS_read, 4003
.equ SYS_close, 4006
.equ SYS_pipe2, 4328
.equ SYS_ppoll_time64, 4414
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
    addiu $23, $zero, 89
    ADD $sp, $sp, -2048
    addiu $4, $zero, 3
    addiu $5, $zero, -1
    call SYS_eventfd
    move $4, $2
    call SYS_close
    addiu $4, $zero, 2
    lui $5, 8
    ori $5, $5, 129
    call SYS_eventfd2
    move $18, $2
    addiu $4, $zero, 1
    call SYS_epoll_create
    move $4, $2
    call SYS_close
    lui $4, 8
    call SYS_epoll_create1
    move $19, $2
    addiu $8, $zero, 1
    sw $8, 128($sp)
    addiu $8, $zero, 1234
    sw $8, 136($sp)
    addiu $8, $zero, 5678
    sw $8, 140($sp)
    move $4, $19
    addiu $5, $zero, 1
    move $6, $18
    ADD $7, $sp, 128
    call SYS_epoll_ctl
    .macro wait_event nr
    move $4, $19
    ADD $5, $sp, 160
    addiu $6, $zero, 1
    move $7, $zero
    move $8, $zero
    addiu $9, $zero, 16
    sw $zero, 16($sp)
    sw $9, 20($sp)
    sw $zero, 168($sp)
    sw $zero, 172($sp)
    sw $9, 176($sp)
    call \nr
    check $2, 1
    lw $8, 160($sp)
    check $8, 1
    lw $8, 168($sp)
    check $8, 1234
    lw $8, 172($sp)
    check $8, 5678
    lw $8, 176($sp)
    check $8, 16
    .endm
    wait_event SYS_epoll_wait
    wait_event SYS_epoll_pwait
    wait_event SYS_epoll_pwait2
    move $4, $18
    ADD $5, $sp, 192
    addiu $6, $zero, 8
    call SYS_read
    check $2, 8
#ifdef __MIPSEB__
    lw $8, 196($sp)
    lw $9, 192($sp)
#else
    lw $8, 192($sp)
    lw $9, 196($sp)
#endif
    check $8, 1
    check $9, 0
    move $4, $18
    call SYS_close
    move $4, $19
    call SYS_close
    addiu $4, $zero, -1
    call SYS_inotify_init
    move $4, $2
    call SYS_close
    lui $4, 8
    ori $4, $4, 128
    call SYS_inotify_init1
    move $18, $2
    move $4, $18
    PTR $5, dot
    addiu $6, $zero, 256
    call SYS_inotify_add_watch
    move $4, $18
    move $5, $2
    call SYS_inotify_rm_watch
    move $4, $18
    call SYS_close
    PTR $4, dot
    addiu $5, $zero, 1
    call SYS_memfd_create
    move $4, $2
    call SYS_close
#if !ABI_BITS
    ADD $4, $sp, 232
    call SYS_time
    lw $8, 232($sp)
    bne $8, $2, fail
    nop
#endif
    move $4, $zero
    call SYS_alarm
    check $2, 0
    .macro clear_timer
    sw $zero, 256($sp)
    sw $zero, 260($sp)
    sw $zero, 264($sp)
    sw $zero, 268($sp)
    sw $zero, 272($sp)
    sw $zero, 276($sp)
    sw $zero, 280($sp)
    sw $zero, 284($sp)
    .endm
    .macro timer_guard bytes
    addiu $8, $zero, -1
    sw $8, 304($sp)
    sw $8, 304 + \bytes - 4($sp)
    sw $8, 304 + \bytes($sp)
    .endm
    .macro timer_check bytes
    lw $8, 304($sp)
    check $8, 0
    lw $8, 304 + \bytes - 4($sp)
    check $8, 0
    lw $8, 304 + \bytes($sp)
    check $8, -1
    .endm
#if ABI_BITS == 64
#define TS_BYTES 32
#else
#define TS_BYTES 16
#endif
    clear_timer
    timer_guard TS_BYTES
    move $4, $zero
    ADD $5, $sp, 256
    ADD $6, $sp, 304
    call SYS_setitimer
    timer_check TS_BYTES
    timer_guard TS_BYTES
    move $4, $zero
    ADD $5, $sp, 304
    call SYS_getitimer
    timer_check TS_BYTES
    addiu $4, $zero, 1
    lui $5, 8
    ori $5, $5, 128
    call SYS_timerfd_create
    move $18, $2
    .macro timer_pair setnr, getnr, bytes
    timer_guard \bytes
    move $4, $18
    move $5, $zero
    ADD $6, $sp, 256
    ADD $7, $sp, 304
    call \setnr
    timer_check \bytes
    timer_guard \bytes
    move $4, $18
    ADD $5, $sp, 304
    call \getnr
    timer_check \bytes
    .endm
    timer_pair SYS_timerfd_settime, SYS_timerfd_gettime, TS_BYTES
#if ABI_BITS != 64
    timer_pair SYS_timerfd_settime64, SYS_timerfd_gettime64, 32
#endif
    move $4, $18
    call SYS_close
    addiu $4, $zero, 1
    move $5, $zero
    ADD $6, $sp, 352
    call SYS_timer_create
    lw $18, 352($sp)
    timer_pair SYS_timer_settime, SYS_timer_gettime, TS_BYTES
#if ABI_BITS != 64
    timer_pair SYS_timer_settime64, SYS_timer_gettime64, 32
#endif
    move $4, $18
    call SYS_timer_getoverrun
    check $2, 0
    move $4, $18
    call SYS_timer_delete
    call SYS_pipe
    move $16, $2
    move $17, $3
    addiu $8, $zero, 76
    sb $8, 76($sp)
    move $4, $17
    ADD $5, $sp, 76
    addiu $6, $zero, 1
    call SYS_write
    sw $16, 80($sp)
    addiu $8, $zero, 1
    sh $8, 84($sp)
    sh $zero, 86($sp)
    ADD $4, $sp, 80
    addiu $5, $zero, 1
    addiu $6, $zero, 0
    call SYS_poll
    check $2, 1
    .macro select_ready nr
    addiu $4, $16, 1
    ADD $5, $sp, 112
    move $6, $zero
    move $7, $zero
    ADD $8, $sp, 96
    move $9, $zero
    sw $8, 16($sp)
    sw $zero, 20($sp)
    sw $zero, 96($sp)
    sw $zero, 100($sp)
    sw $zero, 104($sp)
    sw $zero, 108($sp)
    addiu $18, $zero, 1
    sllv $18, $18, $16
#if ABI_BITS == 64
    sd $18, 112($sp)
#else
    sw $18, 112($sp)
#endif
    call \nr
    check $2, 1
#if ABI_BITS == 64
    ld $8, 112($sp)
#else
    lw $8, 112($sp)
#endif
    bne $8, $18, fail
    nop
    .endm
    select_ready SYS__newselect
    select_ready SYS_pselect6
#if ABI_BITS != 64
    select_ready SYS_pselect6_time64
#endif
    lhu $8, 86($sp)
    check $8, 1
    sw $zero, 96($sp)
    sw $zero, 100($sp)
    sw $zero, 104($sp)
    sw $zero, 108($sp)
    sw $zero, 16($sp)
    sh $zero, 86($sp)
    addiu $9, $zero, 1234
#if ABI_BITS != 64
    sw $9, 100($sp)
#elif defined(__MIPSEB__)
    sw $9, 108($sp)
#else
    sw $9, 104($sp)
#endif
    ADD $4, $sp, 80
    addiu $5, $zero, 1
    ADD $6, $sp, 96
    addiu $7, $zero, 0
    addiu $8, $zero, 0
    call SYS_ppoll
    check $2, 1
    lhu $8, 86($sp)
    check $8, 1
#if ABI_BITS != 64
    sh $zero, 86($sp)
    sw $zero, 96($sp)
    sw $zero, 100($sp)
    addiu $9, $zero, 2345
#ifdef __MIPSEB__
    sw $9, 108($sp)
#else
    sw $9, 104($sp)
#endif
    ADD $4, $sp, 80
    addiu $5, $zero, 1
    ADD $6, $sp, 96
    addiu $7, $zero, 0
    addiu $8, $zero, 0
    call SYS_ppoll_time64
    check $2, 1
    lhu $8, 86($sp)
    check $8, 1
#endif
    move $4, $16
    ADD $5, $sp, 77
    addiu $6, $zero, 1
    call SYS_read
    lbu $8, 77($sp)
    check $8, 76
    call SYS_pipe
    move $20, $2
    move $21, $3
    ADD $8, $sp, 76
    addiu $9, $zero, 1
#if ABI_BITS == 64
    sd $8, 352($sp)
    sd $9, 360($sp)
#else
    sw $8, 352($sp)
    sw $9, 356($sp)
#endif
    move $4, $17
    ADD $5, $sp, 352
    addiu $6, $zero, 1
    move $7, $zero
    call SYS_vmsplice
    check $2, 1
    move $4, $16
    move $5, $21
    addiu $6, $zero, 1
    move $7, $zero
    call SYS_tee
    check $2, 1
    .macro verify_byte fd
    sb $zero, 77($sp)
    move $4, \fd
    ADD $5, $sp, 77
    addiu $6, $zero, 1
    call SYS_read
    check $2, 1
    lbu $8, 77($sp)
    check $8, 76
    .endm
    verify_byte $20
    .macro transfer_one nr, src, dst
    move $4, \src
    move $5, $zero
    move $6, \dst
    move $7, $zero
    addiu $8, $zero, 1
    move $9, $zero
    sw $8, 16($sp)
    sw $9, 20($sp)
    call \nr
    check $2, 1
    .endm
    transfer_one SYS_splice, $16, $21
    verify_byte $20
    move $4, $20
    call SYS_close
    move $4, $21
    call SYS_close
    .macro new_memfd fd
    PTR $4, dot
    move $5, $zero
    call SYS_memfd_create
    move \fd, $2
    .endm
    new_memfd $20
    new_memfd $21
    move $4, $20
    ADD $5, $sp, 76
    addiu $6, $zero, 1
    call SYS_write
    check $2, 1
    .macro send_one nr, fd, width
    sw $zero, 368($sp)
    sw $zero, 372($sp)
    addiu $8, $zero, -1
    sw $8, 368 + \width($sp)
    move $4, $17
    move $5, \fd
    ADD $6, $sp, 368
    addiu $7, $zero, 1
    call \nr
    check $2, 1
#ifdef __MIPSEB__
    lw $8, 368 + \width - 4($sp)
#else
    lw $8, 368($sp)
#endif
    check $8, 1
    lw $8, 368 + \width($sp)
    check $8, -1
    verify_byte $16
    .endm
#if ABI_BITS == 64
    send_one SYS_sendfile, $20, 8
#else
    send_one SYS_sendfile, $20, 4
    send_one SYS_sendfile64, $20, 8
#endif
    move $4, $20
    ADD $5, $sp, 384
    sw $zero, 384($sp)
    sw $zero, 388($sp)
    move $6, $21
    move $7, $zero
    addiu $8, $zero, 1
    move $9, $zero
    sw $8, 16($sp)
    sw $9, 20($sp)
    call SYS_copy_file_range
    check $2, 1
#if ABI_BITS == 64
    send_one SYS_sendfile, $21, 8
#else
    send_one SYS_sendfile64, $21, 8
    new_memfd $22
    move $4, $20
    PTR $5, dot
    addiu $6, $zero, 2
    lui $7, 0x7fff
    ori $7, $7, 0xfffe
#if ABI_BITS == 32
    call 6017
#else
#ifdef __MIPSEB__
    sw $zero, 16($sp)
    sw $7, 20($sp)
#else
    sw $7, 16($sp)
    sw $zero, 20($sp)
#endif
    call 4201
#endif
    check $2, 2
    lui $19, 0x7fff
    ori $19, $19, 0xffff
    addiu $8, $19, -1
    sw $8, 400($sp)
    addiu $8, $zero, 1234
    sw $8, 404($sp)
    move $4, $22
    move $5, $20
    ADD $6, $sp, 400
    addiu $7, $zero, 2
    call SYS_sendfile
    addiu $18, $zero, 1
    beq $2, $18, clipped
    nop
    check $2, 2
    addiu $18, $zero, 2
    addiu $23, $zero, 81
    lw $8, 400($sp)
    lui $9, 0x8000
    bne $8, $9, fail
    nop
    b position
    nop
clipped:
    lw $8, 400($sp)
    bne $8, $19, fail
    lw $8, 404($sp)
    check $8, 1234
    move $4, $22
    move $5, $20
    ADD $6, $sp, 400
    addiu $7, $zero, 1
    addiu $2, $zero, SYS_sendfile
    syscall
    check $7, 1
    check $2, 79
    lw $8, 400($sp)
    bne $8, $19, fail
    nop
position:
    lw $8, 404($sp)
    check $8, 1234
    move $4, $22
    move $5, $zero
    addiu $6, $zero, 1
#if ABI_BITS == 32
    call 6008
#else
    call 4019
#endif
    bne $2, $18, fail
    nop
    move $4, $22
    call SYS_close
#endif
    move $4, $20
    call SYS_close
    move $4, $21
    call SYS_close
    move $4, $16
    call SYS_close
    move $4, $17
    call SYS_close
    ADD $4, $sp, 80
    addiu $5, $zero, 128
    call SYS_pipe2
    lw $16, 80($sp)
    lw $17, 84($sp)
    move $4, $16
    addiu $5, $zero, 3
#if ABI_BITS == 64
    call 5070
#elif ABI_BITS == 32
    call 6070
#else
    call 4055
#endif
    andi $8, $2, 128
    check $8, 128
    sb $zero, 77($sp)
    move $4, $17
    ADD $5, $sp, 76
    addiu $6, $zero, 1
    call SYS_write
    move $4, $16
    ADD $5, $sp, 77
    addiu $6, $zero, 1
    call SYS_read
    check $2, 1
    lbu $8, 77($sp)
    check $8, 76
    move $4, $16
    call SYS_close
    move $4, $17
    call SYS_close
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    sb $23, 64($sp)
    call WRITE_NR
    addiu $4, $zero, 54
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
dot: .asciz "."