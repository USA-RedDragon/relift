/*
 * Whether this arm64 host's LDAPR, LDAR and STLR take an address that is
 * not naturally aligned: inside one 16-byte block (FEAT_LSE2 with
 * SCTLR_ELx.nAA set lets them) and across one (always an alignment fault).
 */
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>

static sigjmp_buf back;

static void on_fault(int sig)
{
    siglongjmp(back, sig);
}

static _Alignas(64) uint8_t buf[64];

static int try(const char *what, int kind, unsigned off)
{
    volatile uint32_t v = 0;
    uint8_t *p = buf + off;
    int sig = sigsetjmp(back, 1);
    if (sig == 0) {
        if (kind == 0)
            __asm__ volatile("ldapr %w0, [%1]" : "=r"(v) : "r"(p) : "memory");
        else if (kind == 1)
            __asm__ volatile("ldar %w0, [%1]" : "=r"(v) : "r"(p) : "memory");
        else
            __asm__ volatile("stlr %w0, [%1]" : : "r"(v), "r"(p) : "memory");
    }
    printf("%s at offset %u: %s\n", what, off, sig == 0 ? "ok" : sig == SIGBUS ? "SIGBUS" : "SIGSEGV");
    return sig;
}

int main(void)
{
    signal(SIGBUS, on_fault);
    signal(SIGSEGV, on_fault);
    const char *names[] = { "ldapr", "ldar", "stlr" };
    for (int k = 0; k < 3; k++) {
        try(names[k], k, 0);
        try(names[k], k, 1);
        try(names[k], k, 14);
    }
    return 0;
}
