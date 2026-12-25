/**
 * @file mm.c
 * @brief The Mm exports and the Nt virtual memory calls over the machine's
 * physical page allocator: contiguous memory (returned in the kernel's
 * 0x80000000 view), system memory, the pool, title virtual memory (the user
 * view, identity mapped onto physical pages), I/O space and the queries.
 */
#include "xbox_int.h"

#include <string.h>

#define A(i) xb_arg(k, (i))
#define MEM (k->mem)

static uint32_t pages_for(uint32_t bytes) { return (uint32_t)(((uint64_t)bytes + XB_PAGE - 1u) / XB_PAGE); }

static uint32_t align_pages(uint32_t align)
{
    uint32_t a = align <= XB_PAGE ? 1u : pages_for(align);
    uint32_t p = 1;
    while (p < a)
        p <<= 1;
    return p;
}

static int contiguous_ex(xb_call *k)
{
    uint32_t bytes = A(0), lo = A(1), hi = A(2), align = A(3);
    int64_t p = bytes ? xb_pages_alloc(k->m, pages_for(bytes), lo / XB_PAGE, (hi & RL_XBOX_PHYS_MASK) / XB_PAGE,
                                       align_pages(align), true, XB_PG_CONTIGUOUS)
                      : -1;
    xb_ret(k, p < 0 ? 0 : RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE);
    return RL_OK;
}

static int contiguous(xb_call *k)
{
    int64_t p = A(0) ? xb_pages_alloc(k->m, pages_for(A(0)), 0, XB_PAGES - 1u, 1, true, XB_PG_CONTIGUOUS) : -1;
    xb_ret(k, p < 0 ? 0 : RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE);
    return RL_OK;
}

static int free_contiguous(xb_call *k)
{
    uint32_t va = A(0);
    if (!rl_xbox_is_ram(va, 1) || !xb_pages_free(k->m, xb_page_of(va), XB_PG_CONTIGUOUS))
        return xb_stop(k, "MmFreeContiguousMemory of 0x%08x, which no contiguous allocation starts at", va);
    return RL_OK;
}

static int system_memory(xb_call *k)
{
    int64_t p = A(0) ? xb_pages_alloc(k->m, pages_for(A(0)), 0, XB_PAGES - 1u, 1, true, XB_PG_SYSTEM) : -1;
    xb_ret(k, p < 0 ? 0 : RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE);
    return RL_OK;
}

static int free_system(xb_call *k)
{
    uint32_t va = A(0), n = rl_xbox_is_ram(va, 1) ? xb_pages_free(k->m, xb_page_of(va), XB_PG_SYSTEM) : 0;
    xb_ret(k, n);
    return RL_OK;
}

static int pool_alloc(xb_call *k)
{
    int64_t p = A(0) ? xb_pages_alloc(k->m, pages_for(A(0)), 0, XB_PAGES - 1u, 1, true, XB_PG_POOL) : -1;
    xb_ret(k, p < 0 ? 0 : RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE);
    return RL_OK;
}

static int pool_free(xb_call *k)
{
    uint32_t va = A(0);
    if (!rl_xbox_is_ram(va, 1) || !xb_pages_free(k->m, xb_page_of(va), XB_PG_POOL))
        return xb_stop(k, "ExFreePool of 0x%08x, which no pool allocation starts at", va);
    return RL_OK;
}

static int pool_size(xb_call *k)
{
    uint32_t va = A(0), p = xb_page_of(va);
    xb_ret(k, rl_xbox_is_ram(va, 1) && k->m->kind[p] == XB_PG_POOL ? k->m->count[k->m->head[p]] * XB_PAGE : 0);
    return RL_OK;
}

static int physical_address(xb_call *k)
{
    uint32_t va = A(0);
    xb_ret(k, rl_xbox_is_ram(va, 1) ? va & RL_XBOX_PHYS_MASK : va);
    return RL_OK;
}

