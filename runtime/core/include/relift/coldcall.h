/**
 * @file coldcall.h
 * @brief The x86-64 entries of the runtime's functions lifted code calls
 * with preserve_all: RL_COLD_CALL (relift/abi_core.h: rl_preempt,
 * rl_gdb_bp_at) and a CPU layer's RL_FP_COLD (rl_fp32_add_cold and
 * its siblings).
 *
 * Lifted code calls them with preserve_all, so it keeps live values in every
 * register across the call, vector registers included. A C function cannot
 * keep that promise for the vector state on x86-64: clang ends a function
 * that touched YMM registers with vzeroupper after its own restore, which
 * zeroes bits 255:128 of every YMM register, and a runtime built for AVX2
 * saves no ZMM upper halves, YMM16-31 or mask registers, which lifted code
 * built for AVX-512 keeps live. (Seen in Pokemon Scarlet: lifted code held
 * the saved x19-x22 in one YMM register across a preemption point, and x19
 * and x20 came back 0.)
 *
 * So on x86-64 the name the lifted code calls is a small assembly entry,
 * RL_COLDCALL_ENTRY(name), and the C function is name##_body with the plain
 * C ABI. The entry saves the general registers and all of the extended state
 * the OS enabled (XSAVE with every XCR0 component; FXSAVE where the OS has
 * not enabled XSAVE), calls the body with the arguments as they came,
 * restores everything and returns (RL_COLDCALL_ENTRY_RET: all but rax, which
 * holds the body's result). Elsewhere (a 64-bit Arm host keeps whole Q
 * registers under preserve_all) the C function has the name itself.
 */
#ifndef RELIFT_COLDCALL_H
#define RELIFT_COLDCALL_H

#include <stdint.h>

#if defined(__x86_64__) && defined(__GNUC__)

/** @brief The entry is assembly and the C function is its body. */
#define RL_COLDCALL_SPLIT 1
/** @brief The C function behind cold call name. */
#define RL_COLDCALL_BODY(name) name##_body
/** @brief Marks the body: referenced only from the entry's assembly. */
#if defined(_WIN32)
#define RL_COLDCALL_BODY_ATTR __attribute__((used))
#else
#define RL_COLDCALL_BODY_ATTR __attribute__((used, visibility("hidden")))
#endif

/**
 * @brief Bytes of the XSAVE area for the components XCR0 enables, 0 where
 * the OS has not enabled XSAVE (the entries then use FXSAVE). Set before main
 * (sync.c).
 */
#if defined(_WIN32)
extern uint32_t rl_coldcall_xsave_bytes;
#else
extern __attribute__((visibility("hidden"))) uint32_t rl_coldcall_xsave_bytes;
#endif

#define RL_CC_STR_(x) #x
#define RL_CC_STR(x) RL_CC_STR_(x)
#if defined(__APPLE__)
#define RL_CC_SYM(x) "_" RL_CC_STR(x)
#define RL_CC_HEAD(x) ".globl " RL_CC_SYM(x) "\n.p2align 4\n" RL_CC_SYM(x) ":\n"
#define RL_CC_TAIL(x) ""
#define RL_CC_CFI(s) s "\n"
#elif defined(_WIN32)
#define RL_CC_SYM(x) RL_CC_STR(x)
#define RL_CC_HEAD(x)                                                                                                  \
    ".section .drectve,\"yni\"\n.ascii \" -export:" RL_CC_SYM(x) "\"\n.text\n.globl " RL_CC_SYM(x) "\n.def " RL_CC_SYM(x) \
    "; .scl 2; .type 32; .endef\n.p2align 4\n" RL_CC_SYM(x) ":\n"
#define RL_CC_TAIL(x) ""
#define RL_CC_CFI(s) ""
#else
#define RL_CC_SYM(x) RL_CC_STR(x)
#define RL_CC_HEAD(x) ".globl " RL_CC_SYM(x) "\n.type " RL_CC_SYM(x) ", @function\n.p2align 4\n" RL_CC_SYM(x) ":\n"
#define RL_CC_TAIL(x) ".size " RL_CC_SYM(x) ", . - " RL_CC_SYM(x) "\n"
#define RL_CC_CFI(s) s "\n"
#endif

