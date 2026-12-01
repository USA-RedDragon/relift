/**
 * @file dirty.c
 * @brief Write marks (relift/abi_core.h, RL_DIRTY_SHIFT): the runtime's own marks and the collector.
 *
 * The table is a byte per guest page below the space (vm.c reserves it): 0 unwritten, 1 written (the only value a
 * writer stores), 2 reported once and owed one more report (RL_DIRTY_LINGER). A scan reads it eight marks at a time
 * and clears each set mark with its own exchange, so a mark set between the read and the clear is never lost. A
 * writer always stores its mark, never skips it when it reads as set: a take orders only the data stored before the
 * mark it read.
 */
#include "core.h"

#if defined(__linux__)
#include <linux/membarrier.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

/** @brief Eight marks read at once. */
typedef uint64_t __attribute__((may_alias)) mark_word;

/** @brief The table rl_dirty_mark writes, and its guest pages: those of the space made last with marks. */
static uint8_t *g_table;
static uint64_t g_pages;

/** @brief The collector's rule (enum rl_dirty_rule), chosen once by the first space with marks; -1 before. */
static int g_rule = -1;
/** @brief Whether a take since the last rl_dirty_sync cleared a mark (RL_DIRTY_BARRIER). */
static bool g_taken;

#if defined(__linux__)
static int membarrier(int cmd) { return (int)syscall(__NR_membarrier, cmd, 0u, 0); }
#endif

/** @brief The rule this host can use: barrier-free release marks on x86-64, else a working process barrier, else linger. */
static int host_rule(void)
{
#if defined(__aarch64__) && defined(__linux__)
    if (membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED) == 0 && membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED) == 0)
        return RL_DIRTY_BARRIER;
    return RL_DIRTY_LINGER;
#elif defined(__aarch64__)
    return RL_DIRTY_LINGER;
#else
    return RL_DIRTY_ORDERED;
#endif
}

static const char *rule_name(int r)
{
    switch (r) {
    case RL_DIRTY_ORDERED:
        return "release marks";
    case RL_DIRTY_BARRIER:
        return "relaxed marks and a process barrier after each take";
    default:
        return "relaxed marks, each page reported by two takes";
    }
}

int rl_dirty_rule(void) { return __atomic_load_n(&g_rule, __ATOMIC_RELAXED); }

int rl_dirty_test_rule(int rule)
{
    int was = __atomic_load_n(&g_rule, __ATOMIC_RELAXED);
#if defined(__linux__)
    if (rule == RL_DIRTY_BARRIER && membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED) != 0)
        rule = RL_DIRTY_LINGER;
#endif
    __atomic_store_n(&g_rule, rule, __ATOMIC_RELAXED);
    return was;
}

void rl_dirty_sync(void)
{
    if (__atomic_load_n(&g_rule, __ATOMIC_RELAXED) != RL_DIRTY_BARRIER || !g_taken)
        return;
    g_taken = false;
#if defined(__linux__)
    if (membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED) == 0)
        return;
    rl_log(RL_LOG_ERROR, "dirty", "membarrier failed after it worked: write marks now use %s",
           rule_name(RL_DIRTY_LINGER));
#endif
    __atomic_store_n(&g_rule, RL_DIRTY_LINGER, __ATOMIC_RELAXED);
}

void rl_dirty_attach(uint8_t *table, uint64_t pages)
{
    if (__atomic_load_n(&g_rule, __ATOMIC_RELAXED) < 0) {
        int r = host_rule();
        __atomic_store_n(&g_rule, r, __ATOMIC_RELAXED);
        rl_log(RL_LOG_INFO, "dirty", "write marks: %s", rule_name(r));
    }
    __atomic_store_n(&g_pages, pages, __ATOMIC_RELAXED);
    __atomic_store_n(&g_table, table, __ATOMIC_RELEASE);
}

