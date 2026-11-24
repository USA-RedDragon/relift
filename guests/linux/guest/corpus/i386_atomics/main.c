/* LOCK-prefixed read-modify-write and XCHG on shared words from several threads: every total must be exact. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

enum { N = 4, ITER = 50000 };

static volatile uint32_t xadd_n, cmpxchg_n, inc_n, add_n, or_bits, spin, guarded;
static volatile uint64_t wide;
static volatile uint32_t start;

static void lock_xadd(volatile uint32_t *p, uint32_t v)
{
    __asm__ volatile("lock xaddl %0, %1" : "+r"(v), "+m"(*p) : : "memory", "cc");
}

static void lock_cmpxchg_inc(volatile uint32_t *p)
{
    uint32_t old = *p;
    for (;;) {
        uint32_t seen = old;
        __asm__ volatile("lock cmpxchgl %2, %1" : "+a"(seen), "+m"(*p) : "r"(old + 1) : "memory", "cc");
        if (seen == old)
            return;
        old = seen;
    }
}

static void lock_cmpxchg8b_inc(volatile uint64_t *p)
{
    uint64_t old = *p;
    for (;;) {
        uint64_t nv = old + 0x100000001ull;
        uint32_t lo = (uint32_t)old, hi = (uint32_t)(old >> 32);
        __asm__ volatile("lock cmpxchg8b %2"
                         : "+a"(lo), "+d"(hi), "+m"(*p)
                         : "b"((uint32_t)nv), "c"((uint32_t)(nv >> 32))
                         : "memory", "cc");
        uint64_t seen = (uint64_t)hi << 32 | lo;
        if (seen == old)
            return;
        old = seen;
    }
}

static void spin_lock(void)
{
    uint32_t v;
    do {
        v = 1;
        __asm__ volatile("xchgl %0, %1" : "+r"(v), "+m"(spin) : : "memory");
    } while (v);
}

static void spin_unlock(void) { __asm__ volatile("movl $0, %0" : "=m"(spin) : : "memory"); }

static void *body(void *arg)
{
    uint32_t id = (uint32_t)(uintptr_t)arg;
    lock_xadd(&start, 1);
    while (start < N)
        ;
    for (int i = 0; i < ITER; i++) {
        lock_xadd(&xadd_n, 1);
        lock_cmpxchg_inc(&cmpxchg_n);
        __asm__ volatile("lock incl %0" : "+m"(inc_n) : : "memory", "cc");
        __asm__ volatile("lock addl $3, %0" : "+m"(add_n) : : "memory", "cc");
        if (i < 8)
            __asm__ volatile("lock orl %1, %0" : "+m"(or_bits) : "r"(1u << (id * 8 + i)) : "memory", "cc");
        if (i % 8 == 0)
            lock_cmpxchg8b_inc(&wide);
        spin_lock();
        guarded = guarded + 1;
        spin_unlock();
    }
    return 0;
}

int main(void)
{
    pthread_t t[N];
    for (uintptr_t i = 0; i < N; i++)
        pthread_create(&t[i], NULL, body, (void *)i);
    for (int i = 0; i < N; i++)
        pthread_join(t[i], NULL);
    printf("xadd %u cmpxchg %u inc %u add %u or %08x cmpxchg8b %016llx xchg-lock %u\n", xadd_n, cmpxchg_n, inc_n, add_n,
           or_bits, (unsigned long long)wide, guarded);
    return 0;
}
