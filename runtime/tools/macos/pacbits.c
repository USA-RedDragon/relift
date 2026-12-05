#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/sysctl.h>

/* Which pointer bits the M2 puts a pointer authentication code in for user code, and whether data addresses ignore the
 * top byte: the address layout the macOS guest lifts for. */
int main(void)
{
    static int x;
    uint64_t p = (uint64_t)(uintptr_t)&x, mod = 0x1234, s, or_all = 0;
    for (uint64_t m = 0; m < 64; m++) {
        __asm__ volatile("pacda %0, %1" : "=r"(s) : "r"(m * 0x9e3779b97f4a7c15ull), "0"(p));
        or_all |= s ^ p;
    }
    __asm__ volatile("pacda %0, %1" : "=r"(s) : "r"(mod), "0"(p));
    printf("pointer 0x%llx signed 0x%llx\n", (unsigned long long)p, (unsigned long long)s);
    printf("pac bits (union of 64 signings) 0x%016llx\n", (unsigned long long)or_all);
    uint64_t ia = 0, f = (uint64_t)(uintptr_t)&main;
    for (uint64_t m = 0; m < 64; m++) {
        __asm__ volatile("pacia %0, %1" : "=r"(s) : "r"(m * 0x9e3779b97f4a7c15ull), "0"(f));
        ia |= s ^ f;
    }
    printf("instruction-key pac bits (union of 64 signings) 0x%016llx\n", (unsigned long long)ia);
    uint64_t tagged = p | (0x5aull << 56);
    int v = 7;
    x = 42;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(tagged) : "memory");
    printf("load through top-byte-tagged pointer: %d\n", v);
    return 0;
}
