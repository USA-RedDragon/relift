.text
.globl raise_test
.seh_proc raise_test
raise_test:
    pushq %rbx
    .seh_pushreg %rbx
    subq $32, %rsp
    .seh_stackalloc 32
    .seh_handler test_handler, @except
    .seh_endprologue
    movq $41, %rbx
    call inner
    leaq 1(%rbx), %rax
    jmp done
landing:
    addq %rbx, %rax
done:
    addq $32, %rsp
    popq %rbx
    ret
.seh_endproc
.seh_proc inner
inner:
    pushq %rbx
    .seh_pushreg %rbx
    subq $32, %rsp
    .seh_stackalloc 32
    .seh_endprologue
    movq $99, %rbx
    addl $0x4001, %ecx
    xorl %edx, %edx
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    callq *__imp_RaiseException(%rip)
    addq $32, %rsp
    popq %rbx
    ret
.seh_endproc
.seh_proc test_handler
test_handler:
    subq $56, %rsp
    .seh_stackalloc 56
    .seh_endprologue
    movl $1, %eax
    cmpq %rdx, 24(%r9)
    jne finish
    cmpl $0x4003, (%rcx)
    je unwind
    cmpl $0x4001, (%rcx)
    jne finish
    xorl %eax, %eax
finish:
    addq $56, %rsp
    ret
unwind:
    movq %r8, 32(%rsp)
    movq $0, 40(%rsp)
    movq %rcx, %r8
    movq %rdx, %rcx
    movq landing_slot(%rip), %rdx
    movl $32, %r9d
    callq *__imp_RtlUnwindEx(%rip)
    int3
.seh_endproc
.section .rdata,"dr"
.p2align 3
landing_slot:
    .quad landing
.section .drectve,"yn"
.ascii " /EXPORT:raise_test"