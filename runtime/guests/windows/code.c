/*
 * Code the guest writes at run time (.work/design/guest-jit.md section 4a, step 1): the ranges the guest made
 * executable through VirtualAlloc and VirtualProtect, and not yet freed or made non-executable, page by page. A
 * dispatch miss to an address in one is run-time code (rl_win_miss counts it). The host's protection of the pages is
 * the guest's: the compiled tier strips execute from them later, keeping this view for the guest.
 *
 * Kept as a sorted array of disjoint page ranges under a slim reader/writer lock: the guest changes code memory
 * rarely (a JIT allocates code in chunks), and a lookup runs only on a dispatch miss.
 */
#include <stdlib.h>
#include <string.h>

#include "win.h"

#include <windows.h>

uint64_t rl_win_stat_rtcode;

typedef struct range {
    uint64_t lo, hi;
    /** @brief The allocation the range lies in (VirtualQuery's AllocationBase), for a release of the whole. */
    uint64_t alloc;
} range;

static range *g_r;
static size_t g_n, g_cap;
static SRWLOCK g_lock = SRWLOCK_INIT;

#define PAGE 4096u
#define EXEC_PROT (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)

/* Removes [lo, hi) from every range, splitting one that holds it; the lock is held. Returns 0, or -1 out of memory. */
static int cut(uint64_t lo, uint64_t hi)
{
    for (size_t i = 0; i < g_n;) {
        range *r = &g_r[i];
        if (r->hi <= lo || r->lo >= hi) {
            i++;
            continue;
        }
        if (r->lo < lo && r->hi > hi) {
            if (g_n == g_cap) {
                size_t cap = g_cap ? g_cap * 2 : 16;
                range *n = realloc(g_r, cap * sizeof *n);
                if (!n)
                    return -1;
                g_r = n, g_cap = cap, r = &g_r[i];
            }
            memmove(&g_r[i + 2], &g_r[i + 1], (g_n - i - 1) * sizeof *g_r);
            g_r[i + 1] = (range){ hi, r->hi, r->alloc };
            r->hi = lo;
            g_n++;
            return 0;
        }
        if (r->lo < lo) {
            r->hi = lo;
            i++;
        } else if (r->hi > hi) {
            r->lo = hi;
            i++;
        } else {
            memmove(&g_r[i], &g_r[i + 1], (g_n - i - 1) * sizeof *g_r);
            g_n--;
        }
    }
    return 0;
}

static void set(uint64_t lo, uint64_t hi, int exec, uint64_t alloc)
{
    lo &= ~(uint64_t)(PAGE - 1);
    hi = (hi + PAGE - 1) & ~(uint64_t)(PAGE - 1);
    if (hi <= lo)
        return;
    AcquireSRWLockExclusive(&g_lock);
    if (cut(lo, hi) == 0 && exec) {
        size_t i = 0;
        while (i < g_n && g_r[i].lo < lo)
            i++;
        if (g_n == g_cap) {
            size_t cap = g_cap ? g_cap * 2 : 16;
            range *n = realloc(g_r, cap * sizeof *n);
            if (n)
                g_r = n, g_cap = cap;
        }
        if (g_n < g_cap) {
            memmove(&g_r[i + 1], &g_r[i], (g_n - i) * sizeof *g_r);
            g_r[i] = (range){ lo, hi, alloc };
            g_n++;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

static void release(uint64_t alloc)
{
    AcquireSRWLockExclusive(&g_lock);
    size_t k = 0;
    for (size_t i = 0; i < g_n; i++)
        if (g_r[i].alloc != alloc)
            g_r[k++] = g_r[i];
    g_n = k;
    ReleaseSRWLockExclusive(&g_lock);
}

uint64_t rl_win_code_alloc_of(uint64_t a)
{
    MEMORY_BASIC_INFORMATION m;
    return rl_win_query(a, &m) ? (uint64_t)(uintptr_t)m.AllocationBase : 0;
}

void rl_win_code_note(uint16_t role, const uint64_t args[4], uint64_t result, uint64_t alloc)
{
    switch (role) {
    case RL_WIN_ROLE_VALLOC:
        /* VirtualAlloc(address, size, type, protect) gives the base of the range or NULL. */
        if (result && (args[2] & MEM_COMMIT))
            set(result, result + args[1], (args[3] & EXEC_PROT) != 0,
                (args[2] & MEM_RESERVE) ? result : rl_win_code_alloc_of(result));
        break;
    case RL_WIN_ROLE_VPROTECT:
        /* VirtualProtect(address, size, new, &old) gives nonzero on success. */
        if ((uint32_t)result && args[1])
            set(args[0], args[0] + args[1], (args[2] & EXEC_PROT) != 0, rl_win_code_alloc_of(args[0]));
        break;
    case RL_WIN_ROLE_VFREE:
        /* VirtualFree(address, size, type): alloc is the allocation's base, read before the call. */
        if (!(uint32_t)result)
            break;
        if ((args[2] & MEM_RELEASE) || !args[1])
            release(alloc ? alloc : args[0]);
        else
            set(args[0], args[0] + args[1], 0, 0);
        break;
    default:
        break;
    }
}

int rl_win_code_has(uint64_t a)
{
    AcquireSRWLockShared(&g_lock);
    size_t lo = 0, hi = g_n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_r[mid].hi <= a)
            lo = mid + 1;
        else
            hi = mid;
    }
    int in = lo < g_n && g_r[lo].lo <= a;
    ReleaseSRWLockShared(&g_lock);
    return in;
}

uint64_t rl_win_code_pages(void)
{
    AcquireSRWLockShared(&g_lock);
    uint64_t n = 0;
    for (size_t i = 0; i < g_n; i++)
        n += (g_r[i].hi - g_r[i].lo) / PAGE;
    ReleaseSRWLockShared(&g_lock);
    return n;
}
