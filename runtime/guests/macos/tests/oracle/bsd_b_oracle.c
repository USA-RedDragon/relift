/**
 * @file bsd_b_oracle.c
 * @brief Runs bsd_b_cases.h's scenarios against the Mac's own kernel: the calls are raw `svc #0x80` (arm64) or
 * `syscall` (x86_64) with the BSD number, so the expectations are checked against xnu itself. Build and run on a Mac:
 * cc -O1 -o bsd_b_oracle bsd_b_oracle.c && ./bsd_b_oracle (exit 0 when every expectation holds).
 */
#include "../bsd_b_cases.h"

#include <stdlib.h>
#include <unistd.h>

static int64_t raw(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = a0, x1 __asm__("x1") = a1, x2 __asm__("x2") = a2, x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4, x5 __asm__("x5") = a5, x16 __asm__("x16") = nr;
    uint64_t carry;
    __asm__ volatile("svc #0x80\n\tcset %1, cs" : "+r"(x0), "=r"(carry), "+r"(x1) : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16)
                     : "memory", "cc");
    return carry ? -(int64_t)x0 : (int64_t)x0;
#else
    uint64_t rax = 0x2000000u | nr, rdx = a2;
    uint8_t carry;
    register uint64_t r10 __asm__("r10") = a3, r8 __asm__("r8") = a4, r9 __asm__("r9") = a5;
    __asm__ volatile("syscall\n\tsetc %1" : "+a"(rax), "=r"(carry), "+d"(rdx) : "D"(a0), "S"(a1), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory", "cc");
    return carry ? -(int64_t)rax : (int64_t)rax;
#endif
}

static uint64_t trap(uint32_t nr, uint64_t a0)
{
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = a0, x16 __asm__("x16") = (uint64_t)-(int64_t)nr;
    __asm__ volatile("svc #0x80" : "+r"(x0) : "r"(x16) : "x1", "memory", "cc");
    return x0;
#else
    uint64_t rax = 0x1000000u | nr;
    __asm__ volatile("syscall" : "+a"(rax) : "D"(a0) : "rcx", "r11", "rdx", "memory", "cc");
    return rax;
#endif
}

static uint64_t mem(uint64_t n)
{
    void *p = calloc(1, (size_t)n + 16);
    return (uint64_t)(uintptr_t)p;
}

static void put(uint64_t at, const void *src, uint64_t n) { memcpy((void *)(uintptr_t)at, src, (size_t)n); }

static void get(void *dst, uint64_t at, uint64_t n) { memcpy(dst, (const void *)(uintptr_t)at, (size_t)n); }

int main(void)
{
    char dir[1024];
    const char *t = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/bsd_b_oracle.XXXXXX", t ? t : ".");
    if (!mkdtemp(dir))
        return 2;
    bt_env e = { raw, mem, put, get, dir, 0, true, trap };
    bt_at_calls(&e);
    bt_at_flags(&e);
    bt_proc(&e);
    rmdir(dir);
    printf("%s: %d failure(s)\n", e.failures ? "FAIL" : "ok", e.failures);
    return e.failures != 0;
}
