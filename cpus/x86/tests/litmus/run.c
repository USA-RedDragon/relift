/*
 * Host harness of the lifted litmus tests and kernels (bundle.sh makes the
 * rest): maps a 4 GiB guest window, loads the guest program's segments into
 * it, and runs lifted functions on host threads, each with its own rl_ctx
 * and stack, over the shared memory. No Linux guest layer: the functions are
 * leaves, and their return (to a sentinel address) ends the run.
 *
 *   run litmus [rounds]   outcome counts of each test, in the native
 *                         program's format, with FORBIDDEN on an outcome
 *                         x86-TSO does not allow
 *   run bench [reps]      nanoseconds of each kernel, best of reps
 *
 * Build flags: -DRL_X86_MO=0..3 (and -DRL_X86_MO_ALL) choose the lowering
 * of guest accesses (relift/x86/abi.h); -DRL_STR_MODE=0..2 the lowering of
 * REP MOVS (0: element by element, plain; 1: one fenced block copy; 2:
 * element by element, each ordered). kernels.c may be versioned by
 * loopver.py; RL_MT=0 in the environment then runs the plain loop bodies
 * (only correct while one thread runs: the four-thread mutex and the litmus
 * tests set the flag as clone would, except litmus under RL_MT=0, which
 * shows what a missing flag would do).
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <relift/x86/abi.h>

#include "fns.h"
#include "rounds.h"

#ifndef RL_STR_MODE
#define RL_STR_MODE 1
#endif

#define SENTINEL 0xDEAD0000u

static uint8_t *mem;

/** @brief The process-wide "more than one guest thread" flag of versioned loops (loopver.py); RL_MT=0 clears it. */
int rl_guest_mt = 1;

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *m)
{
    (void)m;
    if (c->pc != SENTINEL) {
        fprintf(stderr, "lifted code left for 0x%llx\n", (unsigned long long)c->pc);
        abort();
    }
    return 0;
}
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *m) { return rl_dispatch_miss(c, m); }
uint64_t rl_x86_preempt_resume(rl_ctx *c, uint8_t *m)
{
    (void)c; (void)m;
    fprintf(stderr, "preempted\n");
    abort();
}
uint64_t rl_x86_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc) { (void)c; (void)pc; return to; }
int rl_x86_trap(rl_ctx *c, uint8_t *m, uint32_t code) { (void)c; (void)m; fprintf(stderr, "trap %u\n", code); abort(); }
int rl_x86_guard_trap(rl_ctx *c, uint8_t *m, uint32_t code, uint64_t pc) { (void)c; (void)m; (void)pc; fprintf(stderr, "guard %u\n", code); abort(); }
int rl_undefined(rl_ctx *c, uint8_t *m, uint64_t pc, uint64_t insn) { (void)c; (void)m; (void)insn; fprintf(stderr, "undefined at 0x%llx\n", (unsigned long long)pc); abort(); }
uint64_t rl_counted_insns;
void rl_preempt(rl_ctx *c) { c->time.budget = INT64_MAX; }

static uint32_t str_n(uint8_t *m, uint32_t spec, uint32_t esi, uint32_t edi, uint32_t n, uint32_t df)
{
    unsigned kind = spec & 15u, size = (spec >> 8) & 15u;
    if (kind != 0 || df) {
        fprintf(stderr, "only forward MOVS\n");
        abort();
    }
#if RL_STR_MODE == 1
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memmove(m + edi, m + esi, (size_t)n * size);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#else
    for (uint32_t i = 0; i < n; i++) {
        uint32_t o = i * size;
#if RL_STR_MODE == 2
        rl_stlr(m, edi + o, size, rl_ldar(m, esi + o, size));
#else
        memcpy(m + edi + o, m + esi + o, size);
#endif
    }
#endif
    return n;
}

uint32_t rl_x86_str(uint8_t *m, uint32_t spec, uint32_t esi, uint32_t edi, uint32_t ecx, uint32_t eax, uint32_t df)
{
    (void)eax;
    return str_n(m, spec, esi, edi, (spec >> 4) & 15u ? ecx : 1, df);
}

uint32_t rl_x86_strv(uint8_t *m, uint32_t spec, uint32_t esi, uint32_t edi, uint32_t n, uint32_t eax, uint32_t df)
{
    (void)eax;
    str_n(m, spec, esi, edi, n, df);
    return 0;
}

