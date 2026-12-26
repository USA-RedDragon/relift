/**
 * @file sys_a_mem.c
 * @brief The memory calls as xnu's kern_mman.c answers them over the guest space: munmap (a page-aligned address and
 * a length; the pages and their Mach attributes go through mach_vm_deallocate, what was not mapped is fine; a range
 * past the address space is EINVAL), msync (aligned, not
 * empty, MS_SYNC with MS_ASYNC is EINVAL, a hole ENOMEM), mlock and munlock (rounded out to pages, a hole ENOMEM),
 * madvise (the behaviours of mman.h; MADV_ZERO zeroes the pages, MADV_PAGEOUT is ENOTSUP, a hole EINVAL) and mincore
 * (one byte per page: anonymous, as xnu answers an unmapped page too, and incore, referenced and modified once the
 * host has the page resident).
 */
#include "mach_vm.h"
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <stdlib.h>
#include <string.h>

enum {
    E_NOMEM = 12,
    E_FAULT = 14,
    E_INVAL = 22,
    E_NOTSUP = 45,
    MS_ASYNC = 0x1,
    MS_SYNC = 0x10,
    MADV_FREE = 5,
    MADV_FREE_REUSABLE = 7,
    MADV_PAGEOUT = 10,
    MADV_ZERO = 11,
    MINCORE_INCORE = 0x1,
    MINCORE_REFERENCED = 0x2,
    MINCORE_MODIFIED = 0x4,
    MINCORE_ANONYMOUS = 0x80,
};

#define VA_END (1ull << MAC_VA_BITS)
#define STEP (1ull << 30)

static bool range(uint64_t at, uint64_t len, uint64_t *lo, uint64_t *hi)
{
    if (len > VA_END || at > VA_END - len)
        return false;
    *lo = at & ~(MAC_PAGE - 1);
    *hi = (at + len + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
    return true;
}

static bool mapped_at(uint64_t p, uint64_t *end)
{
    if (!rl_vm_contains(&mac.vm, p, 1)) {
        *end = (p | (STEP - 1)) + 1;
        return false;
    }
    rl_vm_block b = rl_vm_query(&mac.vm, p);
    *end = b.addr + b.size > p ? b.addr + b.size : p + MAC_PAGE;
    return b.tag || b.perm;
}

static bool whole(uint64_t lo, uint64_t hi)
{
    for (uint64_t p = lo, e; p < hi; p = e)
        if (!mapped_at(p, &e))
            return false;
    return true;
}

static int do_munmap(uint64_t at, uint64_t len)
{
    uint64_t lo, hi;
    if ((at & (MAC_PAGE - 1)) || !len || !range(at, len, &lo, &hi))
        return E_INVAL;
    return mac_vm_deallocate(lo, hi - lo) ? E_INVAL : 0;
}

static int do_msync(uint64_t at, uint64_t len, uint32_t flags)
{
    uint64_t lo, hi;
    if ((at & (MAC_PAGE - 1)) || !len || !range(at, len, &lo, &hi))
        return E_INVAL;
    if ((flags & (MS_SYNC | MS_ASYNC)) == (MS_SYNC | MS_ASYNC))
        return E_INVAL;
    return whole(lo, hi) ? 0 : E_NOMEM;
}

static int do_wire(uint64_t at, uint64_t len)
{
    uint64_t lo, hi;
    if (!range(at, len, &lo, &hi))
        return E_INVAL;
    return whole(lo, hi) ? 0 : E_NOMEM;
}

static int do_madvise(uint64_t at, uint64_t len, uint32_t behav)
{
    uint64_t lo, hi;
    if (!range(at, len, &lo, &hi))
        return E_INVAL;
    if (behav > MADV_ZERO)
        return E_INVAL;
    if (behav == MADV_PAGEOUT)
        return E_NOTSUP;
#if defined(RL_MAC_X64)
    if (behav == MADV_ZERO)
        return E_NOTSUP;
#endif
#if !defined(RL_MAC_X64)
    if (lo == 0 && hi > lo && (behav == MADV_FREE || behav == MADV_FREE_REUSABLE))
        return E_INVAL;
#endif
    if (!whole(lo, hi))
        return E_INVAL;
    if (behav == MADV_ZERO) {
        for (uint64_t p = lo, e; p < hi; p = e) {
            mapped_at(p, &e);
            if (e > hi)
                e = hi;
            rl_vm_block b = rl_vm_query(&mac.vm, p);
            if (!(b.perm & RL_VM_W))
                return E_INVAL;
            memset(mac_host(p), 0, e - p);
        }
    }
    return 0;
}

static int do_mincore(uint64_t at, uint64_t len, uint64_t vec)
{
    uint64_t lo, hi;
    if (!len)
        return 0;
    if (!range(at, len, &lo, &hi))
        return E_INVAL;
    uint64_t n = (hi - lo) / MAC_PAGE;
    if (!mac_user_span(vec, n, RL_VM_W))
        return E_FAULT;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t p = lo + i * MAC_PAGE, e;
        uint8_t v = MINCORE_ANONYMOUS;
        if (mapped_at(p, &e) && mh_resident(mac_host(p), MAC_PAGE))
            v |= MINCORE_INCORE | MINCORE_REFERENCED | MINCORE_MODIFIED;
        mac_host(vec)[i] = v;
    }
    return 0;
}

int mac_sys_a_mem(uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    r[0] = 0;
    switch (nr) {
    case 65:
        return do_msync(a[0], a[1], (uint32_t)a[2]);
    case 73:
        return do_munmap(a[0], a[1]);
    case 75:
        return do_madvise(a[0], a[1], (uint32_t)a[2]);
    case 78:
        return do_mincore(a[0], a[1], a[2]);
    case 203:
    case 204:
        return do_wire(a[0], a[1]);
    default:
        return E_INVAL;
    }
}
