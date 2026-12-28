.set noreorder
.set noat
#if ABI_BITS == 64
#define PTR dla
#define ADD daddiu
.equ SYS_getppid, 5108
.equ SYS_mq_open, 5230
.equ SYS_mq_unlink, 5231
.equ SYS_mq_notify, 5234
.equ SYS_mq_getsetattr, 5235
.equ SYS_mq_timedsend, 5232
.equ SYS_mq_timedreceive, 5233
.equ SYS_close, 5003
.equ SYS_rt_sigprocmask, 5014
.equ SYS_rt_sigpending, 5125
.equ SYS_waitsig, 5126
.equ SYS_tkill, 5192
.equ SYS_getpid, 5038
.equ SYS_setgroups, 5114
.equ SYS_sethostname, 5165
.equ SYS_setdomainname, 5166
.equ SYS_acct, 5158
.equ SYS_reboot, 5164
.equ SYS_syslog, 5101
.equ SYS_vhangup, 5150
.equ SYS_unshare, 5262
.equ SYS_init_module, 5168
.equ SYS_finit_module, 5307
.equ SYS_delete_module, 5169
.equ SYS_kexec_load, 5270
.equ SYS_bpf, 5315
.equ SYS_personality, 5132
.equ SYS_tgkill, 5225
.equ SYS_mount, 5160
.equ SYS_umount2, 5161
.equ SYS_pivot_root, 5151
.equ SYS_swapon, 5162
.equ SYS_swapoff, 5163
.equ SYS_fsopen, 5430
.equ SYS_fspick, 5433
.equ SYS_fsconfig, 5431
.equ SYS_fsmount, 5432
.equ SYS_move_mount, 5429
.equ SYS_mount_setattr, 5442
.equ SYS_quotactl, 5172
.equ SYS_quotactl_fd, 5443
.equ SYS_rt_sigqueueinfo, 5127
.equ SYS_rt_tgsigqueueinfo, 5291
.equ SYS_sigaltstack, 5129
.equ SYS_set_robust_list, 5268
.equ SYS_get_robust_list, 5269
.equ SYS_process_vm_readv, 5304
.equ SYS_process_vm_writev, 5305
.equ SYS_pidfd_open, 5434
.equ SYS_pidfd_getfd, 5438
.equ SYS_pidfd_send_signal, 5424
.equ SYS_kill, 5060
.equ SYS_msgget, 5066
.equ SYS_msgsnd, 5067
.equ SYS_msgrcv, 5068
.equ SYS_msgctl, 5069
.equ SYS_shmget, 5028
.equ SYS_shmat, 5029
.equ SYS_shmdt, 5065
.equ SYS_shmctl, 5030
.equ SYS_semget, 5062
.equ SYS_semctl, 5064
.equ SYS_semop, 5063
.equ SYS_semtimedop, 5214
.equ SYS_getresuid, 5116
.equ SYS_getresgid, 5118
.equ SYS_getgroups, 5113
.equ SYS_sched_getscheduler, 5142
.equ SYS_sched_getparam, 5140
.equ SYS_sched_get_priority_min, 5144
.equ SYS_sched_get_priority_max, 5143
.equ SYS_sched_getaffinity, 5196
.equ SYS_getcpu, 5271
.equ SYS_getpriority, 5137
.equ SYS_sched_rr_get_interval, 5145
.equ SYS_sched_getattr, 5310
.equ SYS_sched_setparam, 5139
.equ SYS_sched_setscheduler, 5141
.equ SYS_getuid, 5100
.equ SYS_capget, 5123
.equ SYS_capset, 5124
.equ SYS_prctl, 5153
.equ SYS_setuid, 5103
.equ SYS_setgid, 5104
.equ SYS_setreuid, 5111
.equ SYS_setregid, 5112
.equ SYS_setresuid, 5115
.equ SYS_setresgid, 5117
.equ SYS_setfsuid, 5120
.equ SYS_setfsgid, 5121
.equ SYS_geteuid, 5105
.equ SYS_getgid, 5102
.equ SYS_getegid, 5106
.equ SYS_getpgid, 5119
.equ SYS_getpgrp, 5109
.equ SYS_getsid, 5122
.equ SYS_sched_yield, 5023
.equ SYS_umask, 5093
.equ SYS_getrandom, 5313
.equ SYS_getrlimit, 5095
.equ SYS_sched_setaffinity, 5195
.equ SYS_sched_setattr, 5309
.equ SYS_setpriority, 5138
.equ SYS_setrlimit, 5155
.equ SYS_prlimit64, 5297
.equ SYS_sysinfo, 5097
.equ SYS_times, 5098
.equ SYS_gettimeofday, 5094
.equ SYS_clock_getres, 5223
.equ SYS_nanosleep, 5034
.equ SYS_clock_nanosleep, 5224
.equ SYS_set_tid_address, 5212
#elif ABI_BITS == 32
#define PTR la
#define ADD daddiu
.equ SYS_getppid, 6108
.equ SYS_mq_open, 6234
.equ SYS_mq_unlink, 6235
.equ SYS_mq_notify, 6238
.equ SYS_mq_getsetattr, 6239
.equ SYS_mq_timedsend, 6236
.equ SYS_mq_timedreceive, 6237
.equ SYS_mq_timedsend_time64, 6418
.equ SYS_mq_timedreceive_time64, 6419
.equ SYS_close, 6003
.equ SYS_rt_sigprocmask, 6014
.equ SYS_rt_sigpending, 6125
.equ SYS_waitsig, 6126
.equ SYS_tkill, 6192
.equ SYS_waitsig64, 6421
.equ SYS_getpid, 6038
.equ SYS_setgroups, 6114
.equ SYS_sethostname, 6165
.equ SYS_setdomainname, 6166
.equ SYS_acct, 6158
.equ SYS_reboot, 6164
.equ SYS_syslog, 6101
.equ SYS_vhangup, 6150
.equ SYS_unshare, 6266
.equ SYS_init_module, 6168
.equ SYS_finit_module, 6312
.equ SYS_delete_module, 6169
.equ SYS_kexec_load, 6274
.equ SYS_bpf, 6319
.equ SYS_personality, 6132
.equ SYS_tgkill, 6229
.equ SYS_mount, 6160
.equ SYS_umount2, 6161
.equ SYS_pivot_root, 6151
.equ SYS_swapon, 6162
.equ SYS_swapoff, 6163
.equ SYS_fsopen, 6430
.equ SYS_fspick, 6433
.equ SYS_fsconfig, 6431
.equ SYS_fsmount, 6432
.equ SYS_move_mount, 6429
.equ SYS_mount_setattr, 6442
.equ SYS_quotactl, 6172
.equ SYS_quotactl_fd, 6443
.equ SYS_rt_sigqueueinfo, 6127
.equ SYS_rt_tgsigqueueinfo, 6295
.equ SYS_sigaltstack, 6129
.equ SYS_set_robust_list, 6272
.equ SYS_get_robust_list, 6273
.equ SYS_process_vm_readv, 6309
.equ SYS_process_vm_writev, 6310
.equ SYS_pidfd_open, 6434
.equ SYS_pidfd_getfd, 6438
.equ SYS_pidfd_send_signal, 6424
.equ SYS_kill, 6060
.equ SYS_msgget, 6066
.equ SYS_msgsnd, 6067
.equ SYS_msgrcv, 6068
.equ SYS_msgctl, 6069
.equ SYS_shmget, 6028
.equ SYS_shmat, 6029
.equ SYS_shmdt, 6065
.equ SYS_shmctl, 6030
.equ SYS_semget, 6062
.equ SYS_semctl, 6064
.equ SYS_semop, 6063
.equ SYS_semtimedop, 6215
.equ SYS_semtimedop_time64, 6420
.equ SYS_getresuid, 6116
.equ SYS_getresgid, 6118
.equ SYS_getgroups, 6113
.equ SYS_sched_getscheduler, 6142
.equ SYS_sched_getparam, 6140
.equ SYS_sched_get_priority_min, 6144
.equ SYS_sched_get_priority_max, 6143
.equ SYS_sched_getaffinity, 6196
.equ SYS_getcpu, 6275
.equ SYS_getpriority, 6137
.equ SYS_sched_rr_get_interval, 6145
.equ SYS_sched_rr_get_interval_time64, 6423
.equ SYS_sched_getattr, 6314
.equ SYS_sched_setparam, 6139
.equ SYS_sched_setscheduler, 6141
.equ SYS_getuid, 6100
.equ SYS_capget, 6123
.equ SYS_capset, 6124
.equ SYS_prctl, 6153
.equ SYS_setuid, 6103
.equ SYS_setgid, 6104
.equ SYS_setreuid, 6111
.equ SYS_setregid, 6112
.equ SYS_setresuid, 6115
.equ SYS_setresgid, 6117
.equ SYS_setfsuid, 6120
.equ SYS_setfsgid, 6121
.equ SYS_geteuid, 6105
.equ SYS_getgid, 6102
.equ SYS_getegid, 6106
.equ SYS_getpgid, 6119
.equ SYS_getpgrp, 6109
.equ SYS_getsid, 6122
.equ SYS_sched_yield, 6023
.equ SYS_umask, 6093
.equ SYS_getrandom, 6317
.equ SYS_getrlimit, 6095
.equ SYS_sched_setaffinity, 6195
.equ SYS_sched_setattr, 6313
.equ SYS_setpriority, 6138
.equ SYS_setrlimit, 6155
.equ SYS_prlimit64, 6302
.equ SYS_sysinfo, 6097
.equ SYS_times, 6098
.equ SYS_gettimeofday, 6094
.equ SYS_clock_getres, 6227
.equ SYS_nanosleep, 6034
.equ SYS_clock_nanosleep, 6228
.equ SYS_set_tid_address, 6213
.equ SYS_clock_getres_time64, 6406
.equ SYS_clock_nanosleep_time64, 6407
#else
#define PTR la
#define ADD addiu
#define WRITE_NR 4004
.equ SYS_getppid, 4064
.equ SYS_mq_open, 4271
.equ SYS_mq_unlink, 4272
.equ SYS_mq_notify, 4275
.equ SYS_mq_getsetattr, 4276
.equ SYS_mq_timedsend, 4273
.equ SYS_mq_timedreceive, 4274
.equ SYS_mq_timedsend_time64, 4418
.equ SYS_mq_timedreceive_time64, 4419
.equ SYS_close, 4006
.equ SYS_rt_sigprocmask, 4195
.equ SYS_rt_sigpending, 4196
.equ SYS_waitsig, 4197
.equ SYS_tkill, 4236
.equ SYS_waitsig64, 4421
.equ SYS_getpid, 4020
.equ SYS_setgroups, 4081
.equ SYS_sethostname, 4074
.equ SYS_setdomainname, 4121
.equ SYS_acct, 4051
.equ SYS_reboot, 4088
.equ SYS_syslog, 4103
.equ SYS_vhangup, 4111
.equ SYS_unshare, 4303
.equ SYS_init_module, 4128
.equ SYS_finit_module, 4348
.equ SYS_delete_module, 4129
.equ SYS_kexec_load, 4311
.equ SYS_bpf, 4355
.equ SYS_personality, 4136
.equ SYS_tgkill, 4266
.equ SYS_mount, 4021
.equ SYS_umount, 4022
.equ SYS_umount2, 4052
.equ SYS_pivot_root, 4216
.equ SYS_swapon, 4087
.equ SYS_swapoff, 4115
.equ SYS_fsopen, 4430
.equ SYS_fspick, 4433
.equ SYS_fsconfig, 4431
.equ SYS_fsmount, 4432
.equ SYS_move_mount, 4429
.equ SYS_mount_setattr, 4442
.equ SYS_quotactl, 4131
.equ SYS_quotactl_fd, 4443
.equ SYS_rt_sigqueueinfo, 4198
.equ SYS_rt_tgsigqueueinfo, 4332
.equ SYS_sigaltstack, 4206
.equ SYS_set_robust_list, 4309
.equ SYS_get_robust_list, 4310
.equ SYS_process_vm_readv, 4345
.equ SYS_process_vm_writev, 4346
.equ SYS_pidfd_open, 4434
.equ SYS_pidfd_getfd, 4438
.equ SYS_pidfd_send_signal, 4424
.equ SYS_kill, 4037
.equ SYS_msgget, 4399
.equ SYS_msgsnd, 4400
.equ SYS_msgrcv, 4401
.equ SYS_msgctl, 4402
.equ SYS_shmget, 4395
.equ SYS_shmat, 4397
.equ SYS_shmdt, 4398
.equ SYS_shmctl, 4396
.equ SYS_semget, 4393
.equ SYS_semctl, 4394
.equ SYS_semtimedop_time64, 4420
.equ SYS_getresuid, 4186
.equ SYS_getresgid, 4191
.equ SYS_getgroups, 4080
.equ SYS_sched_getscheduler, 4161
.equ SYS_sched_getparam, 4159
.equ SYS_sched_get_priority_min, 4164
.equ SYS_sched_get_priority_max, 4163
.equ SYS_sched_getaffinity, 4240
.equ SYS_getcpu, 4312
.equ SYS_getpriority, 4096
.equ SYS_sched_rr_get_interval, 4165
.equ SYS_sched_rr_get_interval_time64, 4423
.equ SYS_sched_getattr, 4350
.equ SYS_sched_setparam, 4158
.equ SYS_sched_setscheduler, 4160
.equ SYS_getuid, 4024
.equ SYS_capget, 4204
.equ SYS_capset, 4205
.equ SYS_prctl, 4192
.equ SYS_setuid, 4023
.equ SYS_setgid, 4046
.equ SYS_setreuid, 4070
.equ SYS_setregid, 4071
.equ SYS_setresuid, 4185
.equ SYS_setresgid, 4190
.equ SYS_setfsuid, 4138
.equ SYS_setfsgid, 4139
.equ SYS_geteuid, 4049
.equ SYS_getgid, 4047
.equ SYS_getegid, 4050
.equ SYS_getpgid, 4132
.equ SYS_getpgrp, 4065
.equ SYS_getsid, 4151
.equ SYS_sched_yield, 4162
.equ SYS_umask, 4060
.equ SYS_getrandom, 4353
.equ SYS_getrlimit, 4076
.equ SYS_sched_setaffinity, 4239
.equ SYS_sched_setattr, 4349
.equ SYS_setpriority, 4097
.equ SYS_setrlimit, 4075
.equ SYS_prlimit64, 4338
.equ SYS_sysinfo, 4116
.equ SYS_times, 4043
.equ SYS_gettimeofday, 4078
.equ SYS_clock_getres, 4264
.equ SYS_nanosleep, 4166
.equ SYS_clock_nanosleep, 4265
.equ SYS_set_tid_address, 4252
.equ SYS_clock_getres_time64, 4406
.equ SYS_clock_nanosleep_time64, 4407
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
    call SYS_getpid
    move $16, $2
    move $4, $16
    move $5, $zero
    call SYS_pidfd_open
    move $17, $2
    move $4, $17
    move $5, $zero
    move $6, $zero
    move $7, $zero
    call SYS_pidfd_send_signal
    check $2, 0
    move $4, $17
    addiu $5, $zero, 1
    move $6, $zero
    call SYS_pidfd_getfd
    move $4, $2
    call SYS_close
    move $4, $17
    call SYS_close
    .macro vm_pair nr, src, dst
    ADD $8, $sp, \src
    ADD $9, $sp, \dst
    addiu $10, $zero, 4
