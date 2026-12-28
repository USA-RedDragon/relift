.text
start:
    and $-16,%rsp
    mov $11,%ebx
    mov $12,%ebp
    mov $13,%r12d
    mov $14,%r13d
    mov $15,%r14d
    mov $16,%r15d
    ldmxcsr control(%rip)
    movdqu vectors(%rip),%xmm0
    movdqu vectors+16(%rip),%xmm1
    movdqu vectors+32(%rip),%xmm2
    movdqu vectors+48(%rip),%xmm3
    movdqu vectors+64(%rip),%xmm4
    movdqu vectors+80(%rip),%xmm5
    movdqu vectors+96(%rip),%xmm6
    movdqu vectors+112(%rip),%xmm7
    lea vectors(%rip),%rdi
    lea returned(%rip),%rsi
    movabs $0x1122334455667788,%rcx
    mov $55,%r8d
    mov $66,%r9d
    pushq tenth(%rip)
    push %rdi
    pushq ninth(%rip)
    push $77
    mov %rsp,%rdx
    mov $8,%eax
    call *invoke(%rip)
returned:
    add $32,%rsp
    movabs $0x7777777788888888,%rcx
    cmp %rcx,%rax
    jne fail
    sub $16,%rsp
    movdqu %xmm0,(%rsp)
    movabs $0x400c000000000000,%rax
    cmp %rax,(%rsp)
    jne fail
    cmpq $909,8(%rsp)
    jne fail
    stmxcsr (%rsp)
    cmpl $0x3f80,(%rsp)
    jne fail
    add $16,%rsp
    cmp $11,%rbx
    jne fail
    cmp $12,%rbp
    jne fail
    cmp $13,%r12
    jne fail
    cmp $14,%r13
    jne fail
    cmp $15,%r14
    jne fail
    cmp $16,%r15
    jne fail
    mov $37,%edi
    call *quit(%rip)
fail:
    ud2
control: .long 0x3f80
vectors:
    .double 1.0
    .quad 101
    .double 2.0
    .quad 102
    .double 3.0
    .quad 103
    .double 4.0
    .quad 104
    .double 5.0
    .quad 105
    .double 6.0
    .quad 106
    .double 7.0
    .quad 107
    .double 8.0
    .quad 108
ninth: .double 9.0
tenth: .double 10.0
.org 0x4100
invoke: .space 8
.org 0x4128
quit: .space 8