/**
 * @file test_fp_cold_regs.c
 * @brief The FP slow paths lifted code calls with preserve_all (RL_FP_COLD:
 * rl_fp32_add_cold and its siblings) keep every register but the result,
 * YMM upper halves included (relift/coldcall.h). A C body ends with
 * vzeroupper, so before the entries these came back with bits 255:128 of
 * every YMM register zeroed.
 */
#include "runner.h"

#include <relift/arm64/abi.h>
#include <relift/coldcall.h>
#include <relift/host_x86.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__x86_64__) && defined(__GNUC__)

TEST(fp_cold_keeps_ymm_registers_and_returns_its_result)
{
    if (!(rl_x86_vector_features() & RL_X86_AVX)) {
        printf("    (no AVX on this host: skipped)\n");
        return;
    }
    static uint8_t in[16 * 32], out[16 * 32];
    for (unsigned i = 0; i < sizeof in; i++)
        in[i] = (uint8_t)(i * 13 + 5);
    memset(out, 0, sizeof out);
    uint64_t res = 0, keep_rcx = 0;
    /* 1.5f + 2.25f: a NaN-free sum, so the result is 3.75f (0x40700000). */
    __asm__ volatile("movq $0x0123456789abcdef, %%rcx\n"
                     ".irp r,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
                     "vmovdqu \\r*32(%[in]), %%ymm\\r\n"
                     ".endr\n"
                     "subq $128, %%rsp\n"
                     "pushq %[out]\n"
                     "subq $8, %%rsp\n"
                     "movl $0x3fc00000, %%edi\n"
                     "movl $0x40100000, %%esi\n"
                     "call " RL_CC_SYM(rl_fp32_add_cold) "\n"
                     "addq $8, %%rsp\n"
                     "popq %%rdx\n"
                     ".irp r,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
                     "vmovdqu %%ymm\\r, \\r*32(%%rdx)\n"
                     ".endr\n"
                     "addq $128, %%rsp\n"
                     "vzeroupper\n"
                     "movq %%rax, %[res]\n"
                     "movq %%rcx, %[rcx]\n"
                     : [res] "=m"(res), [rcx] "=m"(keep_rcx)
                     : [in] "b"(in), [out] "r"(out)
                     : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3",
                       "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
                       "xmm15", "memory", "cc");
    CHECK((uint32_t)res == 0x40700000u);
    CHECK(keep_rcx == 0x0123456789abcdefull);
    CHECK(memcmp(in, out, sizeof in) == 0);
}

#endif