#if ABI_BITS == 64
    sd $8, 80($sp)
    sd $10, 88($sp)
    sd $9, 96($sp)
    sd $10, 104($sp)
#else
    sw $8, 80($sp)
    sw $10, 84($sp)
    sw $9, 96($sp)
    sw $10, 100($sp)
#endif
    move $4, $16
    ADD $5, $sp, 80
    addiu $6, $zero, 1
    ADD $7, $sp, 96
    addiu $8, $zero, 1
    move $9, $zero
    sw $8, 16($sp)
    sw $zero, 20($sp)
    addiu $2, $zero, \nr
    syscall
    bne $7, $zero, vm_unavailable
    nop
    check $2, 4
    .endm
    move $22, $zero
    .macro mount_error nr, expected
    addiu $2, $zero, \nr
    syscall
    check $7, 1
    .if (\nr == SYS_quotactl) || (\nr == SYS_quotactl_fd)
    addiu $8, $zero, 89
    bne $2, $8, 1f
    nop
    addiu $22, $zero, 1
    b 2f
    nop
1:
    .endif
    check $2, \expected
2:
    .endm
    addiu $4, $zero, 0
    PTR $5, mount_dir
    addiu $6, $zero, 0
    addiu $7, $zero, 0
    addiu $8, $zero, 0
    sw $8, 16($sp)
    mount_error SYS_mount, 1
