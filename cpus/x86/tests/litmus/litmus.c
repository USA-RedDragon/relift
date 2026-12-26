/*
 * x86-TSO litmus tests (Owens, Sarkar, Sewell, "A better x86 memory model:
 * x86-TSO", 2009) and three measurement kernels, as one i386 or x86-64
 * Linux program. Natively it gives the outcome sets this CPU allows; the
 * thread and kernel functions are leaf functions without arguments, so a
 * host harness can run their lifted bodies on host threads over the same
 * memory image (run.c).
 *
 * Each test runs ITER rounds on fresh words (x[i], y[i]); a round starts
 * at a barrier of LOCK XADD and a spin, and every thread writes its
 * registers to its own result arrays. Built with -O2 and volatile accesses,
 * so every guest load and store is one instruction in program order.
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rounds.h"
#define V volatile

V uint32_t lt_iter = ITER;
V uint32_t bar[5];
V uint32_t x[ITER], y[ITER];
V uint32_t r0[ITER], r1[ITER], r2[ITER], r3[ITER];

static void lock_xadd(V uint32_t *p, uint32_t v)
{
    __asm__ volatile("lock xaddl %0, %1" : "+r"(v), "+m"(*p) : : "memory", "cc");
}

static void fence(void)
{
#if defined(__x86_64__)
    __asm__ volatile("lock orl $0, (%%rsp)" : : : "memory", "cc");
#else
    __asm__ volatile("lock orl $0, (%%esp)" : : : "memory", "cc");
#endif
}

/** The round barrier of `n` threads: round i waits until all n arrived. */
static void wait_round(unsigned slot, uint32_t n, uint32_t i)
{
    lock_xadd(&bar[slot], 1);
    while (bar[slot] < n * (i + 1))
        ;
}

#define BODY(name, slot, n, code)                       \
    void name(void)                                     \
    {                                                   \
        uint32_t k = lt_iter;                           \
        for (uint32_t i = 0; i < k; i++) {              \
            wait_round(slot, n, i);                     \
            code;                                       \
        }                                               \
    }

BODY(sb_t0, 0, 2, { x[i] = 1; r0[i] = y[i]; })
BODY(sb_t1, 0, 2, { y[i] = 1; r1[i] = x[i]; })
BODY(sbf_t0, 0, 2, { x[i] = 1; fence(); r0[i] = y[i]; })
BODY(sbf_t1, 0, 2, { y[i] = 1; fence(); r1[i] = x[i]; })
BODY(mp_t0, 0, 2, { x[i] = 1; y[i] = 1; })
BODY(mp_t1, 0, 2, { r0[i] = y[i]; r1[i] = x[i]; })
BODY(lb_t0, 0, 2, { r0[i] = x[i]; y[i] = 1; })
BODY(lb_t1, 0, 2, { r1[i] = y[i]; x[i] = 1; })
BODY(iriw_t0, 0, 4, { x[i] = 1; })
BODY(iriw_t1, 0, 4, { y[i] = 1; })
BODY(iriw_t2, 0, 4, { r0[i] = x[i]; r1[i] = y[i]; })
BODY(iriw_t3, 0, 4, { r2[i] = y[i]; r3[i] = x[i]; })
BODY(w22_t0, 0, 2, { x[i] = 1; y[i] = 2; })
BODY(w22_t1, 0, 2, { y[i] = 1; x[i] = 2; })

/**
 * MP on unaligned words: round i's flag is the word at byte 1 of a 64-byte
 * line, the data the word at byte 9 of the same line (MPU: x86 keeps both
 * accesses atomic and ordered, so r0=1 with any r1 but UVAL is forbidden)
 * or the word at byte 62, which crosses into the next line (MPX: not atomic
 * on x86 either, so a torn r1 is recorded, not forbidden).
 */
#define UVAL 0x04030201u
/** The lines of the unaligned MP tests, one per round. */
V uint8_t ul[ITER][128] __attribute__((aligned(64)));
#define UF(i) (*(V uint32_t *)&ul[i][1])
#define UD(i) (*(V uint32_t *)&ul[i][9])
#define UX(i) (*(V uint32_t *)&ul[i][62])
BODY(mpu_t0, 0, 2, { UD(i) = UVAL; UF(i) = 1; })
BODY(mpu_t1, 0, 2, { r0[i] = UF(i); r1[i] = UD(i); })
BODY(mpx_t0, 0, 2, { UX(i) = UVAL; UF(i) = 1; })
BODY(mpx_t1, 0, 2, { r0[i] = UF(i); r1[i] = UX(i); })

/* Kernels. */
#define BUF (64 * 1024)
V uint32_t k_src[BUF / 4], k_dst[BUF / 4];
V uint32_t k_rounds = 2000;
V uint32_t k_hash;
V uint32_t k_lock, k_count, k_fields[4];
V uint32_t k_lock_iter = 200000;

/** A word copy of BUF bytes, k_rounds times. */
void k_copy(void)
{
    for (uint32_t r = 0; r < k_rounds; r++)
        for (uint32_t i = 0; i < BUF / 4; i++)
            k_dst[i] = k_src[i];
}

