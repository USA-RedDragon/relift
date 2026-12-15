/*
 * Native execution of A64 guest code on an arm64 host (relift/arm64/native.h).
 *
 * rl_arm64_native_run(c, nt, target) saves the host's callee-saved state in a
 * frame on the host stack, loads the guest registers from c and branches to
 * target, a function entry (x16 and x17 are free there). Island stubs enter
 * rl_arm64_native_trap with the guest's x16 and x17 pushed on the guest stack,
 * x17 the stub's return label: the trap stores every guest register in c,
 * calls rl_arm64_native_trap_site on the host stack and either loads the guest
 * again and branches to the label (which pops x16 and x17 and goes on), or
 * leaves the entry frame with the value the site handler left in nt->leave.
 */

/* Native execution runs on arm64 Linux and Android only: it maps the program's own file pages (rl_vm_map_host_file),
 * which other hosts lack, and Apple hosts map no guest code executable. */
#if defined(__aarch64__) && defined(__linux__)

#define SYM(x) x
#define LOCAL(x) .L##x
#define FN(x) .globl x ; .hidden x ; .type x, %function ; .p2align 4 ; x:
#define PAGE(x) x
#define PAGEOFF(x) :lo12:x

#define CTX_SP 248
#define CTX_NZCV 776
#define CTX_FPCR 780
#define CTX_FPSR 784
#define NT_C 0
#define NT_FRAME 8
#define NT_HOST_X18 16
#define NT_HOST_FPCR 24
#define NT_LEAVE 32
#define NT_IN_GUEST 40
#define CTX_PC 768
#define CTX_BUDGET 896
#define FRAME 176

