.set RELIFT_MIN_FIRMWARE_SDK_VERSION, 0x05050001

    .text
    .globl _start
    .type _start,@function
_start:
    xorl %ebp, %ebp
    movl (%rdi), %esi
    leaq 8(%rdi), %rdx
    andq $-16, %rsp
    movq main@GOTPCREL(%rip), %rdi
    xorl %ecx, %ecx
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    call __libc_start_main@PLT
    ud2
    .size _start, . - _start

    .section .init_array.00001,"aw",@init_array
    .p2align 3
    .quad relift_init_mark

    .text
    .type relift_init_mark,@function
relift_init_mark:
    movl $1, __relift_init_ran(%rip)
    ret
    .size relift_init_mark, . - relift_init_mark

    .bss
    .globl __relift_init_ran
    .hidden __relift_init_ran
    .p2align 2
__relift_init_ran:
    .zero 4

    .text
    .globl __libc_start_init
    .hidden __libc_start_init
    .type __libc_start_init,@function
__libc_start_init:
    pushq %rbx
    cmpl $0, __relift_init_ran(%rip)
    jne 2f
    movq _init@GOTPCREL(%rip), %rax
    testq %rax, %rax
    je 3f
    callq *%rax
3:  leaq __init_array_start(%rip), %rbx
    leaq __init_array_end(%rip), %rax
1:  cmpq %rax, %rbx
    jae 2f
    pushq %rax
    subq $8, %rsp
    callq *(%rbx)
    addq $8, %rsp
    popq %rax
    addq $8, %rbx
    jmp 1b
2:  xorl %eax, %eax
    popq %rbx
    ret
    .size __libc_start_init, . - __libc_start_init

    .weak _init
    .hidden _init
    .weak _fini

    .section .data.rel.ro.relift_sce_params,"aw",@progbits
    .p2align 3
    .globl _sceLibcParam
_sceLibcParam:
    .quad 0x10
    .quad 0
    .globl _sceKernelMemParam
_sceKernelMemParam:
    .quad 0x10
    .quad 0
    .globl _sceKernelFsParam
_sceKernelFsParam:
    .quad 0x10
    .quad 0

    .section .data.sce_process_param,"awR",@progbits
    .p2align 3
    .globl _sceProcessParam
_sceProcessParam:
    .quad 0x50
    .long 0x4942524f
    .long 3
    .long RELIFT_MIN_FIRMWARE_SDK_VERSION
    .long 0
    .quad 0
    .quad 0
    .quad 0
    .quad 0
    .quad _sceLibcParam
    .quad _sceKernelMemParam
    .quad _sceKernelFsParam

    .section .data.rel.ro.relift_dso,"awR",@progbits
    .p2align 3
    .globl __dso_handle
    .hidden __dso_handle
__dso_handle:
    .quad __dso_handle

    .section .note.GNU-stack,"",@progbits
