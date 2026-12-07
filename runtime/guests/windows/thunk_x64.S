/* coverage: windows/runtime exc.kiuserdispatcher exc.context-registers rtl.walkframe */
/*
 * The Windows guest's boundary with the system on an x86-64 host
 * (Microsoft x64 ABI on both sides, .work/design/windows-guest.md 3.1).
 *
 * The guest stack is the thread's real stack; lifted code and the runtime
 * run on a side stack per thread (win_thread.side_top). The per-thread
 * object is in the TLS slot rl_win_tls_index (below 64, so it is read from
 * the TEB's TlsSlots at gs:0x1480). Its first fields:
 *   0  rl_ctx *c
 *   8  uint64_t side_top   where the next switch to the side stack starts
 *
 * rl_win_fwd(c, target, w): a call from the guest into system code. The
 * guest's call is done ([c->r[4]] holds its return address). A frame of
 * 0xC0 bytes is built just below the guest stack pointer: the return slot,
 * a copy of the 0x20-byte home area and 16 stack arguments, the context,
 * the side stack pointer and the previous side_top. The callee runs with
 * every guest register; rl_win_fwd_frame's unwind data (a 0xB8-byte
 * allocation) unwinds from it to the guest's stack pointer and return
 * address, so the system's exception dispatcher walks on into guest frames.
 *
 * rl_win_rev: a call from the system into a guest function, entered by a
 * reverse stub with the guest address in rax and the stub's image
 * description (rl_win_desc) in r11; an image not registered yet, or a
 * thread without a thread object, goes through rl_win_attach first, with
 * the argument registers kept below the stack pointer (the guest has not
 * started on this frame). The system's registers become
 * the guest's, the guest stack pointer is the system's, and the function
 * runs on the side stack through rl_win_rev_run; then the guest's results
 * and nonvolatile registers return to the caller.
 *
 * rl_win_land: where an unwind the guest asked for (RtlUnwindEx through
 * the runtime) lands, with the target frame's registers; rl_win_land_c
 * takes them and resumes the guest at the target.
 *
 * Context offsets (relift/x64/abi.h): r[i] at 8*i, mxcsr 184, fcw 188,
 * xmm[i] at 240 + 16*i.
 */
#if defined(__x86_64__) && defined(_WIN32)

#define FN(x) .globl x ; .def x ; .scl 2 ; .type 32 ; .endef ; .p2align 4 ; x:

#define XMM(i) (240 + 16 * (i))

    .section .drectve
    .ascii " -export:rl_win_rev -export:rl_win_land_to"
    .text

