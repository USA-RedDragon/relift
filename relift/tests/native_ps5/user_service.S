.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    call user_service_main
    ud2