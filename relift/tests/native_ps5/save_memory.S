.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea payload(%rip),%rdx
    lea metadata(%rip),%rcx
    call save_main
    ud2