FN(rl_win_fwd)
    .seh_proc rl_win_fwd
    pushq %rbp
    .seh_pushreg %rbp
    pushq %rbx
    .seh_pushreg %rbx
    pushq %rdi
    .seh_pushreg %rdi
    pushq %rsi
    .seh_pushreg %rsi
    pushq %r12
    .seh_pushreg %r12
    pushq %r13
    .seh_pushreg %r13
    pushq %r14
    .seh_pushreg %r14
    pushq %r15
    .seh_pushreg %r15
    subq $184, %rsp
    .seh_stackalloc 184
    movaps %xmm6, 0(%rsp)
    .seh_savexmm %xmm6, 0
    movaps %xmm7, 16(%rsp)
    .seh_savexmm %xmm7, 16
    movaps %xmm8, 32(%rsp)
    .seh_savexmm %xmm8, 32
    movaps %xmm9, 48(%rsp)
    .seh_savexmm %xmm9, 48
    movaps %xmm10, 64(%rsp)
    .seh_savexmm %xmm10, 64
    movaps %xmm11, 80(%rsp)
    .seh_savexmm %xmm11, 80
    movaps %xmm12, 96(%rsp)
    .seh_savexmm %xmm12, 96
    movaps %xmm13, 112(%rsp)
    .seh_savexmm %xmm13, 112
    movaps %xmm14, 128(%rsp)
    .seh_savexmm %xmm14, 128
    movaps %xmm15, 144(%rsp)
    .seh_savexmm %xmm15, 144
    .seh_endprologue
    stmxcsr 160(%rsp)
    fnstcw 164(%rsp)
    movq 32(%rcx), %r10
    leaq -0xC0(%r10), %r11
    .irp i, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20
    movq (8*\i)(%r10), %rax
    movq %rax, (8*\i)(%r11)
    .endr
    movq %rcx, 0xA8(%r11)
    movq %rsp, 0xB0(%r11)
    movq 8(%r8), %rax
    movq %rax, 0xB8(%r11)
    movq %rsp, 8(%r8)
    ldmxcsr 184(%rcx)
    fldcw 188(%rcx)
    movdqu XMM(0)(%rcx), %xmm0
    movdqu XMM(1)(%rcx), %xmm1
    movdqu XMM(2)(%rcx), %xmm2
    movdqu XMM(3)(%rcx), %xmm3
    movdqu XMM(6)(%rcx), %xmm6
    movdqu XMM(7)(%rcx), %xmm7
    movdqu XMM(8)(%rcx), %xmm8
    movdqu XMM(9)(%rcx), %xmm9
    movdqu XMM(10)(%rcx), %xmm10
    movdqu XMM(11)(%rcx), %xmm11
    movdqu XMM(12)(%rcx), %xmm12
    movdqu XMM(13)(%rcx), %xmm13
    movdqu XMM(14)(%rcx), %xmm14
    movdqu XMM(15)(%rcx), %xmm15
    movq %rdx, %r10
    leaq 8(%r11), %rsp
    movq 0(%rcx), %rax
    movq 16(%rcx), %rdx
    movq 24(%rcx), %rbx
    movq 40(%rcx), %rbp
    movq 48(%rcx), %rsi
    movq 56(%rcx), %rdi
    movq 64(%rcx), %r8
    movq 72(%rcx), %r9
    movq 96(%rcx), %r12
    movq 104(%rcx), %r13
    movq 112(%rcx), %r14
    movq 120(%rcx), %r15
    movq 8(%rcx), %rcx
    jmp rl_win_fwd_go
rl_win_fwd_tail:
    ldmxcsr 160(%rsp)
    fldcw 164(%rsp)
    movaps 0(%rsp), %xmm6
    movaps 16(%rsp), %xmm7
    movaps 32(%rsp), %xmm8
    movaps 48(%rsp), %xmm9
    movaps 64(%rsp), %xmm10
    movaps 80(%rsp), %xmm11
    movaps 96(%rsp), %xmm12
    movaps 112(%rsp), %xmm13
    movaps 128(%rsp), %xmm14
    movaps 144(%rsp), %xmm15
    addq $184, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rsi
    popq %rdi
    popq %rbx
    popq %rbp
    ret
    .seh_endproc

FN(rl_win_fwd_frame)
    .seh_proc rl_win_fwd_frame
    subq $0xB8, %rsp
    /* coverage: windows/runtime exc.frame-walk */
    .seh_stackalloc 0xB8
    .seh_endprologue
rl_win_fwd_go:
    callq *%r10
    movq 0xA0(%rsp), %r11
    leaq 0xB8(%rsp), %r10
    movq %r10, 32(%r11)
    movq %rax, 0(%r11)
    movq %rbx, 24(%r11)
    movq %rbp, 40(%r11)
    movq %rsi, 48(%r11)
    movq %rdi, 56(%r11)
    movq %r12, 96(%r11)
    movq %r13, 104(%r11)
    movq %r14, 112(%r11)
    movq %r15, 120(%r11)
    movdqu %xmm0, XMM(0)(%r11)
    movdqu %xmm6, XMM(6)(%r11)
    movdqu %xmm7, XMM(7)(%r11)
    movdqu %xmm8, XMM(8)(%r11)
    movdqu %xmm9, XMM(9)(%r11)
    movdqu %xmm10, XMM(10)(%r11)
    movdqu %xmm11, XMM(11)(%r11)
    movdqu %xmm12, XMM(12)(%r11)
    movdqu %xmm13, XMM(13)(%r11)
    movdqu %xmm14, XMM(14)(%r11)
    movdqu %xmm15, XMM(15)(%r11)
    stmxcsr 184(%r11)
    fnstcw 188(%r11)
    movq 0xB0(%rsp), %r10
    movl rl_win_tls_index(%rip), %eax
    movq %gs:0x1480(,%rax,8), %rax
    movq %r10, 8(%rax)
    movq 0xA8(%rsp), %rsp
    jmp rl_win_fwd_tail
    nop
    .seh_endproc