.macro LOAD_GUEST
    ldr w2, [x17, #CTX_FPCR]
    msr fpcr, x2
    ldr w2, [x17, #CTX_FPSR]
    msr fpsr, x2
    ldrb w2, [x17, #CTX_NZCV]
    ldrb w3, [x17, #CTX_NZCV + 1]
    ldrb w4, [x17, #CTX_NZCV + 2]
    ldrb w5, [x17, #CTX_NZCV + 3]
    lsl w2, w2, #31
    orr w2, w2, w3, lsl #30
    orr w2, w2, w4, lsl #29
    orr w2, w2, w5, lsl #28
    msr nzcv, x2
    ldp q0, q1, [x17, #256]
    ldp q2, q3, [x17, #288]
    ldp q4, q5, [x17, #320]
    ldp q6, q7, [x17, #352]
    ldp q8, q9, [x17, #384]
    ldp q10, q11, [x17, #416]
    ldp q12, q13, [x17, #448]
    ldp q14, q15, [x17, #480]
    ldp q16, q17, [x17, #512]
    ldp q18, q19, [x17, #544]
    ldp q20, q21, [x17, #576]
    ldp q22, q23, [x17, #608]
    ldp q24, q25, [x17, #640]
    ldp q26, q27, [x17, #672]
    ldp q28, q29, [x17, #704]
    ldp q30, q31, [x17, #736]
    ldp x0, x1, [x17, #0]
    ldp x2, x3, [x17, #16]
    ldp x4, x5, [x17, #32]
    ldp x6, x7, [x17, #48]
    ldp x8, x9, [x17, #64]
    ldp x10, x11, [x17, #80]
    ldp x12, x13, [x17, #96]
    ldp x14, x15, [x17, #112]
    ldr x18, [x17, #144]
    ldp x19, x20, [x17, #152]
    ldp x21, x22, [x17, #168]
    ldp x23, x24, [x17, #184]
    ldp x25, x26, [x17, #200]
    ldp x27, x28, [x17, #216]
    ldp x29, x30, [x17, #232]
.endm

/* The stub already saved x16 at trap entry. Android's append-only registry
 * is populated before run; compare without changing guest NZCV. */
.macro LOAD_NT scratch
#if defined(__ANDROID__)
    mrs x1, tpidr_el0
    /* The thread's own slot (TLS_SLOT_APP, set by thread_nt on every entry): one load and the tp check. The registry
     * walk below is for RELIFT_NATIVE_TLS=off and a slot a thread's earlier life left. */
    ldr x0, [x1, #16]
    cbz x0, 3f
    ldr \scratch, [x0, #64]
    eor \scratch, \scratch, x1
    cbz \scratch, 2f
3:  adrp x0, rl_arm64_native_threads
    add x0, x0, :lo12:rl_arm64_native_threads
    ldar x0, [x0]
1:  ldr \scratch, [x0, #64]
    eor \scratch, \scratch, x1
    cbz \scratch, 2f
    ldr x0, [x0, #56]
    b 1b
2:
#else
    mrs x0, tpidr_el0
    adrp x1, PAGE(rl_arm64_native_tp_off)
    ldr x1, [x1, PAGEOFF(rl_arm64_native_tp_off)]
    ldr x0, [x0, x1]
#endif
.endm

    .text

/* An indirect call enters slot i at +4*i. Its branch selects a unique
 * ADR at +4096+8*i; x17 (call-clobbered) identifies it to the host.
 * Only the following, non-executable page holds the relocated pointer. */
    .p2align 14
FN(rl_arm64_native_bank_image)
    .set slot, 0
    .rept 1024
    .long 0x14000400 + slot
    .set slot, slot + 1
    .endr
    .rept 1024
    adr x17, .
    b LOCAL(bank_trap)
    .endr
LOCAL(bank_trap):
    stp x16, x17, [sp, #-16]!
    ldr x16, LOCAL(bank_slot)
    br x16
LOCAL(bank_return):
    ldp x16, x17, [sp], #16
    ret
    .p2align 14
LOCAL(bank_slot):

/* rl_return from a bundled entry hook. As on a normal stub return, the
 * load path has put the guest scratch pair just below the guest SP. */
FN(rl_arm64_native_mod_return)
    ldp x16, x17, [sp], #16
    ret

FN(rl_arm64_native_run)
    sub sp, sp, #FRAME
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    ldr x3, [x1, #NT_FRAME]
    str x3, [sp, #160]
    mrs x3, fpcr
    str x3, [sp, #168]
    str x3, [x1, #NT_HOST_FPCR]
    mov x3, sp
    str x3, [x1, #NT_FRAME]
    str x18, [x1, #NT_HOST_X18]
    mov x16, x2
    mov x17, x0
    ldr x2, [x17, #CTX_SP]
    mov sp, x2
    b SYM(rl_arm64_native_load_lo)

/*
 * Enters guest code at x16 with every guest register in the context x17 and sp the guest's: marks the thread as in
 * guest code, then checks the preemption budget, so a request made before the mark is seen here and one made after
 * it is sent as a signal (rl_arm64_native_kick). A signal between load_lo and load_hi finds the whole guest state
 * still in the context, x16 the address to enter at and sp the stack to enter with (below the guest's own by the
 * x16/x17 pair a trap stub's return label pops).
 */
FN(rl_arm64_native_load_lo)
    LOAD_NT x2
    mov w2, #1
    /* The store of in_guest must be visible before the budget is read (the kicker stores the budget, fences, then reads
     * in_guest). A store-release then a load-acquire are ordered with each other (RCsc), which is all that needs,
     * and they wait for nothing else: dmb ish waited for the 70 register stores of the trap just made. Entered
     * with RELIFT_NATIVE_FENCE=dmb, the full barrier stays. */
    adrp x3, PAGE(rl_arm64_native_fence_dmb)
    ldrb w3, [x3, PAGEOFF(rl_arm64_native_fence_dmb)]
    cbnz w3, LOCAL(fence_dmb)
    add x3, x0, #NT_IN_GUEST
    stlr w2, [x3]
    add x3, x17, #CTX_BUDGET
    ldar x2, [x3]
    b LOCAL(fence_done)
LOCAL(fence_dmb):
    str w2, [x0, #NT_IN_GUEST]
    dmb ish
    ldr x2, [x17, #CTX_BUDGET]
LOCAL(fence_done):
    cmp x2, #0
    b.le LOCAL(preempt_at_load)
    LOAD_GUEST
    br x16
    .globl SYM(rl_arm64_native_load_hi)
    .hidden SYM(rl_arm64_native_load_hi)
SYM(rl_arm64_native_load_hi):
LOCAL(preempt_at_load):
    str x16, [x17, #CTX_PC]
    mov x2, sp
    str x2, [x17, #CTX_SP]
    str wzr, [x0, #NT_IN_GUEST]
    mov x1, #-2
    str x1, [x0, #NT_LEAVE]
    ldr x2, [x0, #NT_FRAME]
    mov sp, x2
    mov x19, x0
    b SYM(rl_arm64_native_leave)

/*
 * Full resume: entered as a guest target with the guest registers loaded; asks for the preemption signal, whose
 * handler replaces the whole interrupted state with the context (pc, sp, every register, NZCV, FPCR, FPSR), so the
 * kernel's return from the signal resumes the guest exactly where it was preempted.
 */
FN(rl_arm64_native_sigresume)
    mov x8, #178
    svc #0
    mov x1, #23
    mov x8, #130
    svc #0
LOCAL(spin):
    b LOCAL(spin)
    .globl SYM(rl_arm64_native_sigresume_hi)
    .hidden SYM(rl_arm64_native_sigresume_hi)
SYM(rl_arm64_native_sigresume_hi):

FN(rl_arm64_native_trap)
    stp x0, x1, [sp, #-16]!
    LOAD_NT x16
    str wzr, [x0, #NT_IN_GUEST]
    ldr x1, [x0, #NT_C]
    stp x2, x3, [x1, #16]
    stp x4, x5, [x1, #32]
    stp x6, x7, [x1, #48]
    stp x8, x9, [x1, #64]
    stp x10, x11, [x1, #80]
    stp x12, x13, [x1, #96]
    stp x14, x15, [x1, #112]
    str x18, [x1, #144]
    stp x19, x20, [x1, #152]
    stp x21, x22, [x1, #168]
    stp x23, x24, [x1, #184]
    stp x25, x26, [x1, #200]
    stp x27, x28, [x1, #216]
    stp x29, x30, [x1, #232]
    ldp x2, x3, [sp]
    stp x2, x3, [x1, #0]
    ldp x2, x3, [sp, #16]
    stp x2, x3, [x1, #128]
    add x2, sp, #32
    str x2, [x1, #CTX_SP]
    mrs x2, nzcv
    ubfx w3, w2, #31, #1
    strb w3, [x1, #CTX_NZCV]
    ubfx w3, w2, #30, #1
    strb w3, [x1, #CTX_NZCV + 1]
    ubfx w3, w2, #29, #1
    strb w3, [x1, #CTX_NZCV + 2]
    ubfx w3, w2, #28, #1
    strb w3, [x1, #CTX_NZCV + 3]
    mrs x2, fpcr
    str w2, [x1, #CTX_FPCR]
    mrs x2, fpsr
    str w2, [x1, #CTX_FPSR]
    stp q0, q1, [x1, #256]
    stp q2, q3, [x1, #288]
    stp q4, q5, [x1, #320]
    stp q6, q7, [x1, #352]
    stp q8, q9, [x1, #384]
    stp q10, q11, [x1, #416]
    stp q12, q13, [x1, #448]
    stp q14, q15, [x1, #480]
    stp q16, q17, [x1, #512]
    stp q18, q19, [x1, #544]
    stp q20, q21, [x1, #576]
    stp q22, q23, [x1, #608]
    stp q24, q25, [x1, #640]
    stp q26, q27, [x1, #672]
    stp q28, q29, [x1, #704]
    stp q30, q31, [x1, #736]
    ldr x18, [x0, #NT_HOST_X18]
    ldr x2, [x0, #NT_HOST_FPCR]
    msr fpcr, x2
    ldr x2, [x0, #NT_FRAME]
    mov sp, x2
    mov x19, x0
    mov x20, x1
    mov x0, x1
    mov x1, x17
    mov x2, x19
    bl SYM(rl_arm64_native_trap_site)
    cbz x0, LOCAL(leave)
    mov x16, x0
    mov x17, x20
    ldr x2, [x17, #CTX_SP]
    sub x2, x2, #16
    ldp x3, x4, [x17, #128]
    stp x3, x4, [x2]
    mov sp, x2
    b SYM(rl_arm64_native_load_lo)
LOCAL(leave):
    .globl SYM(rl_arm64_native_leave)
    .hidden SYM(rl_arm64_native_leave)
SYM(rl_arm64_native_leave):
    ldr x0, [x19, #NT_LEAVE]
    ldr x2, [sp, #160]
    str x2, [x19, #NT_FRAME]
    ldr x2, [sp, #168]
    msr fpcr, x2
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    add sp, sp, #FRAME
    ret

#endif

#if defined(__ELF__)
    .section .note.GNU-stack,"",%progbits
#endif
