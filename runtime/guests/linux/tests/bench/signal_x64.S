/* Own-source Linux x86-64 signal known-answer fixture; no libc. */
.global _start
.text
_start:
    mov $13, %eax                 /* rt_sigaction(SIGUSR1, &action, 0, 8) */
    mov $10, %edi
    lea action(%rip), %rsi
    xor %edx, %edx
    mov $8, %r10d
    syscall
    test %rax, %rax
    jnz fail
    mov $14, %eax                 /* Block SIGUSR1 before queuing it. */
    xor %edi, %edi
    lea mask(%rip), %rsi
    xor %edx, %edx
    mov $8, %r10d
    syscall
    test %rax, %rax
    jnz fail
    mov $39, %eax
    syscall
    mov %eax, %edi
    mov $10, %esi
    mov $62, %eax
    syscall
    test %rax, %rax
    jnz fail
    cmpq $0, seen(%rip)
    jne fail
    movabs $0x123456789abcdef0, %r12
    mov $14, %eax                 /* Unblock: delivery must run and return. */
    mov $1, %edi
    lea mask(%rip), %rsi
    xor %edx, %edx
    mov $8, %r10d
    syscall
    test %rax, %rax
    jnz fail
    cmpq $1, seen(%rip)
    jne fail
    movabs $0x123456789abcdef0, %rax
    cmp %rax, %r12
    jne fail
    mov $1, %eax
    mov $1, %edi
    lea message(%rip), %rsi
    mov $10, %edx
    syscall
    cmp $10, %rax
    jne fail
    mov $7, %edi
    jmp done
fail:
    mov $99, %edi
 done:
    mov $60, %eax
    syscall
handler:
    incq seen(%rip)
    xor %r12d, %r12d              /* rt_sigreturn must restore interrupted GPRs. */
    ret
restorer:
    mov $15, %eax
    syscall
.section .rodata
message: .ascii "signal-ok\n"
.align 8
mask: .quad 512
.data
.align 8
action:
    .quad handler, 0x04000000, restorer, 0
seen: .quad 0
.section .note.GNU-stack,"",@progbits
