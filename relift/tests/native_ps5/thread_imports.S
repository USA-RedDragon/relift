.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea state(%rip),%rdx
    lea thread_worker(%rip),%rcx
    lea thread_once(%rip),%r8
    call thread_main
    ud2

.globl thread_once
thread_once:
    incl state+4(%rip)
    ret
