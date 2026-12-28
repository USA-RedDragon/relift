.text
.macro verify_tls
    mov %fs:0,%rax
    cmp current(%rip),%rax
    jne fail
    cmpl $1234,0x800(%rax)
    jne fail
.endm

.macro virtual_entry
    mov %rsp,%rax
    and $15,%eax
    cmp $8,%eax
    jne fail
    lea object(%rip),%rax
    cmp %rax,%rdi
    jne fail
    cmp 8(%rdi),%rdx
    jne fail
    movq %xmm13,%rax
    cmp $73,%rax
    jne fail
    verify_tls
    push %rsi
    call *nested(%rip)
    pop %rsi
    cmp $88,%rax
    jne fail
    verify_tls
.endm

start:
    and $-16,%rsp
    lea object(%rip),%rdi
    call base_ctor
    lea table(%rip),%rax
    mov %rax,object(%rip)
    movabs $0x1234567800000099,%rax
    mov %rax,object+8(%rip)
    lea d1(%rip),%rax
    mov %rax,table(%rip)
    lea d0(%rip),%rax
    mov %rax,table+8(%rip)
    lea allocate(%rip),%rax
    mov %rax,table+16(%rip)
    lea deallocate(%rip),%rax
    mov %rax,table+24(%rip)
    lea notify(%rip),%rax
    mov %rax,table+32(%rip)
    xor %edi,%edi
    call *invoke(%rip)
    cmp $1,%eax
    jne 1f
    movq $0,table+16(%rip)
1:  cmp $2,%eax
    jne 2f
    lea object(%rip),%rax
    mov %rax,table+24(%rip)
2:  call exercise
    mov current(%rip),%rax
    mov %rax,main_tp(%rip)
    lea thread(%rip),%rdi
    xor %esi,%esi
    lea exercise(%rip),%rdx
    xor %ecx,%ecx
    xor %r8d,%r8d
    call *create(%rip)
    test %eax,%eax
    jne fail
    mov thread(%rip),%rdi
    lea result(%rip),%rsi
    call *join(%rip)
    test %eax,%eax
    jne fail
    cmpq $41,result(%rip)
    jne fail
    mov main_tp(%rip),%rax
    cmp current(%rip),%rax
    je fail
    cmpl $1234,0x800(%rax)
    jne fail
    mov $37,%edi
    call *quit(%rip)
fail:
    ud2
base_ctor:
    movq $0,(%rdi)
    ret
d1:
    ret
d0:
    ret
notify:
    ud2

exercise:
    push %rbx
    push %rbp
    push %r12
    push %r13
    push %r14
    push %r15
    sub $8,%rsp
    mov %fs:0,%rax
    mov %rax,current(%rip)
    call *error(%rip)
    lea -0x800(%rax),%rcx
    cmp current(%rip),%rcx
    jne fail
    movl $1234,(%rax)
    mov $11,%ebx
    mov $12,%ebp
    mov $13,%r12d
    mov $14,%r13d
    mov $15,%r14d
    mov $16,%r15d
    mov $73,%eax
    movq %rax,%xmm13
    lea object(%rip),%rdi
    mov $32,%esi
    call *invoke(%rip)
    lea memory(%rip),%rcx
    cmp %rcx,%rax
    jne fail
    movq %xmm13,%rax
    cmp $99,%rax
    jne fail
    cmpl $1,freed(%rip)
    jne fail
    movl $0,freed(%rip)
    mov $73,%eax
    movq %rax,%xmm13
    lea object(%rip),%rdi
    mov $64,%esi
    call *invoke(%rip)
    test %rax,%rax
    jne fail
    cmpl $0,freed(%rip)
    jne fail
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
    verify_tls
    add $8,%rsp
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbp
    pop %rbx
    mov $41,%eax
    ret

allocate:
    virtual_entry
    xor %eax,%eax
    cmp $64,%rsi
    je 1f
    cmp $32,%rsi
    jne fail
    lea memory(%rip),%rax
    movq $0,(%rax)
1:  ret
deallocate:
    virtual_entry
    lea memory(%rip),%rax
    cmp %rax,%rsi
    jne fail
    cmpq $777,(%rsi)
    jne fail
    incl freed(%rip)
    mov $99,%eax
    movq %rax,%xmm13
    ret

.org 0x4000
object: .space 16
table: .space 40
thread: .space 8
result: .space 8
main_tp: .space 8
current: .space 8
freed: .space 8
memory: .space 64
.org 0x4100
invoke: .space 8
nested: .space 8
error: .space 8
create: .space 8
join: .space 8
quit: .space 8