static int allocation_size(xb_call *k)
{
    uint32_t va = A(0), p = xb_page_of(va);
    uint8_t kind = rl_xbox_is_ram(va, 1) ? k->m->kind[p] : XB_PG_FREE;
    xb_ret(k, kind == XB_PG_FREE || kind == XB_PG_KERNEL ? 0 : k->m->count[k->m->head[p]] * XB_PAGE);
    return RL_OK;
}

static int map_io_space(xb_call *k)
{
    uint32_t pa = A(0), n = A(1);
    if (pa >= RL_XBOX_NV2A && n && pa + n - 1u >= pa) {
        xb_ret(k, pa);
        return RL_OK;
    }
    if (rl_xbox_is_ram(pa, n ? n : 1)) {
        xb_ret(k, RL_XBOX_RAM_MIRROR + (pa & RL_XBOX_PHYS_MASK));
        return RL_OK;
    }
    return xb_stop(k, "MmMapIoSpace of %u bytes at physical 0x%08x, which is no device window", n, pa);
}

static int unmap_io_space(xb_call *k)
{
    (void)k;
    return RL_OK;
}

static int persist(xb_call *k)
{
    uint32_t va = A(0), n = A(1);
    uint8_t on = (uint8_t)A(2) ? 1 : 0;
    if (!n || !rl_xbox_is_ram(va, n))
        return RL_OK;
    for (uint32_t p = xb_page_of(va); p <= xb_page_of(va + n - 1u); p++)
        k->m->persist[p] = on;
    return RL_OK;
}

static int address_valid(xb_call *k)
{
    uint32_t va = A(0);
    xb_ret(k, rl_xbox_is_ram(va, 1) && k->m->kind[xb_page_of(va)] != XB_PG_FREE);
    return RL_OK;
}

static int query_protect(xb_call *k)
{
    uint32_t va = A(0);
    xb_ret(k, rl_xbox_is_ram(va, 1) && k->m->kind[xb_page_of(va)] != XB_PG_FREE ? XB_PAGE_READWRITE : 0);
    return RL_OK;
}

static int set_protect(xb_call *k)
{
    (void)k;
    return RL_OK;
}

static int lock_unlock(xb_call *k)
{
    (void)k;
    return RL_OK;
}