#if !ABI_BITS
    PTR $4, mount_dir
    mount_error SYS_umount, 1
#endif
    PTR $4, mount_dir
    addiu $5, $zero, 16
    mount_error SYS_umount2, 22
    PTR $4, mount_dir
    PTR $5, mount_dir
    mount_error SYS_pivot_root, 1
    PTR $4, mount_dir
    addiu $5, $zero, 0
    mount_error SYS_swapon, 1
    PTR $4, mount_dir
    mount_error SYS_swapoff, 1
    PTR $4, mount_dir
    addiu $5, $zero, 0
    mount_error SYS_fsopen, 1
    addiu $4, $zero, -100
    PTR $5, mount_dir
    addiu $6, $zero, 0
    mount_error SYS_fspick, 1
    addiu $4, $zero, -1
    addiu $5, $zero, 0
    PTR $6, mount_dir
    addiu $7, $zero, 0
    addiu $8, $zero, 0
    sw $8, 16($sp)
    mount_error SYS_fsconfig, 22
    addiu $4, $zero, -1
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    mount_error SYS_fsmount, 1
    addiu $4, $zero, -100
    PTR $5, mount_dir
    addiu $6, $zero, -100
    PTR $7, mount_dir
    addiu $8, $zero, 0
    sw $8, 16($sp)
    mount_error SYS_move_mount, 1
    addiu $4, $zero, -100
    PTR $5, mount_dir
    addiu $6, $zero, 0
    addiu $7, $zero, 0
    addiu $8, $zero, 0
    sw $8, 16($sp)
    mount_error SYS_mount_setattr, 22
    addiu $4, $zero, 255
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    addiu $7, $zero, 0
    mount_error SYS_quotactl, 22
    addiu $4, $zero, -1
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    addiu $7, $zero, 0
    mount_error SYS_quotactl_fd, 9
    addiu $8, $zero, 124
    sw $8, 116($sp)
    sw $zero, 120($sp)
    sw $zero, 124($sp)
    vm_pair SYS_process_vm_writev, 116, 120
    lw $8, 120($sp)
    check $8, 124
    vm_pair SYS_process_vm_readv, 124, 120
    lw $8, 124($sp)
    check $8, 124
    b vm_done
    nop
