.text
.globl start
start:
    and $-16,%rsp
    mov (%rdi),%rdi
    lea imports(%rip),%rsi
    lea paths(%rip),%rdx
    call file_main
    ud2

.globl unsupported_fcntl
unsupported_fcntl:
    mov $92,%eax
    mov $5,%esi
    xor %edx,%edx
    syscall
    ret
