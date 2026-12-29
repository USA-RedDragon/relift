.text
start:
    and $-16,%rsp
    mov (%rdi),%r15
    dec %r15
    lea base(%rip),%rdi
    mov $0x10000,%esi
    mov $2,%edx
    test $2,%r15d
    jz map
    mov $1,%edx
map:
    xor %ecx,%ecx
    test $1,%r15d
    jnz map_unnamed
    lea name(%rip),%r8
    call *named(%rip)
    jmp mapped
map_unnamed:
    call *unnamed(%rip)
mapped:
    mov $41,%edi
    test %eax,%eax
    jne finish
    mov base(%rip),%rbx
    test %rbx,%rbx
    je finish
    test $2,%r15d
    jz store
    mov $1,%edi
    lea name(%rip),%rsi
    mov $8,%edx
    call *write(%rip)
store:
    movl $0x1234,(%rbx)
    mov $42,%edi
    test $2,%r15d
    jnz finish
    movl $0x4321,65532(%rbx)
    cmpl $0x1234,(%rbx)
    jne finish
    cmpl $0x4321,65532(%rbx)
    jne finish
    mov %rbx,%rdi
    lea lo(%rip),%rsi
    lea hi(%rip),%rdx
    lea prot(%rip),%rcx
    call *query(%rip)
    mov $43,%edi
    test %eax,%eax
    jne finish
    cmp lo(%rip),%rbx
    jne finish
    lea 65536(%rbx),%rax
    cmp hi(%rip),%rax
    jne finish
    cmpl $3,prot(%rip)
    jne finish
    mov %rbx,%rdi
    xor %esi,%esi
    lea info(%rip),%rdx
    mov $72,%ecx
    call *vquery(%rip)
    mov $44,%edi
    test %eax,%eax
    jne finish
    cmpl $3,info+24(%rip)
    jne finish
    mov %rbx,%rdi
    mov $65536,%esi
    call *unmap(%rip)
    mov $45,%edi
    test %eax,%eax
    jne finish
    mov $37,%edi
finish:
    call *quit(%rip)
    ud2

.org 0x4000
name: .asciz "authored"
.p2align 3
base: .space 8
lo: .space 8
hi: .space 8
prot: .space 8
info: .space 72
.org 0x4100
named: .space 8
unnamed: .space 8
query: .space 8
vquery: .space 8
unmap: .space 8
quit: .space 8
write: .space 8