vm_unavailable:
    check $2, 89
    addiu $22, $zero, 1
vm_done:
#if ABI_BITS == 64
#define ROBUST_BYTES 24
#define LOAD_HEAD ld
#define SAVE_HEAD sd
#else
#define ROBUST_BYTES 12
#define LOAD_HEAD lw
#define SAVE_HEAD sw
#endif
    ADD $4, $sp, 256
    SAVE_HEAD $4, 256($sp)
#if ABI_BITS == 64
    sd $zero, 264($sp)
    sd $zero, 272($sp)
#else
    sw $zero, 260($sp)
    sw $zero, 264($sp)
#endif
    addiu $5, $zero, ROBUST_BYTES
    addiu $2, $zero, SYS_set_robust_list
    syscall
    beqz $7, robust_read
    nop
    check $2, 89
    addiu $22, $zero, 1
    b robust_done
    nop
robust_read:
    move $4, $zero
    ADD $5, $sp, 288
    ADD $6, $sp, 296
    call SYS_get_robust_list
    LOAD_HEAD $8, 288($sp)
    ADD $9, $sp, 256
    bne $8, $9, fail
    LOAD_HEAD $8, 296($sp)
    check $8, ROBUST_BYTES
    move $4, $zero
    addiu $5, $zero, ROBUST_BYTES
    call SYS_set_robust_list
robust_done:
#if ABI_BITS == 64
#define SIZE_OFFSET 8
#define FLAGS_OFFSET 16
#define STACK_BYTES 24
#else
#define SIZE_OFFSET 4
#define FLAGS_OFFSET 8
#define STACK_BYTES 12
#endif
    .macro stack_op
    ADD $5, $sp, 384
    addiu $8, $zero, 77
    sw $8, 384 + STACK_BYTES($sp)
    call SYS_sigaltstack
    check $2, 0
    lw $8, 384 + STACK_BYTES($sp)
    check $8, 77
    lw $8, 384 + FLAGS_OFFSET($sp)
    .endm
    PTR $9, alt_memory
    SAVE_HEAD $9, 320($sp)
    addiu $8, $zero, 8192
    SAVE_HEAD $8, 320 + SIZE_OFFSET($sp)
    sw $zero, 320 + FLAGS_OFFSET($sp)
    ADD $4, $sp, 320
    stack_op
    check $8, 2
    move $4, $zero
    stack_op
    check $8, 0
    LOAD_HEAD $8, 384($sp)
    PTR $9, alt_memory
    bne $8, $9, fail
    LOAD_HEAD $8, 384 + SIZE_OFFSET($sp)
    check $8, 8192
    addiu $8, $zero, 2
    sw $8, 320 + FLAGS_OFFSET($sp)
    ADD $4, $sp, 320
    stack_op
    check $8, 0
    move $4, $zero
    stack_op
    check $8, 2
    move $2, $16
    PTR $16, queue_name
    move $8, $2
    ADD $9, $16, 6
    addiu $10, $zero, 8