/* Stores the current registers into the context at %r11 (all but rsp). */
.macro SAVE_REGS
    movq %rax, 0(%r11)
    movq %rcx, 8(%r11)
    movq %rdx, 16(%r11)
    movq %rbx, 24(%r11)
    movq %rbp, 40(%r11)
    movq %rsi, 48(%r11)
    movq %rdi, 56(%r11)
    movq %r8, 64(%r11)
    movq %r9, 72(%r11)
    movq %r12, 96(%r11)
    movq %r13, 104(%r11)
    movq %r14, 112(%r11)
    movq %r15, 120(%r11)
    movdqu %xmm0, XMM(0)(%r11)
    movdqu %xmm1, XMM(1)(%r11)
    movdqu %xmm2, XMM(2)(%r11)
    movdqu %xmm3, XMM(3)(%r11)
    movdqu %xmm4, XMM(4)(%r11)
    movdqu %xmm5, XMM(5)(%r11)
    movdqu %xmm6, XMM(6)(%r11)
    movdqu %xmm7, XMM(7)(%r11)
    movdqu %xmm8, XMM(8)(%r11)
    movdqu %xmm9, XMM(9)(%r11)
    movdqu %xmm10, XMM(10)(%r11)
    movdqu %xmm11, XMM(11)(%r11)
    movdqu %xmm12, XMM(12)(%r11)
    movdqu %xmm13, XMM(13)(%r11)
    movdqu %xmm14, XMM(14)(%r11)
    movdqu %xmm15, XMM(15)(%r11)
    stmxcsr 184(%r11)
    fnstcw 188(%r11)
    movq %rsp, 32(%r11)
.endm

/* Loads the thread object into %r10, or jumps to \slow when there is none. */
.macro THREAD slow
    movl rl_win_tls_index(%rip), %r10d
    cmpl $64, %r10d
    jae \slow
    movq %gs:0x1480(,%r10,8), %r10
    testq %r10, %r10
    jz \slow
.endm

FN(rl_win_rev)
    cmpl $0, 4(%r11)
    je 2f
    THREAD 2f
1:
    movq 0(%r10), %r11
    movq %rax, 232(%r11)
    SAVE_REGS
    movq 232(%r11), %rdx
    movq $0, 0(%r11)
    movq %r10, %rcx
    movq 8(%r10), %rsp
    andq $-16, %rsp
    subq $32, %rsp
    callq rl_win_rev_run
    movq %rax, %r11
    movq 24(%r11), %rbx
    movq 40(%r11), %rbp
    movq 48(%r11), %rsi
    movq 56(%r11), %rdi
    movq 96(%r11), %r12
    movq 104(%r11), %r13
    movq 112(%r11), %r14
    movq 120(%r11), %r15
    movdqu XMM(0)(%r11), %xmm0
    movdqu XMM(6)(%r11), %xmm6
    movdqu XMM(7)(%r11), %xmm7
    movdqu XMM(8)(%r11), %xmm8
    movdqu XMM(9)(%r11), %xmm9
    movdqu XMM(10)(%r11), %xmm10
    movdqu XMM(11)(%r11), %xmm11
    movdqu XMM(12)(%r11), %xmm12
    movdqu XMM(13)(%r11), %xmm13
    movdqu XMM(14)(%r11), %xmm14
    movdqu XMM(15)(%r11), %xmm15
    ldmxcsr 184(%r11)
    fldcw 188(%r11)
    movq 32(%r11), %r10
    movq 0(%r11), %rax
    movq -8(%r10), %r11
    movq %r10, %rsp
    jmpq *%r11
2:
    subq $0xA8, %rsp
    movq %rcx, 32(%rsp)
    movq %rdx, 40(%rsp)
    movq %r8, 48(%rsp)
    movq %r9, 56(%rsp)
    movq %rax, 64(%rsp)
    movdqu %xmm0, 80(%rsp)
    movdqu %xmm1, 96(%rsp)
    movdqu %xmm2, 112(%rsp)
    movdqu %xmm3, 128(%rsp)
    movq %r11, %rcx
    callq rl_win_attach
    movq %rax, %r10
    movq 32(%rsp), %rcx
    movq 40(%rsp), %rdx
    movq 48(%rsp), %r8
    movq 56(%rsp), %r9
    movq 64(%rsp), %rax
    movdqu 80(%rsp), %xmm0
    movdqu 96(%rsp), %xmm1
    movdqu 112(%rsp), %xmm2
    movdqu 128(%rsp), %xmm3
    addq $0xA8, %rsp
    jmp 1b

