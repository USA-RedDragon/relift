.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea label(%rip),%rdx
    call vm_main
    ud2
