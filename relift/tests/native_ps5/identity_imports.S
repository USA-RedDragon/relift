.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea labels(%rip),%rdx
    call identity_main
    ud2
