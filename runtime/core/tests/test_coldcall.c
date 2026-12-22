/**
 * @file test_coldcall.c
 * @brief The RL_COLD_CALL promise (relift/abi_core.h, core/coldcall.h):
 * rl_preempt keeps every register of its caller, the whole vector state
 * included, whatever the preemption hook does to it.
 *
 * Lifted code holds values in vector registers across a preemption point
 * (one lifted program kept a frame's saved x19-x22 in ymm0 there). A hook that
 * runs AVX code and ends with vzeroupper, as libc's routines do, must not
 * reach them. Each test calls rl_preempt the way lifted code does, from
 * assembly with patterns in the registers, and reads the registers back.
 */
#include "runner.h"

#include <relift/abi_core.h>
#include <relift/coldcall.h>
#include <relift/host_x86.h>

#include "core.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(__x86_64__) && defined(__GNUC__)

static int g_hook_runs;

/** @brief A preemption hook that wipes the vector state: vzeroall, and with AVX-512 the high ZMM and mask registers. */
static void wipe_hook(rl_ctx *c)
{
    (void)c;
    g_hook_runs++;
    __asm__ volatile("vzeroall" ::: "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9",
                     "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
    if (rl_x86_vector_features() & RL_X86_AVX512F)
        __asm__ volatile(".rept 16\n"
                         "vpxord %%zmm16, %%zmm16, %%zmm16\n"
                         ".endr\n"
                         "vpxord %%zmm17, %%zmm17, %%zmm17\nvpxord %%zmm23, %%zmm23, %%zmm23\n"
                         "vpxord %%zmm31, %%zmm31, %%zmm31\n"
                         "kxorw %%k1, %%k1, %%k1\nkxorw %%k7, %%k7, %%k7\n" ::
                             : "memory");
    __asm__ volatile("vzeroupper");
}

/** @brief The bytes a test puts in register i: distinct in every byte of every register. */
static void pattern(uint8_t *p, size_t n, unsigned i)
{
    for (size_t k = 0; k < n; k++)
        p[k] = (uint8_t)(0x11 * (i + 1) + 7 * k + 1);
}

/**
 * @brief Loads ymm0-15 from in (16 x 32 bytes) and rcx, rdx, rsi, r8, r9, r10 from gin, calls rl_preempt(c) as lifted
 * code does (preserve_all: nothing saved around it), and stores the registers to out and gout.
 */
static void call_with_ymm(rl_ctx *c, const uint8_t *in, uint8_t *out, const uint64_t gin[6], uint64_t gout[6])
{
    __asm__ volatile("vmovdqu 0(%[in]), %%ymm0\nvmovdqu 32(%[in]), %%ymm1\nvmovdqu 64(%[in]), %%ymm2\n"
                     "vmovdqu 96(%[in]), %%ymm3\nvmovdqu 128(%[in]), %%ymm4\nvmovdqu 160(%[in]), %%ymm5\n"
                     "vmovdqu 192(%[in]), %%ymm6\nvmovdqu 224(%[in]), %%ymm7\nvmovdqu 256(%[in]), %%ymm8\n"
                     "vmovdqu 288(%[in]), %%ymm9\nvmovdqu 320(%[in]), %%ymm10\nvmovdqu 352(%[in]), %%ymm11\n"
                     "vmovdqu 384(%[in]), %%ymm12\nvmovdqu 416(%[in]), %%ymm13\nvmovdqu 448(%[in]), %%ymm14\n"
                     "vmovdqu 480(%[in]), %%ymm15\n"
                     "movq %[c], %%rdi\n"
                     "subq $128, %%rsp\n"
                     "pushq %[out]\npushq %[gout]\n"
                     "movq 8(%[gin]), %%rdx\nmovq 16(%[gin]), %%rsi\nmovq 24(%[gin]), %%r8\n"
                     "movq 32(%[gin]), %%r9\nmovq 40(%[gin]), %%r10\nmovq 0(%[gin]), %%rcx\n"
                     "call " RL_CC_SYM(rl_preempt) "\n"
                     "popq %%rax\n"
                     "movq %%rcx, 0(%%rax)\nmovq %%rdx, 8(%%rax)\nmovq %%rsi, 16(%%rax)\nmovq %%r8, 24(%%rax)\n"
                     "movq %%r9, 32(%%rax)\nmovq %%r10, 40(%%rax)\n"
                     "popq %%rax\n"
                     "vmovdqu %%ymm0, 0(%%rax)\nvmovdqu %%ymm1, 32(%%rax)\nvmovdqu %%ymm2, 64(%%rax)\n"
                     "vmovdqu %%ymm3, 96(%%rax)\nvmovdqu %%ymm4, 128(%%rax)\nvmovdqu %%ymm5, 160(%%rax)\n"
                     "vmovdqu %%ymm6, 192(%%rax)\nvmovdqu %%ymm7, 224(%%rax)\nvmovdqu %%ymm8, 256(%%rax)\n"
                     "vmovdqu %%ymm9, 288(%%rax)\nvmovdqu %%ymm10, 320(%%rax)\nvmovdqu %%ymm11, 352(%%rax)\n"
                     "vmovdqu %%ymm12, 384(%%rax)\nvmovdqu %%ymm13, 416(%%rax)\nvmovdqu %%ymm14, 448(%%rax)\n"
                     "vmovdqu %%ymm15, 480(%%rax)\n"
                     "addq $128, %%rsp\n"
                     "vzeroupper\n"
                     :
                     : [c] "m"(c), [in] "b"(in), [out] "r"(out), [gin] "r"(gin), [gout] "r"(gout)
                     : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3",
                       "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
                       "xmm15", "memory", "cc");
}

TEST(coldcall_rl_preempt_keeps_every_ymm_register_and_argument_register)
{
    if (!(rl_x86_vector_features() & RL_X86_AVX)) {
        printf("    (no AVX on this host: skipped)\n");
        return;
    }
    static uint8_t in[16 * 32], out[16 * 32];
    for (unsigned i = 0; i < 16; i++)
        pattern(in + 32 * i, 32, i);
    memset(out, 0, sizeof out);
    uint64_t gin[6] = { 0x1111222233334444ull, 0x5555666677778888ull, 0x99990000aaaabbbbull,
                        0xccccddddeeeeffffull, 0x0123456789abcdefull, 0xfedcba9876543210ull };
    uint64_t gout[6] = { 0 };
    uint64_t dummy[16] = { 0 };
    g_hook_runs = 0;
    rl_set_preempt_hook(wipe_hook);
    call_with_ymm((rl_ctx *)(void *)dummy, in, out, gin, gout);
    rl_set_preempt_hook(NULL);
    CHECK(g_hook_runs == 1);
    for (unsigned i = 0; i < 16; i++) {
        CHECK(memcmp(in + 32 * i, out + 32 * i, 16) == 0);
        CHECK(memcmp(in + 32 * i + 16, out + 32 * i + 16, 16) == 0);
    }
    for (unsigned i = 0; i < 6; i++)
        CHECK(gin[i] == gout[i]);
}

/** @brief Loads zmm16-31 and k1-k7 from in and kin, calls rl_preempt(c) and stores them to out and kout. */
static void call_with_zmm(rl_ctx *c, const uint8_t *in, uint8_t *out, const uint16_t *kin, uint16_t *kout)
{
    __asm__ volatile(".irp r,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
                     "vmovdqu64 (\\r-16)*64(%[in]), %%zmm\\r\n"
                     ".endr\n"
                     ".irp k,1,2,3,4,5,6,7\n"
                     "kmovw (\\k-1)*2(%[kin]), %%k\\k\n"
                     ".endr\n"
                     "movq %[c], %%rdi\n"
                     "subq $128, %%rsp\n"
                     "pushq %[out]\npushq %[kout]\n"
                     "call " RL_CC_SYM(rl_preempt) "\n"
                     "popq %%rax\n"
                     ".irp k,1,2,3,4,5,6,7\n"
                     "kmovw %%k\\k, (\\k-1)*2(%%rax)\n"
                     ".endr\n"
                     "popq %%rax\n"
                     ".irp r,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
                     "vmovdqu64 %%zmm\\r, (\\r-16)*64(%%rax)\n"
                     ".endr\n"
                     "addq $128, %%rsp\n"
                     "vzeroupper\n"
                     :
                     : [c] "m"(c), [in] "b"(in), [out] "r"(out), [kin] "r"(kin), [kout] "r"(kout)
                     : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "cc");
}

TEST(coldcall_rl_preempt_keeps_the_avx512_registers)
{
    if (!(rl_x86_vector_features() & RL_X86_AVX512F)) {
        printf("    (no AVX-512 on this host: skipped)\n");
        return;
    }
    static uint8_t in[16 * 64], out[16 * 64];
    for (unsigned i = 0; i < 16; i++)
        pattern(in + 64 * i, 64, i + 16);
    memset(out, 0, sizeof out);
    uint16_t kin[7] = { 0x1234, 0x2345, 0x3456, 0x4567, 0x5678, 0x6789, 0x789a }, kout[7] = { 0 };
    uint64_t dummy[16] = { 0 };
    g_hook_runs = 0;
    rl_set_preempt_hook(wipe_hook);
    call_with_zmm((rl_ctx *)(void *)dummy, in, out, kin, kout);
    rl_set_preempt_hook(NULL);
    CHECK(g_hook_runs == 1);
    for (unsigned i = 0; i < 16; i++)
        CHECK(memcmp(in + 64 * i, out + 64 * i, 64) == 0);
    for (unsigned i = 0; i < 7; i++)
        CHECK(kin[i] == kout[i]);
}

#ifndef RL_COLDCALL_ENTRY_RET_PREFIX
#define RL_COLDCALL_ENTRY_RET_PREFIX(name, prefix) RL_COLDCALL_ENTRY_RET(name)
#endif

static unsigned prefix_body_calls;

RL_COLDCALL_BODY_ATTR uint64_t rl_coldcall_test_prefix_body(uint64_t mode);
RL_COLDCALL_BODY_ATTR uint64_t rl_coldcall_test_prefix_body(uint64_t mode)
{
    (void)mode;
    prefix_body_calls++;
    return 99;
}

#if defined(_WIN32)
#define PREFIX_TEST_ARG "%rcx"
#else
#define PREFIX_TEST_ARG "%rdi"
#endif

RL_COLDCALL_ENTRY_RET_PREFIX(rl_coldcall_test_prefix, "cmpq $1, " PREFIX_TEST_ARG "\n"
                                                      "jne 9f\nmovl $42, %eax\nret\n9:\n");

extern uint64_t rl_coldcall_test_prefix(uint64_t mode);

TEST(coldcall_prefix_can_return_without_entering_the_body)
{
    prefix_body_calls = 0;
    CHECK(rl_coldcall_test_prefix(1) == 42);
    CHECK(prefix_body_calls == 0);
    CHECK(rl_coldcall_test_prefix(0) == 99);
    CHECK(prefix_body_calls == 1);
}

#endif