static void load_guest(const char *path)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        perror(path);
        exit(2);
    }
    uint8_t *f = malloc((size_t)st.st_size);
    if (read(fd, f, (size_t)st.st_size) != st.st_size) {
        perror("read");
        exit(2);
    }
    close(fd);
    uint32_t phoff, phnum, phentsize;
    memcpy(&phoff, f + 28, 4);
    phentsize = (uint32_t)f[42] | (uint32_t)f[43] << 8;
    phnum = (uint32_t)f[44] | (uint32_t)f[45] << 8;
    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t *p = f + phoff + i * phentsize;
        uint32_t type, off, vaddr, filesz, memsz;
        memcpy(&type, p, 4);
        memcpy(&off, p + 4, 4);
        memcpy(&vaddr, p + 8, 4);
        memcpy(&filesz, p + 16, 4);
        memcpy(&memsz, p + 20, 4);
        if (type != 1)
            continue;
        memcpy(mem + vaddr, f + off, filesz);
        memset(mem + vaddr + filesz, 0, memsz - filesz);
    }
    free(f);
}

static uint32_t g32(uint32_t a) { uint32_t v; memcpy(&v, mem + a, 4); return v; }
static void s32(uint32_t a, uint32_t v) { memcpy(mem + a, &v, 4); }

struct job {
    rl_fn fn;
    uint32_t entry;
    unsigned slot;
};

static void *run_job(void *arg)
{
    struct job *j = arg;
    rl_ctx *c = aligned_alloc(64, (sizeof(rl_ctx) + 63) & ~(size_t)63);
    memset(c, 0, sizeof *c);
    c->time.budget = INT64_MAX;
    uint32_t esp = 0xF0000000u - j->slot * 0x100000u - 64;
    s32(esp, SENTINEL);
    c->r[4] = esp;
    c->pc = j->entry;
    j->fn(c, mem);
    free(c);
    return 0;
}

static void run_threads(unsigned n, const rl_fn *fn, const uint32_t *entry)
{
    pthread_t th[8];
    struct job jobs[8];
    for (unsigned i = 0; i < n; i++) {
        jobs[i] = (struct job){ fn[i], entry[i], i };
        pthread_create(&th[i], 0, run_job, &jobs[i]);
    }
    for (unsigned i = 0; i < n; i++)
        pthread_join(th[i], 0);
}

struct test {
    const char *name;
    unsigned n;
    rl_fn fn[4];
    uint32_t entry[4];
};

#define T2(name, a, b) { name, 2, { F_##a, F_##b }, { G_##a, G_##b } }

static const struct test tests[] = {
    T2("SB", sb_t0, sb_t1),
    T2("SB+mfences", sbf_t0, sbf_t1),
    T2("MP", mp_t0, mp_t1),
    T2("LB", lb_t0, lb_t1),
    { "IRIW", 4, { F_iriw_t0, F_iriw_t1, F_iriw_t2, F_iriw_t3 }, { G_iriw_t0, G_iriw_t1, G_iriw_t2, G_iriw_t3 } },
    T2("2+2W", w22_t0, w22_t1),
    T2("MPU", mpu_t0, mpu_t1),
    T2("MPX", mpx_t0, mpx_t1),
};

/** The data word of the unaligned MP tests (litmus.c). */
#define UVAL 0x04030201u

/** Whether round i of test k shows an outcome x86-TSO forbids. */
static int forbidden(unsigned k, uint32_t i)
{
    uint32_t a = g32(G_r0 + 4 * i), b = g32(G_r1 + 4 * i), cc = g32(G_r2 + 4 * i), d = g32(G_r3 + 4 * i);
    switch (k) {
    case 1: return a == 0 && b == 0;
    case 2: return a == 1 && b == 0;
    case 3: return a == 1 && b == 1;
    case 4: return a == 1 && b == 0 && cc == 1 && d == 0;
    case 5: return g32(G_x + 4 * i) == 1 && g32(G_y + 4 * i) == 1;
    case 6: return a == 1 && b != UVAL;
    case 7: return a == 1 && b == 0;
    default: return 0;
    }
}

static void outcome(unsigned k, uint32_t i, char *out)
{
    uint32_t a = g32(G_r0 + 4 * i), b = g32(G_r1 + 4 * i), cc = g32(G_r2 + 4 * i), d = g32(G_r3 + 4 * i);
    switch (k) {
    case 0: case 1: case 3: sprintf(out, "r0=%u r1=%u", a, b); break;
    case 2: sprintf(out, "r0(y)=%u r1(x)=%u", a, b); break;
    case 4: sprintf(out, "x,y=%u,%u y,x=%u,%u", a, b, cc, d); break;
    case 6: case 7: sprintf(out, "r0(f)=%u r1(d)=%08x", a, b); break;
    default: sprintf(out, "x=%u y=%u", g32(G_x + 4 * i), g32(G_y + 4 * i)); break;
    }
}

