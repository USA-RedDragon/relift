.set RELIFT_MIN_FIRMWARE_SDK_VERSION, 0x05050001

    .text
    .weak __init_array_start
    .weak __init_array_end
    .weak __fini_array_start
    .weak __fini_array_end

    .globl module_start
    .type module_start,@function
module_start:
    pushq %rbx
    cmpl $0, __relift_init_ran(%rip)
    jne 2f
    leaq __init_array_start(%rip), %rbx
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
    .size module_start, . - module_start

    .section .init_array.00000,"aw",@init_array
    .p2align 3
    .quad relift_module_init

    .text
    .type relift_module_init,@function
relift_module_init:
    movl $1, __relift_init_ran(%rip)
    ret
    .size relift_module_init, . - relift_module_init

    .bss
    .globl __relift_init_ran
    .hidden __relift_init_ran
    .p2align 2
__relift_init_ran:
    .zero 4

    .text
    .globl module_stop
    .type module_stop,@function
module_stop:
    pushq %rbx
    leaq __fini_array_end(%rip), %rbx
    leaq __fini_array_start(%rip), %rax
1:  cmpq %rax, %rbx
    jbe 2f
    subq $8, %rbx
    pushq %rax
    subq $8, %rsp
    callq *(%rbx)
    addq $8, %rsp
    popq %rax
    jmp 1b
2:  xorl %eax, %eax
    popq %rbx
    ret
    .size module_stop, . - module_stop

    .section .data.sce_module_param,"awR",@progbits
    .p2align 3
    .globl _sceModuleParam
_sceModuleParam:
    .quad 0x18
    .long 0x3c13f4bf
    .long 1
    .long RELIFT_MIN_FIRMWARE_SDK_VERSION
    .long 0

    .section .data.rel.ro.relift_dso,"awR",@progbits
    .p2align 3
    .globl __dso_handle
    .hidden __dso_handle
__dso_handle:
    .quad __dso_handle

    .section .note.GNU-stack,"",@progbits