queue_digit:
    andi $11, $8, 15
    addiu $11, $11, 65
    sb $11, 0($9)
    srl $8, $8, 4
    addiu $10, $10, -1
    bne $10, $zero, queue_digit
    ADD $9, $9, 1
    move $4, $16
    ori $5, $zero, 0x502
    addiu $6, $zero, 384
    PTR $7, queue_attr
    call SYS_mq_open
    move $17, $2
    move $4, $16
    call SYS_mq_unlink
    move $4, $17
    move $5, $zero
    ADD $6, $sp, 1792
    call SYS_mq_getsetattr
#if ABI_BITS == 64
    ld $8, 1800($sp)
    ld $9, 1808($sp)
#else
    lw $8, 1796($sp)
    lw $9, 1800($sp)
#endif
    check $8, 2
    check $9, 16
    .macro queue_pair send, recv
    move $4, $17
    PTR $5, task_name
    addiu $6, $zero, 4
    addiu $7, $zero, 9
    PTR $8, queue_timeout
    sw $8, 16($sp)
    call \send
    check $2, 0
    move $4, $17
    PTR $5, queue_buffer
    sw $zero, 0($5)
    ori $6, $zero, 16
    ADD $7, $sp, 1872
    sw $zero, 1872($sp)
    PTR $8, queue_timeout
    sw $8, 16($sp)
    call \recv
    check $2, 4
    lw $8, 1872($sp)
    check $8, 9
    PTR $8, queue_buffer
    lbu $8, 3($8)
    check $8, 115
    .endm
    queue_pair SYS_mq_timedsend, SYS_mq_timedreceive
#if ABI_BITS != 64
    queue_pair SYS_mq_timedsend_time64, SYS_mq_timedreceive_time64
#endif
    move $4, $17
    move $5, $zero
    addiu $2, $zero, SYS_mq_notify
    syscall
    move $23, $7
    beqz $7, mq_set
    nop
    check $2, 89
mq_set:
    move $4, $17
    PTR $5, queue_nb
    ADD $6, $sp, 1792
    addiu $2, $zero, SYS_mq_getsetattr
    syscall
    beqz $7, mq_reset
    nop
    check $23, 1
    check $2, 22
    b mq_done
    nop
mq_reset:
    check $2, 0
    move $4, $17
    PTR $5, queue_attr
    ADD $6, $sp, 1792
    call SYS_mq_getsetattr
#if ABI_BITS == 64
    ld $8, 1792($sp)
#else
    lw $8, 1792($sp)
#endif
    check $8, 128
mq_done:
    move $4, $17
    call SYS_close
    move $4, $zero
    addiu $5, $zero, 384
    call SYS_msgget
    move $16, $2
    addiu $8, $zero, 7
#if ABI_BITS == 64
    sd $8, 1792($sp)
    sb $8, 1800($sp)
#else
    sw $8, 1792($sp)
    sb $8, 1796($sp)
#endif
    move $4, $16
    ADD $5, $sp, 1792
    addiu $6, $zero, 1
    addiu $7, $zero, 2048
    addiu $2, $zero, SYS_msgsnd
    syscall
    move $17, $7
    move $4, $16
    ADD $5, $sp, 1816
    addiu $6, $zero, 1
    addiu $7, $zero, 7
    addiu $8, $zero, 2048
    sw $8, 16($sp)
    addiu $2, $zero, SYS_msgrcv
    syscall
    move $18, $2
    move $19, $7
    move $4, $16
    move $5, $zero
    move $6, $zero
    call SYS_msgctl
    check $17, 0
    check $18, 1
    check $19, 0
#if ABI_BITS == 64
    ld $8, 1816($sp)
    lbu $9, 1824($sp)
#else
    lw $8, 1816($sp)
    lbu $9, 1820($sp)
#endif
    check $8, 7
    check $9, 7
    move $4, $zero
    addiu $5, $zero, 4096
    addiu $6, $zero, 384
    call SYS_shmget
    move $16, $2
    move $4, $16
    move $5, $zero
    move $6, $zero
    addiu $2, $zero, SYS_shmat
    syscall
    move $17, $2
    move $18, $7
    move $4, $16
    move $5, $zero
    move $6, $zero
    call SYS_shmctl
    check $18, 0
    addiu $8, $zero, 42
    sb $8, 0($17)
    lbu $9, 0($17)
    check $9, 42
    move $4, $17
    call SYS_shmdt
    move $4, $zero
    addiu $5, $zero, 1
    addiu $6, $zero, 384
    call SYS_semget
    move $16, $2
    move $17, $zero
    .macro sem_wait nr
    move $4, $16
    PTR $5, sem_probe
    addiu $6, $zero, 1
    PTR $7, sem_timeout
    addiu $2, $zero, \nr
    syscall
    or $17, $17, $7
    .endm
#if ABI_BITS
    sem_wait SYS_semop
    sem_wait SYS_semtimedop
#endif
#if ABI_BITS != 64
    sem_wait SYS_semtimedop_time64
#endif
    move $4, $16
    move $5, $zero
    move $6, $zero
    move $7, $zero
    call SYS_semctl
    check $17, 0
    call SYS_getppid
    lui $8, 0x2008
    ori $8, $8, 0x0522
    sw $8, 1840($sp)
    sw $zero, 1844($sp)
    addiu $8, $zero, -1
    sw $8, 1872($sp)
    ADD $4, $sp, 1840
    ADD $5, $sp, 1848
    call SYS_capget
    check $2, 0
    lw $8, 1872($sp)
    check $8, -1
    ADD $4, $sp, 1840
    ADD $5, $sp, 1848
    call SYS_capset
    check $2, 0
    lw $8, 1848($sp)
    check $8, 0
    lw $8, 1860($sp)
    check $8, 0
    .macro refused nr, error, absent=0
    addiu $2, $zero, \nr
    syscall
    check $7, 1
    .if \absent
    addiu $8, $zero, 89
    bne $2, $8, 1f
    nop
    addiu $22, $zero, 1
    b 2f
    nop