static int litmus(uint32_t rounds)
{
    int bad = 0;
    s32(G_lt_iter, rounds);
    for (unsigned k = 0; k < sizeof tests / sizeof tests[0]; k++) {
        const struct test *t = &tests[k];
        memset(mem + G_x, 0, 4 * (size_t)rounds);
        memset(mem + G_y, 0, 4 * (size_t)rounds);
        memset(mem + G_bar, 0, 20);
        memset(mem + G_ul, 0, 128 * (size_t)rounds);
        run_threads(t->n, t->fn, t->entry);
        char seen[16][40];
        unsigned count[16] = { 0 }, kinds = 0, nbad = 0, torn = 0;
        for (uint32_t i = 0; i < rounds; i++) {
            char o[40];
            outcome(k, i, o);
            nbad += (unsigned)forbidden(k, i);
            if (k >= 6) {
                uint32_t d = g32(G_r1 + 4 * i);
                torn += (unsigned)(d != 0 && d != UVAL);
            }
            unsigned m = 0;
            while (m < kinds && strcmp(seen[m], o))
                m++;
            if (m == kinds && kinds < 16)
                strcpy(seen[kinds++], o);
            count[m]++;
        }
        for (unsigned m = 0; m < kinds; m++)
            printf("%s %s %u\n", t->name, seen[m], count[m]);
        if (torn)
            printf("%s TORN %u\n", t->name, torn);
        if (nbad) {
            printf("%s FORBIDDEN %u\n", t->name, nbad);
            bad = 1;
        }
    }
    return bad;
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static double best(int reps, unsigned n, rl_fn fn, uint32_t entry)
{
    double b = 1e30;
    for (int r = 0; r < reps; r++) {
        rl_fn f[8];
        uint32_t e[8];
        for (unsigned i = 0; i < n; i++) {
            f[i] = fn;
            e[i] = entry;
        }
        double t0 = now();
        run_threads(n, f, e);
        double t = now() - t0;
        if (t < b)
            b = t;
    }
    return b;
}

static int bench(int reps)
{
    for (uint32_t i = 0; i < 16384; i++)
        s32(G_k_src + 4 * i, i * 2654435761u);
    s32(G_k_rounds, 2000);
    double copy = best(reps, 1, F_k_copy, G_k_copy);
    double rep = best(reps, 1, F_k_repmovs, G_k_repmovs);
    double hash = best(reps, 1, F_k_xxh32, G_k_xxh32);
    s32(G_k_lock_iter, 200000);
    s32(G_k_count, 0);
    double mu1 = best(reps, 1, F_k_mutex, G_k_mutex);
    s32(G_k_count, 0);
    int was = rl_guest_mt;
    rl_guest_mt = 1;
    double mu4 = best(reps, 4, F_k_mutex, G_k_mutex);
    rl_guest_mt = was;
    uint32_t count = g32(G_k_count);
    printf("copy_ns_per_KiB %.1f\n", copy / (2000.0 * 64));
    printf("repmovs_ns_per_KiB %.1f\n", rep / (2000.0 * 64));
    printf("xxh32_ns_per_KiB %.1f hash %08x\n", hash / (500.0 * 64), g32(G_k_hash));
    printf("mutex1_ns_per_op %.1f\n", mu1 / 200000.0);
    printf("mutex4_ns_per_op %.1f count %u (want %u)\n", mu4 / (4 * 200000.0), count, 4u * 200000u * (unsigned)reps);
    return 0;
}

int main(int argc, char **argv)
{
    int run_litmus = argc > 1 && !strcmp(argv[1], "litmus");
    uint32_t rounds = ITER;
    if (run_litmus && argc > 2) {
        const char *arg = argv[2];
        unsigned long parsed = strtoul(arg, NULL, 10);
        if (arg[strspn(arg, "0123456789")] || parsed == 0 || parsed > ITER) {
            fprintf(stderr, "rounds must be an integer from 1 to %u\n", ITER);
            return 2;
        }
        rounds = (uint32_t)parsed;
    }
    mem = mmap(NULL, (size_t)1 << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    const char *mt = getenv("RL_MT");
    if (mt)
        rl_guest_mt = atoi(mt);
    const char *dir = getenv("GUEST");
    load_guest(dir ? dir : "guest.elf");
    if (run_litmus)
        return litmus(rounds);
    if (argc > 1 && !strcmp(argv[1], "bench"))
        return bench(argc > 2 ? atoi(argv[2]) : 3);
    fprintf(stderr, "usage: run litmus [rounds] | bench [reps]\n");
    return 2;
}