static int nt_allocate(xb_call *k)
{
    uint32_t base_p = A(0), size_p = A(2), type = A(3);
    uint32_t want = rl_ld32(MEM, base_p), size = rl_ld32(MEM, size_p);
    if (!size || !(type & (XB_MEM_COMMIT | XB_MEM_RESERVE))) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    uint32_t lo = want ? want / XB_PAGE : 0;
    uint32_t n = pages_for(size + (want & (XB_PAGE - 1u)));
    if (want) {
        if (!rl_xbox_is_ram(want, size) || want >= RL_XBOX_RAM_MIRROR) {
            xb_ret(k, XB_STATUS_CONFLICTING_ADDRESSES);
            return RL_OK;
        }
        uint32_t p = lo, head = k->m->head[p];
        bool committed = k->m->kind[p] == XB_PG_VIRTUAL;
        for (uint32_t i = 0; committed && i < n; i++)
            committed = p + i < XB_PAGES && k->m->kind[p + i] == XB_PG_VIRTUAL && k->m->head[p + i] == head;
        if (committed) {
            rl_st32(MEM, base_p, p * XB_PAGE);
            rl_st32(MEM, size_p, n * XB_PAGE);
            xb_ret(k, XB_STATUS_SUCCESS);
            return RL_OK;
        }
    }
    int64_t p = xb_pages_alloc(k->m, n, lo, want ? lo + n - 1u : XB_PAGES - 1u, want ? 1u : 16u, false, XB_PG_VIRTUAL);
    if (p < 0) {
        xb_ret(k, want ? XB_STATUS_CONFLICTING_ADDRESSES : XB_STATUS_NO_MEMORY);
        return RL_OK;
    }
    rl_st32(MEM, base_p, (uint32_t)p * XB_PAGE);
    rl_st32(MEM, size_p, n * XB_PAGE);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int nt_free(xb_call *k)
{
    uint32_t base_p = A(0), size_p = A(1), type = A(2);
    uint32_t va = rl_ld32(MEM, base_p);
    if (!rl_xbox_is_ram(va, 1) || va >= RL_XBOX_RAM_MIRROR) {
        xb_ret(k, XB_STATUS_MEMORY_NOT_ALLOCATED);
        return RL_OK;
    }
    if (type & XB_MEM_DECOMMIT) {
        uint32_t size = rl_ld32(MEM, size_p);
        if (size)
            memset(MEM + (va & ~(XB_PAGE - 1u)), 0, (size_t)pages_for(size) * XB_PAGE);
        xb_ret(k, XB_STATUS_SUCCESS);
        return RL_OK;
    }
    uint32_t p = xb_page_of(va);
    if (k->m->kind[p] != XB_PG_VIRTUAL) {
        xb_ret(k, XB_STATUS_MEMORY_NOT_ALLOCATED);
        return RL_OK;
    }
    if (k->m->head[p] != p) {
        xb_ret(k, XB_STATUS_FREE_VM_NOT_AT_BASE);
        return RL_OK;
    }
    uint32_t n = xb_pages_free(k->m, p, XB_PG_VIRTUAL);
    rl_st32(MEM, base_p, p * XB_PAGE);
    rl_st32(MEM, size_p, n * XB_PAGE);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int nt_query(xb_call *k)
{
    uint32_t va = A(0), info = A(1);
    if (va >= RL_XBOX_RAM_SIZE) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    uint32_t p = va / XB_PAGE;
    uint8_t kind = k->m->kind[p];
    uint32_t n = 0;
    while (p + n < XB_PAGES && k->m->kind[p + n] == kind &&
           (kind == XB_PG_FREE || k->m->head[p + n] == k->m->head[p]))
        n++;
    bool used = kind != XB_PG_FREE;
    rl_st32(MEM, info, p * XB_PAGE);
    rl_st32(MEM, info + 4u, used ? k->m->head[p] * XB_PAGE : 0);
    rl_st32(MEM, info + 8u, used ? XB_PAGE_READWRITE : 0);
    rl_st32(MEM, info + 12u, n * XB_PAGE);
    rl_st32(MEM, info + 16u, used ? XB_MEM_COMMIT : XB_MEM_FREE);
    rl_st32(MEM, info + 20u, used ? XB_PAGE_READWRITE : 1u);
    rl_st32(MEM, info + 24u, !used ? 0 : kind == XB_PG_IMAGE ? XB_MEM_IMAGE : XB_MEM_PRIVATE);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int query_statistics(xb_call *k)
{
    uint32_t s = A(0);
    if (rl_ld32(MEM, s) != 0x24u) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    uint32_t n[8] = {0};
    for (uint32_t p = 0; p < XB_PAGES; p++)
        n[k->m->kind[p] & 7u]++;
    memset(MEM + s + 4u, 0, 0x20);
    rl_st32(MEM, s + 4u, XB_PAGES);
    rl_st32(MEM, s + 8u, n[XB_PG_FREE]);
    rl_st32(MEM, s + 12u, n[XB_PG_VIRTUAL] * XB_PAGE);
    rl_st32(MEM, s + 16u, n[XB_PG_VIRTUAL] * XB_PAGE);
    rl_st32(MEM, s + 24u, n[XB_PG_POOL] + n[XB_PG_SYSTEM] + n[XB_PG_CONTIGUOUS]);
    rl_st32(MEM, s + 32u, n[XB_PG_IMAGE]);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

const xb_impl_row xb_mm_impls[] = {
    {14, pool_alloc},
    {15, pool_alloc},
    {17, pool_free},
    {23, pool_size},
    {165, contiguous},
    {166, contiguous_ex},
    {167, system_memory},
    {171, free_contiguous},
    {172, free_system},
    {173, physical_address},
    {174, address_valid},
    {175, lock_unlock},
    {176, lock_unlock},
    {177, map_io_space},
    {178, persist},
    {179, query_protect},
    {180, allocation_size},
    {181, query_statistics},
    {182, set_protect},
    {183, unmap_io_space},
    {184, nt_allocate},
    {199, nt_free},
    {217, nt_query},
    {0, NULL},
};
