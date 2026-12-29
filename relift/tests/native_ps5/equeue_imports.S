.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea marker(%rip),%rdx
    call equeue_main
    ud2