/**
 * @brief Defines the assembly entry name, which keeps every register and the
 * whole extended state across a call of name##_body, but MXCSR, which comes
 * back as the body left it: the FP slow paths raise the guest's exception
 * flags there (rl_fp_host_raise_any), and its control bits are the body's to
 * keep in the C ABI. Frame: rbp, then rax rcx rdx rsi rdi r8 r9 r10 r11 at
 * rbp-8 to rbp-72, the body's MXCSR at rbp-80, then the 64-byte aligned
 * save area and 32 bytes of home space for a Windows body. XSAVE and XRSTOR
 * take their component mask in edx:eax, so rdx (an argument register in both
 * ABIs) is loaded again from its slot before the call; the 64-byte XSAVE
 * header starts zeroed, since XRSTOR faults on reserved header bytes that
 * XSAVE leaves as they were.
 */
#define RL_COLDCALL_ENTRY_(name, keep, prefix)                                                                       \
    __asm__(".text\n" RL_CC_HEAD(name) RL_CC_CFI(".cfi_startproc") prefix                                            \
            "pushq %rbp\n" RL_CC_CFI(".cfi_def_cfa_offset 16")                                                       \
            RL_CC_CFI(".cfi_offset %rbp, -16") "movq %rsp, %rbp\n" RL_CC_CFI(".cfi_def_cfa_register %rbp")                \
            "pushq %rax\npushq %rcx\npushq %rdx\npushq %rsi\npushq %rdi\npushq %r8\npushq %r9\npushq %r10\n"         \
            "pushq %r11\npushq $0\n"                                                                                 \
            "movl " RL_CC_SYM(rl_coldcall_xsave_bytes) "(%rip), %eax\n"                                              \
            "testl %eax, %eax\n"                                                                                     \
            "jz 1f\n"                                                                                                \
            "subq %rax, %rsp\n"                                                                                      \
            "andq $-64, %rsp\n"                                                                                      \
            "xorl %eax, %eax\n"                                                                                      \
            "movq %rax, 512(%rsp)\nmovq %rax, 520(%rsp)\nmovq %rax, 528(%rsp)\nmovq %rax, 536(%rsp)\n"               \
            "movq %rax, 544(%rsp)\nmovq %rax, 552(%rsp)\nmovq %rax, 560(%rsp)\nmovq %rax, 568(%rsp)\n"               \
            "movl $-1, %eax\nmovl $-1, %edx\n"                                                                       \
            "xsave64 (%rsp)\n"                                                                                       \
            "jmp 2f\n"                                                                                               \
            "1:\n"                                                                                                   \
            "subq $512, %rsp\n"                                                                                      \
            "andq $-64, %rsp\n"                                                                                      \
            "fxsave64 (%rsp)\n"                                                                                      \
            "2:\n"                                                                                                   \
            "movq -24(%rbp), %rdx\n"                                                                                 \
            "subq $32, %rsp\n"                                                                                       \
            "call " RL_CC_SYM(name##_body) "\n"                                                                      \
            "addq $32, %rsp\n" keep "stmxcsr -80(%rbp)\n"                                                            \
            "movl " RL_CC_SYM(rl_coldcall_xsave_bytes) "(%rip), %eax\n"                                              \
            "testl %eax, %eax\n"                                                                                     \
            "jz 3f\n"                                                                                                \
            "movl $-1, %eax\nmovl $-1, %edx\n"                                                                       \
            "xrstor64 (%rsp)\n"                                                                                      \
            "jmp 4f\n"                                                                                               \
            "3:\n"                                                                                                   \
            "fxrstor64 (%rsp)\n"                                                                                     \
            "4:\nldmxcsr -80(%rbp)\n"                                                                                \
            "leaq -72(%rbp), %rsp\n"                                                                                 \
            "popq %r11\npopq %r10\npopq %r9\npopq %r8\npopq %rdi\npopq %rsi\npopq %rdx\npopq %rcx\npopq %rax\n"     \
            "popq %rbp\n" RL_CC_CFI(".cfi_def_cfa %rsp, 8") "ret\n" RL_CC_CFI(".cfi_endproc") RL_CC_TAIL(name))

/** @brief The entry of a cold call that returns nothing: every register comes back as it went in. */
#define RL_COLDCALL_ENTRY(name) RL_COLDCALL_ENTRY_(name, "", "")
/** @brief The entry of a cold call with a result in rax: every other register comes back as it went in. */
#define RL_COLDCALL_ENTRY_RET(name) RL_COLDCALL_ENTRY_(name, "movq %rax, -8(%rbp)\n", "")
/** @brief An integer-only prefix may return early or fall through, preserving the entry contract. */
#define RL_COLDCALL_ENTRY_RET_PREFIX(name, prefix) RL_COLDCALL_ENTRY_(name, "movq %rax, -8(%rbp)\n", prefix)

#else

#define RL_COLDCALL_BODY(name) name
#define RL_COLDCALL_BODY_ATTR

#endif

#endif