1:
    .endif
    check $2, \error
2:
    .endm
    addiu $4, $zero, 0
    addiu $5, $zero, 0
    refused SYS_setgroups, 1
    PTR $4, mount_dir
    addiu $5, $zero, 65
    refused SYS_sethostname, 1
    PTR $4, mount_dir
    addiu $5, $zero, 65
    refused SYS_setdomainname, 1
    PTR $4, mount_dir
    refused SYS_acct, 1
    addiu $4, $zero, 0
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    addiu $7, $zero, 0
    refused SYS_reboot, 1
    addiu $4, $zero, 1
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    refused SYS_syslog, 1
    refused SYS_vhangup, 1
    addiu $4, $zero, 1
    refused SYS_unshare, 22
    addiu $4, $zero, 0
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    refused SYS_init_module, 1, 1
    addiu $4, $zero, -1
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    refused SYS_finit_module, 1, 1
    PTR $4, mount_dir
    addiu $5, $zero, 0
    refused SYS_delete_module, 1, 1
    addiu $4, $zero, 0
    addiu $5, $zero, 0
    addiu $6, $zero, 0
    addiu $7, $zero, 0
    refused SYS_kexec_load, 1, 1
    addiu $4, $zero, -1
    addiu $5, $zero, 0
    addiu $6, $zero, 8192
    refused SYS_bpf, 7, 1
    addiu $4, $zero, -1
    call SYS_personality
    move $17, $2
    addiu $4, $zero, -1
    call SYS_personality
    bne $17, $2, fail
    nop
    addiu $4, $zero, 15
    PTR $5, task_name
    move $6, $zero
    move $7, $zero
    move $8, $zero
    sw $zero, 16($sp)
    call SYS_prctl
    check $2, 0
    addiu $4, $zero, 16
    ADD $5, $sp, 1880
    move $6, $zero
    move $7, $zero
    move $8, $zero
    call SYS_prctl
    check $2, 0
    lbu $8, 1880($sp)
    check $8, 109
    lbu $8, 1883($sp)
    check $8, 115
    lbu $8, 1884($sp)
    check $8, 0
    .macro ids nr
    ADD $4, $sp, 512
    ADD $5, $sp, 516
    ADD $6, $sp, 520
    addiu $8, $zero, -1
    sw $8, 512($sp)
    sw $8, 516($sp)
    sw $8, 520($sp)
    call \nr
    lw $8, 512($sp)
    bne $8, $16, fail
    lw $8, 516($sp)
    bne $8, $16, fail
    lw $8, 520($sp)
    bne $8, $16, fail
    nop
    .endm
    .macro same_id one, pair, triple, fs
    move $4, $16
    call \one
    check $2, 0
    addiu $4, $zero, -1
    move $5, $16
    call \pair
    check $2, 0
    move $4, $16
    addiu $5, $zero, -1
    move $6, $16
    call \triple
    check $2, 0
    addiu $4, $zero, -1
    call \fs
    bne $2, $16, fail
    nop
    .endm
    call SYS_getuid
    move $16, $2
    same_id SYS_setuid, SYS_setreuid, SYS_setresuid, SYS_setfsuid
    ids SYS_getresuid
    call SYS_geteuid
    bne $16, $2, fail
    nop
    call SYS_getgid
    move $16, $2
    same_id SYS_setgid, SYS_setregid, SYS_setresgid, SYS_setfsgid
    ids SYS_getresgid
    call SYS_getegid
    bne $16, $2, fail
    nop
    addiu $4, $zero, 0
    call SYS_getpgid
    move $16, $2
    call SYS_getpgrp
    bne $16, $2, fail
    nop
    addiu $4, $zero, 0
    call SYS_getsid
    call SYS_sched_yield
    move $4, $zero
    move $5, $zero
    call SYS_getgroups
    bltz $2, fail
    nop
    move $4, $zero
    move $5, $zero
    call SYS_getpriority
    blez $2, fail
    nop
    addiu $4, $zero, 1
    call SYS_sched_get_priority_min
    check $2, 1
    addiu $4, $zero, 1
    call SYS_sched_get_priority_max
    check $2, 99
    move $4, $zero
    call SYS_sched_getscheduler
    move $17, $2
    move $4, $zero
    ADD $5, $sp, 528
    addiu $8, $zero, -1
    sw $8, 528($sp)
    call SYS_sched_getparam
    lw $8, 528($sp)
    check $8, 0
    move $4, $zero
    ADD $5, $sp, 528
    call SYS_sched_setparam
    move $4, $zero
    move $5, $17
    ADD $6, $sp, 528
    call SYS_sched_setscheduler
    move $4, $zero
    addiu $5, $zero, 1024
    ADD $6, $sp, 768
    call SYS_sched_getaffinity
    blez $2, fail
    nop
    move $4, $zero
    move $5, $2
    ADD $6, $sp, 768
    call SYS_sched_setaffinity
    check $2, 0
    ADD $4, $sp, 536
    ADD $5, $sp, 540
    move $6, $zero
    addiu $8, $zero, -1
    sw $8, 536($sp)
    sw $8, 540($sp)
    call SYS_getcpu
    lw $8, 536($sp)
    bltz $8, fail
    lw $8, 540($sp)
    bltz $8, fail
    nop
    move $4, $zero
    ADD $5, $sp, 560
    addiu $6, $zero, 56
    move $7, $zero
    call SYS_sched_getattr
    lw $8, 564($sp)
    bne $8, $17, fail
    nop
    move $4, $zero
    ADD $5, $sp, 560
    move $6, $zero
    call SYS_sched_setattr
    check $2, 0
    move $4, $zero
    move $5, $zero
    lw $6, 576($sp)
    call SYS_setpriority
    check $2, 0
    .macro interval nr, len
    move $4, $zero
    ADD $5, $sp, 640
    addiu $8, $zero, -1
    sw $8, 640($sp)
    sw $8, 640 + \len - 4($sp)
    sw $8, 640 + \len($sp)
    call \nr
    lw $8, 640($sp)
    check $8, 0
    lw $8, 640 + \len - 4($sp)
    bltz $8, fail
    lw $8, 640 + \len($sp)
    check $8, -1
    .endm