void rl_dirty_detach(const uint8_t *table)
{
    uint8_t *t = (uint8_t *)table;
    __atomic_compare_exchange_n(&g_table, &t, NULL, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

/** @brief Sets the marks of guest [addr, addr + size) in table t of pages marks. */
static void mark_in(uint8_t *t, uint64_t pages, uint64_t addr, uint64_t size)
{
    if (!t || !size)
        return;
    uint64_t p = addr >> RL_DIRTY_SHIFT, e = (addr + size - 1u) >> RL_DIRTY_SHIFT;
    if (p >= pages)
        return;
    if (e < p || e >= pages)
        e = pages - 1u;
    for (; p <= e; p++)
        __atomic_store_n(&t[p], (uint8_t)1, __ATOMIC_RELEASE);
}

void rl_dirty_mark(uint64_t addr, uint64_t size)
{
    uint8_t *t = __atomic_load_n(&g_table, __ATOMIC_ACQUIRE);
    mark_in(t, t ? __atomic_load_n(&g_pages, __ATOMIC_RELAXED) : 0, addr, size);
}

void rl_dirty_mark_vm(const rl_vm *vm, uint64_t addr, uint64_t size)
{
    mark_in(vm->dirty, vm->size >> RL_DIRTY_SHIFT, addr, size);
}

/** @brief The pages [*p0, *p1] of the marks guest [lo, hi) touches inside vm; false when none. */
static bool page_span(const rl_vm *vm, uint64_t lo, uint64_t hi, uint64_t *p0, uint64_t *p1)
{
    if (!vm->dirty || lo >= hi || lo >= vm->size)
        return false;
    if (hi > vm->size)
        hi = vm->size;
    *p0 = lo >> RL_DIRTY_SHIFT;
    *p1 = (hi - 1u) >> RL_DIRTY_SHIFT;
    return true;
}

/** @brief Adds page p to the runs; false when out is full and p does not extend the last run. */
static bool add_page(rl_dirty_run *out, size_t max, size_t *n, uint64_t p)
{
    uint64_t a = p << RL_DIRTY_SHIFT;
    if (*n && out[*n - 1u].addr + out[*n - 1u].size == a) {
        out[*n - 1u].size += RL_DIRTY_PAGE;
        return true;
    }
    if (*n == max)
        return false;
    out[(*n)++] = (rl_dirty_run){ a, RL_DIRTY_PAGE };
    return true;
}

/**
 * @brief Takes the mark of page p when set; false when it is set and out has no room for it (left set). Under
 * RL_DIRTY_LINGER a written page becomes owed (2) rather than clear, and an owed page clears unless a writer marked
 * it again meanwhile (then it stays written, owed again by the next take).
 */
static bool take_one(uint8_t *t, uint64_t p, int rule, rl_dirty_run *out, size_t max, size_t *n)
{
    if (!__atomic_load_n(&t[p], __ATOMIC_RELAXED))
        return true;
    if (*n == max && !(out[*n - 1u].addr + out[*n - 1u].size == p << RL_DIRTY_SHIFT))
        return false;
    if (rule == RL_DIRTY_LINGER) {
        uint8_t owed = 2;
        if (__atomic_exchange_n(&t[p], owed, __ATOMIC_ACQUIRE) == owed)
            __atomic_compare_exchange_n(&t[p], &owed, (uint8_t)0, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        add_page(out, max, n, p);
        return true;
    }
    if (__atomic_exchange_n(&t[p], (uint8_t)0, __ATOMIC_ACQUIRE))
        add_page(out, max, n, p);
    return true;
}

size_t rl_dirty_take(rl_vm *vm, uint64_t lo, uint64_t hi, rl_dirty_run *out, size_t max, uint64_t *next)
{
    uint64_t p0, p1;
    size_t n = 0;
    if (next)
        *next = hi;
    if (!max || !page_span(vm, lo, hi, &p0, &p1))
        return 0;
    uint8_t *t = vm->dirty;
    int rule = __atomic_load_n(&g_rule, __ATOMIC_RELAXED);
    uint64_t p = p0;
    for (; p <= p1; p++) {
        if (!(p & 7u) && p + 7u <= p1) {
            if (!__atomic_load_n((const mark_word *)(const void *)(t + p), __ATOMIC_RELAXED)) {
                p += 7u;
                continue;
            }
            uint64_t e = p + 7u;
            for (; p <= e; p++)
                if (!take_one(t, p, rule, out, max, &n))
                    goto full;
            p--;
            continue;
        }
        if (!take_one(t, p, rule, out, max, &n))
            goto full;
    }
    if (n)
        g_taken = true;
    return n;
full:
    if (n)
        g_taken = true;
    if (next)
        *next = p << RL_DIRTY_SHIFT > lo ? p << RL_DIRTY_SHIFT : lo;
    return n;
}

bool rl_dirty_any(const rl_vm *vm, uint64_t lo, uint64_t hi)
{
    uint64_t p0, p1;
    if (!page_span(vm, lo, hi, &p0, &p1))
        return false;
    const uint8_t *t = vm->dirty;
    for (uint64_t p = p0; p <= p1; p++) {
        if (!(p & 7u) && p + 7u <= p1) {
            if (__atomic_load_n((const mark_word *)(const void *)(t + p), __ATOMIC_RELAXED))
                return true;
            p += 7u;
            continue;
        }
        if (__atomic_load_n(&t[p], __ATOMIC_RELAXED))
            return true;
    }
    return false;
}