/*
 * The spare stubs: stub i enters rl_win_rev with rl_win_slab_targets[i] and
 * the runtime's own description, for guest functions without a stub of
 * their own (rl_win_slab_targets is in calls.c).
 */
    .p2align 5
    .globl rl_win_slab_stubs
rl_win_slab_stubs:
    .set slab_i, 0
    .rept 1024
    movq rl_win_slab_targets+8*slab_i(%rip), %rax
    leaq rl_win_runtime_desc(%rip), %r11
    jmp rl_win_rev
    .balign 32, 0xcc
    .set slab_i, slab_i+1
    .endr

/*
 * rl_win_save(buf): saves the callee-saved registers, the stack pointer and
 * the return address in buf (rl_win_jmp, 30 words) and returns 0;
 * rl_win_resume(buf) returns 1 from that rl_win_save again. The compiler's
 * builtin pair restores the wrong frame pointer in functions whose frame
 * pointer is offset from their stack pointer, as Win64 frames are.
 */
FN(rl_win_save)
    movq %rbx, 0(%rcx)
    movq %rbp, 8(%rcx)
    movq %rdi, 16(%rcx)
    movq %rsi, 24(%rcx)
    movq %r12, 32(%rcx)
    movq %r13, 40(%rcx)
    movq %r14, 48(%rcx)
    movq %r15, 56(%rcx)
    leaq 8(%rsp), %rax
    movq %rax, 64(%rcx)
    movq (%rsp), %rax
    movq %rax, 72(%rcx)
    movdqu %xmm6, 80(%rcx)
    movdqu %xmm7, 96(%rcx)
    movdqu %xmm8, 112(%rcx)
    movdqu %xmm9, 128(%rcx)
    movdqu %xmm10, 144(%rcx)
    movdqu %xmm11, 160(%rcx)
    movdqu %xmm12, 176(%rcx)
    movdqu %xmm13, 192(%rcx)
    movdqu %xmm14, 208(%rcx)
    movdqu %xmm15, 224(%rcx)
    xorl %eax, %eax
    ret

FN(rl_win_resume)
    movq 0(%rcx), %rbx
    movq 8(%rcx), %rbp
    movq 16(%rcx), %rdi
    movq 24(%rcx), %rsi
    movq 32(%rcx), %r12
    movq 40(%rcx), %r13
    movq 48(%rcx), %r14
    movq 56(%rcx), %r15
    movdqu 80(%rcx), %xmm6
    movdqu 96(%rcx), %xmm7
    movdqu 112(%rcx), %xmm8
    movdqu 128(%rcx), %xmm9
    movdqu 144(%rcx), %xmm10
    movdqu 160(%rcx), %xmm11
    movdqu 176(%rcx), %xmm12
    movdqu 192(%rcx), %xmm13
    movdqu 208(%rcx), %xmm14
    movdqu 224(%rcx), %xmm15
    movq 64(%rcx), %rsp
    movl $1, %eax
    jmpq *72(%rcx)

/*
 * rl_win_land_to: where an image's landing stub sends an `__except` target
 * the system's own unwind jumped to, with the guest address in r10 and
 * every other register the target frame's (rax the exception code). The
 * address goes to w->land_pc through the stack, which is left as it came.
 */
FN(rl_win_land_to)
    pushq %r10
    THREAD 3f
    popq 16(%r10)
    movq 0(%r10), %r11
    SAVE_REGS
    movq %r10, %rcx
    andq $-16, %rsp
    subq $64, %rsp
    callq rl_win_land_c
    int3

FN(rl_win_land)
    THREAD 3f
    movq 0(%r10), %r11
    SAVE_REGS
    movq %r10, %rcx
    andq $-16, %rsp
    subq $64, %rsp
    callq rl_win_land_c
3:
    int3

#endif