#if ABI_BITS == 64
    interval SYS_sched_rr_get_interval, 16
#else
    interval SYS_sched_rr_get_interval, 8
    interval SYS_sched_rr_get_interval_time64, 16
#endif
    addiu $4, $zero, 18
    call SYS_umask
    addiu $4, $zero, 63
    call SYS_umask
    check $2, 18
    ADD $4, $sp, 128
    addiu $5, $zero, 8
    addiu $6, $zero, 0
    call SYS_getrandom
    check $2, 8
    addiu $4, $zero, 5
    ADD $5, $sp, 128
    call SYS_getrlimit
    addiu $4, $zero, 5
    ADD $5, $sp, 128
    call SYS_setrlimit
    check $2, 0
    addiu $4, $zero, 0
    addiu $5, $zero, 5
    addiu $6, $zero, 0
    ADD $7, $sp, 160
    call SYS_prlimit64
#if ABI_BITS == 64
    ld $8, 128($sp)
    ld $9, 160($sp)
#elif defined(__MIPSEB__)
    lw $8, 128($sp)
    lw $9, 164($sp)
#else
    lw $8, 128($sp)
    lw $9, 160($sp)
#endif
    beq $8, $zero, fail
    nop
    bne $8, $9, fail
    nop
    addiu $8, $zero, -1
    sw $8, 192($sp)
    sw $8, 196($sp)
    sw $8, 352($sp)
    sw $8, 356($sp)
    sw $8, 384($sp)
    sw $8, 388($sp)
    sw $8, 392($sp)
    sw $8, 396($sp)
    ADD $4, $sp, 192
    call SYS_sysinfo
#if ABI_BITS == 64
    ld $8, 192($sp)
#else
    lw $8, 192($sp)
#endif
    slt $9, $8, $zero
    check $9, 0
    ADD $4, $sp, 352
    call SYS_times
#if ABI_BITS == 64
    ld $8, 352($sp)
#else
    lw $8, 352($sp)
#endif
    slt $9, $8, $zero
    check $9, 0
    ADD $4, $sp, 384
    addiu $5, $zero, 0
    call SYS_gettimeofday
#if ABI_BITS == 64
    ld $8, 384($sp)
    ld $9, 392($sp)
#else
    lw $8, 384($sp)
    lw $9, 388($sp)
#endif
    slt $8, $zero, $8
    check $8, 1
    lui $8, 15
    ori $8, $8, 0x4240
    sltu $9, $9, $8
    check $9, 1
    .macro poison
    addiu $8, $zero, -1
    sw $8, 408($sp)
    sw $8, 412($sp)
    sw $8, 416($sp)
    sw $8, 420($sp)
    .endm
    poison
    addiu $4, $zero, 1
    ADD $5, $sp, 408
    call SYS_clock_getres
#if ABI_BITS == 64
    ld $8, 408($sp)
    ld $9, 416($sp)
#else
    lw $8, 408($sp)
    lw $9, 412($sp)
#endif
    check $8, 0
    slt $9, $zero, $9
    check $9, 1
    sw $zero, 440($sp)
    sw $zero, 444($sp)
    sw $zero, 448($sp)
    sw $zero, 452($sp)
    ADD $4, $sp, 440
    addiu $5, $zero, 0
    call SYS_nanosleep
    addiu $4, $zero, 1
    addiu $5, $zero, 0
    ADD $6, $sp, 440
    addiu $7, $zero, 0
    call SYS_clock_nanosleep
    addiu $4, $zero, 0
    call SYS_set_tid_address
    .macro change_mask how
    addiu $4, $zero, \how
    PTR $5, user_mask
    ADD $6, $sp, 1920
    addiu $7, $zero, 16
    call SYS_rt_sigprocmask
    check $2, 0
    .endm
    .macro check_mask bits
#if ABI_BITS == 64
    ld $8, 1920($sp)
    ld $9, 1928($sp)
#else
    lw $8, 1920($sp)
    lw $9, 1924($sp)
    lw $10, 1928($sp)
    check $10, 0
    lw $10, 1932($sp)
    check $10, 0
#endif
    ori $10, $zero, \bits
    bne $8, $10, fail
    nop
    check $9, 0
    lw $8, 1936($sp)
    check $8, 55
    .endm
    addiu $8, $zero, 55
    sw $8, 1936($sp)
    change_mask 1
    check_mask 0
    change_mask 2
    check_mask 0x8000
    change_mask 3
    check_mask 0
    call SYS_getpid
    move $16, $2
    move $4, $2
    addiu $5, $zero, 16
    call SYS_kill
    ADD $4, $sp, 1920
    addiu $5, $zero, 16
    call SYS_rt_sigpending
    check_mask 0x8000
    .macro wait_user nr, code, signo=16, mask=user_mask
    PTR $4, \mask
    ADD $5, $sp, 1200
    PTR $6, sem_timeout
    addiu $7, $zero, 16
    addiu $8, $zero, 123
    sw $8, 1328($sp)
    call \nr
    check $2, \signo
    lw $8, 1200($sp)
    check $8, \signo
    lw $8, 1204($sp)
    check $8, \code
    lw $8, 1208($sp)
    check $8, 0
