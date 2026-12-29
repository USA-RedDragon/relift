.text
.macro expect value, step
    mov $\step,%edi
    cmp $\value,%eax
    jne finish
.endm
.macro zero slot, target, step
    lea \slot(%rip),%rdi
    call *\target\()_call(%rip)
    expect 0,\step
.endm
start:
    and $-16,%rsp
    mov (%rdi),%r15
    cmp $1,%r15d
    je pthread_case
    cmp $2,%r15d
    je event_case
    cmp $3,%r15d
    je sema_case
    mov $1,%edi
    lea name(%rip),%rsi
    mov $4,%edx
    call *write_call(%rip)
    expect 4,91
    cmp $4,%r15d
    je cond_stop
    cmp $5,%r15d
    je event_stop
    cmp $6,%r15d
    je sema_stop
    mov $92,%edi
    jmp finish
pthread_case:
    lea attr(%rip),%rdi
    call *attr_init_call(%rip)
    expect 0,40
    lea attr(%rip),%rdi
    mov $2,%esi
    call *attr_type_call(%rip)
    expect 0,41
    lea mutex(%rip),%rdi
    lea attr(%rip),%rsi
    lea name(%rip),%rdx
    call *mutex_init_call(%rip)
    expect 0,42
    lea attr(%rip),%rdi
    call *attr_destroy_call(%rip)
    expect 0,43
    lea mutex(%rip),%rdi
    call *lock_call(%rip)
    expect 0,44
    lea mutex(%rip),%rdi
    call *lock_call(%rip)
    expect 0,45
    lea mutex(%rip),%rdi
    call *mutex_destroy_call(%rip)
    expect 0x80020010,46
    lea mutex(%rip),%rdi
    call *unlock_call(%rip)
    expect 0,47
    lea cond(%rip),%rdi
    xor %esi,%esi
    lea name(%rip),%rdx
    call *cond_init_call(%rip)
    expect 0,48
    lea tid(%rip),%rdi
    xor %esi,%esi
    lea worker(%rip),%rdx
    xor %ecx,%ecx
    lea name(%rip),%r8
    call *thread_create_call(%rip)
    expect 0,49
    lea cond(%rip),%rdi
    lea mutex(%rip),%rsi
    mov $1000000,%edx
    call *cond_wait_call(%rip)
    expect 0,50
    mov $51,%edi
    cmpl $73,ready(%rip)
    jne finish
    lea mutex(%rip),%rdi
    call *unlock_call(%rip)
    expect 0,52
    mov tid(%rip),%rdi
    lea joined(%rip),%rsi
    call *thread_join_call(%rip)
    expect 0,53
    mov $54,%edi
    cmpq $29,joined(%rip)
    jne finish
    zero cond,cond_destroy,55
    zero mutex,mutex_destroy,56
    jmp success
worker:
    sub $8,%rsp
    lea mutex(%rip),%rdi
    call *lock_call(%rip)
    test %eax,%eax
    jne worker_end
    movl $73,ready(%rip)
    lea cond(%rip),%rdi
    call *cond_signal_call(%rip)
    test %eax,%eax
    jne worker_end
    lea mutex(%rip),%rdi
    call *unlock_call(%rip)
    test %eax,%eax
    jne worker_end
    mov $29,%eax
worker_end:
    add $8,%rsp
    ret
cond_stop:
    lea cond(%rip),%rdi
    lea attr(%rip),%rsi
    lea name(%rip),%rdx
    call *cond_init_call(%rip)
    mov $93,%edi
    jmp finish
event_case:
    mov $0x21,%edx
    call make_event
    expect 0,60
    mov handle(%rip),%rdi
    mov $4,%esi
    mov $1,%edx
    xor %ecx,%ecx
    call *event_poll_call(%rip)
    expect 0x80020010,61
    mov handle(%rip),%rdi
    mov $4,%esi
    call *event_set_call(%rip)
    expect 0,62
    mov handle(%rip),%rdi
    mov $4,%esi
    mov $0x21,%edx
    lea flags(%rip),%rcx
    lea timeout(%rip),%r8
    call *event_wait_call(%rip)
    expect 0,63
    mov $64,%edi
    cmpq $6,flags(%rip)
    jne finish
    mov handle(%rip),%rdi
    mov $2,%esi
    mov $1,%edx
    lea flags(%rip),%rcx
    call *event_poll_call(%rip)
    expect 0,65
    mov $66,%edi
    cmpq $2,flags(%rip)
    jne finish
    mov handle(%rip),%rdi
    call *event_delete_call(%rip)
    expect 0,67
    jmp success
event_stop:
    mov $0x22,%edx
    call make_event
    mov $94,%edi
    jmp finish
make_event:
    sub $8,%rsp
    lea handle(%rip),%rdi
    lea name(%rip),%rsi
    mov $2,%ecx
    xor %r8d,%r8d
    call *event_create_call(%rip)
    add $8,%rsp
    ret
sema_case:
    mov $1,%edx
    call make_sema
    expect 0,70
    mov handle(%rip),%rdi
    mov $2,%esi
    call *sema_poll_call(%rip)
    expect 0x80020010,71
    mov handle(%rip),%rdi
    mov $2,%esi
    call *sema_signal_call(%rip)
    expect 0,72
    mov handle(%rip),%rdi
    mov $3,%esi
    lea timeout(%rip),%rdx
    call *sema_wait_call(%rip)
    expect 0,73
    mov handle(%rip),%rdi
    mov $1,%esi
    call *sema_poll_call(%rip)
    expect 0x80020010,74
    mov handle(%rip),%rdi
    call *sema_delete_call(%rip)
    expect 0,75
    jmp success
sema_stop:
    mov $2,%edx
    call make_sema
    mov $95,%edi
    jmp finish
make_sema:
    sub $8,%rsp
    lea handle(%rip),%rdi
    lea name(%rip),%rsi
    mov $1,%ecx
    mov $3,%r8d
    xor %r9d,%r9d
    call *sema_create_call(%rip)
    add $8,%rsp
    ret
success:
    mov $37,%edi
finish:
    call *exit_call(%rip)
    ud2
.org 0x4000
name: .asciz "sync"
.p2align 3
attr: .quad 0
mutex: .quad 0
cond: .quad 0
tid: .quad 0
joined: .quad 0
ready: .long 0
timeout: .long 0
handle: .quad 0
flags: .quad -1
.org 0x4100
attr_init_call: .quad 0
attr_type_call: .quad 0
attr_destroy_call: .quad 0
mutex_init_call: .quad 0
mutex_destroy_call: .quad 0
lock_call: .quad 0
unlock_call: .quad 0
cond_init_call: .quad 0
cond_wait_call: .quad 0
cond_signal_call: .quad 0
cond_destroy_call: .quad 0
thread_create_call: .quad 0
thread_join_call: .quad 0
event_create_call: .quad 0
event_delete_call: .quad 0
event_set_call: .quad 0
event_poll_call: .quad 0
event_wait_call: .quad 0
sema_create_call: .quad 0
sema_delete_call: .quad 0
sema_signal_call: .quad 0
sema_poll_call: .quad 0
sema_wait_call: .quad 0
write_call: .quad 0
exit_call: .quad 0
