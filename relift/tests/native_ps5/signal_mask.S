.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    call signal_mask_main
    ud2