#if ABI_BITS == 64
    lw $8, 1216($sp)
#else
    lw $8, 1212($sp)
#endif
    bne $8, $16, fail
    lw $8, 1328($sp)
    check $8, 123
    .endm
    wait_user SYS_waitsig, 0
    move $4, $16
    addiu $5, $zero, 16
    call SYS_tkill
#if ABI_BITS == 64
    wait_user SYS_waitsig, -6
#else
    wait_user SYS_waitsig64, -6
#endif
    .macro queued thread
    addiu $8, $zero, -1
    sw $8, 1204($sp)
    addiu $8, $zero, 121
#if ABI_BITS == 64
    sd $8, 1224($sp)
#else
    sw $8, 1220($sp)
#endif
    move $4, $16
    .if \thread
    move $5, $16
    addiu $6, $zero, 16
    ADD $7, $sp, 1200
    call SYS_rt_tgsigqueueinfo
    .else
    addiu $5, $zero, 16
    ADD $6, $sp, 1200
    call SYS_rt_sigqueueinfo
    .endif
    wait_user SYS_waitsig, -1
#if ABI_BITS == 64
    ld $8, 1224($sp)
#else
    lw $8, 1220($sp)
#endif
    check $8, 121
    .endm
    queued 0
    queued 1
    addiu $4, $zero, 1
    PTR $5, user2_mask
    move $6, $zero
    addiu $7, $zero, 16
    call SYS_rt_sigprocmask
    move $4, $16
    addiu $5, $zero, 17
    call SYS_kill
    wait_user SYS_waitsig, 0, 17, user2_mask
    move $4, $16
    move $5, $16
    addiu $6, $zero, 17
    call SYS_tgkill
    wait_user SYS_waitsig, -6, 17, user2_mask
    move $4, $16
    addiu $5, $zero, 17
    call SYS_tkill
    wait_user SYS_waitsig, -6, 17, user2_mask
    move $4, $16
    move $5, $zero
    call SYS_pidfd_open
    move $18, $2
    move $4, $18
    addiu $5, $zero, 17
    move $6, $zero
    move $7, $zero
    call SYS_pidfd_send_signal
    wait_user SYS_waitsig, 0, 17, user2_mask
    move $4, $18
    call SYS_close
    addiu $4, $zero, 2
    PTR $5, user2_mask
    move $6, $zero
    addiu $7, $zero, 16
    call SYS_rt_sigprocmask
    ADD $4, $sp, 1920
    addiu $5, $zero, 16
    call SYS_rt_sigpending
    check_mask 0
    PTR $4, user_mask
    move $5, $zero
    PTR $6, sem_timeout
    addiu $7, $zero, 16
    addiu $2, $zero, SYS_waitsig
    syscall
    check $7, 1
    check $2, 11
#if ABI_BITS != 64
    addiu $4, $zero, 1
    ADD $5, $sp, 408
    poison
    call SYS_clock_getres_time64
    lw $8, 408($sp)
    check $8, 0
    lw $8, 412($sp)
    check $8, 0
#ifdef __MIPSEB__
    lw $8, 416($sp)
    lw $9, 420($sp)
#else
    lw $8, 420($sp)
    lw $9, 416($sp)
#endif
    check $8, 0
    slt $9, $zero, $9
    check $9, 1
    addiu $4, $zero, 1
    addiu $5, $zero, 0
    ADD $6, $sp, 440
    addiu $7, $zero, 0
    call SYS_clock_nanosleep_time64
#endif
    addiu $4, $zero, 1
    ADD $5, $sp, 64
    addiu $6, $zero, 1
    addiu $8, $zero, 89
    or $23, $23, $22
    sll $23, $23, 3
    subu $8, $8, $23
    sb $8, 64($sp)
    call WRITE_NR
    addiu $4, $zero, 55
    call EXIT_NR
fail:
    addiu $4, $zero, 99
    addiu $2, $zero, EXIT_NR
    syscall
.size _start, .-_start
.section .rodata
mount_dir: .asciz "."
task_name: .asciz "mips"
.balign 8
sem_timeout: .dword 0, 0
sem_probe: .short 0, 0, 2048
.balign 8
user2_mask:
#if ABI_BITS == 64
    .dword 65536, 0
#else
    .word 65536, 0, 0, 0
#endif
user_mask:
#if ABI_BITS == 64
    .dword 0x8000, 0
#else
    .word 0x8000, 0, 0, 0
#endif.balign 8
queue_nb:
#if ABI_BITS == 64
    .dword 128, 0, 0, 0, 0, 0, 0, 0
#else
    .word 128, 0, 0, 0, 0, 0, 0, 0
#endif
queue_attr:
#if ABI_BITS == 64
    .dword 0, 2, 16, 0, 0, 0, 0, 0
#else
    .word 0, 2, 16, 0, 0, 0, 0, 0
#endif
.data
.balign 8
queue_timeout: .dword 0, 0
    .ascii "/"
queue_name: .asciz "rl-mq-XXXXXXXX"
.bss
.balign 8
queue_buffer: .space 16
.balign 16
alt_memory: .space 8192
