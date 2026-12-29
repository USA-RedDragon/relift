.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea paths(%rip),%rdx
    call writable_main
    ud2
