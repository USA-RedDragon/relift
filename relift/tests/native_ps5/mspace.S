.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea pool_name(%rip),%rdx
    lea mspace_worker(%rip),%rcx
    call mspace_main
    ud2