/** REP MOVSD of BUF bytes, k_rounds times. */
void k_repmovs(void)
{
    for (uint32_t r = 0; r < k_rounds; r++) {
        void *d = (void *)k_dst, *s = (void *)k_src;
        uint32_t n = BUF / 4;
        __asm__ volatile("rep movsl" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    }
}

static inline uint32_t rotl(uint32_t v, int s) { return v << s | v >> (32 - s); }

/** xxHash32 of the BUF bytes of k_src (non-volatile reads), k_rounds / 4 times. */
void k_xxh32(void)
{
    const uint32_t P1 = 2654435761u, P2 = 2246822519u, P3 = 3266489917u;
    uint32_t h = 0;
    for (uint32_t r = 0; r < k_rounds / 4; r++) {
        const uint32_t *p = (const uint32_t *)k_src;
        uint32_t v1 = r + P1 + P2, v2 = r + P2, v3 = r, v4 = r - P1;
        for (uint32_t i = 0; i < BUF / 4; i += 4) {
            v1 = rotl(v1 + p[i] * P2, 13) * P1;
            v2 = rotl(v2 + p[i + 1] * P2, 13) * P1;
            v3 = rotl(v3 + p[i + 2] * P2, 13) * P1;
            v4 = rotl(v4 + p[i + 3] * P2, 13) * P1;
        }
        uint32_t t = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18) + BUF;
        t ^= t >> 15;
        t *= P2;
        t ^= t >> 13;
        t *= P3;
        h ^= t ^ (t >> 16);
    }
    k_hash = h;
}

/** A test-and-test-and-set XCHG spin lock around a small critical section, k_lock_iter times. */
void k_mutex(void)
{
    for (uint32_t i = 0; i < k_lock_iter; i++) {
        for (;;) {
            uint32_t v = 1;
            __asm__ volatile("xchgl %0, %1" : "+r"(v), "+m"(k_lock) : : "memory");
            if (!v)
                break;
            while (k_lock)
                ;
        }
        k_count = k_count + 1;
        k_fields[0] = k_fields[0] + i;
        k_fields[1] = k_fields[0] ^ k_fields[2];
        k_fields[2] = k_fields[1] + 1;
        __asm__ volatile("movl $0, %0" : "=m"(k_lock) : : "memory");
    }
}

typedef void (*body)(void);
struct test {
    const char *name;
    unsigned n;
    body t[4];
};

static const struct test tests[] = {
    { "SB", 2, { sb_t0, sb_t1 } },
    { "SB+mfences", 2, { sbf_t0, sbf_t1 } },
    { "MP", 2, { mp_t0, mp_t1 } },
    { "LB", 2, { lb_t0, lb_t1 } },
    { "IRIW", 4, { iriw_t0, iriw_t1, iriw_t2, iriw_t3 } },
    { "2+2W", 2, { w22_t0, w22_t1 } },
    { "MPU", 2, { mpu_t0, mpu_t1 } },
    { "MPX", 2, { mpx_t0, mpx_t1 } },
};

static void *run_body(void *f)
{
    ((body)f)();
    return 0;
}

/** The outcome of round i of test k, as text. */
static void outcome(unsigned k, uint32_t i, char *out)
{
    switch (k) {
    case 0: case 1: sprintf(out, "r0=%u r1=%u", r0[i], r1[i]); break;
    case 2: sprintf(out, "r0(y)=%u r1(x)=%u", r0[i], r1[i]); break;
    case 3: sprintf(out, "r0=%u r1=%u", r0[i], r1[i]); break;
    case 4: sprintf(out, "x,y=%u,%u y,x=%u,%u", r0[i], r1[i], r2[i], r3[i]); break;
    case 6: case 7: sprintf(out, "r0(f)=%u r1(d)=%08x", r0[i], r1[i]); break;
    default: sprintf(out, "x=%u y=%u", x[i], y[i]); break;
    }
}

int main(void)
{
    for (unsigned k = 0; k < sizeof tests / sizeof tests[0]; k++) {
        const struct test *t = &tests[k];
        memset((void *)x, 0, sizeof x);
        memset((void *)y, 0, sizeof y);
        memset((void *)bar, 0, sizeof bar);
        memset((void *)ul, 0, sizeof ul);
        pthread_t th[4];
        for (unsigned j = 0; j < t->n; j++)
            pthread_create(&th[j], 0, run_body, (void *)t->t[j]);
        for (unsigned j = 0; j < t->n; j++)
            pthread_join(th[j], 0);
        char seen[16][40];
        unsigned count[16] = { 0 }, kinds = 0;
        for (uint32_t i = 0; i < ITER; i++) {
            char o[40];
            outcome(k, i, o);
            unsigned m = 0;
            while (m < kinds && strcmp(seen[m], o))
                m++;
            if (m == kinds && kinds < 16)
                strcpy(seen[kinds++], o);
            count[m]++;
        }
        for (unsigned m = 0; m < kinds; m++)
            printf("%s %s %u\n", t->name, seen[m], count[m]);
    }
    return 0;
}