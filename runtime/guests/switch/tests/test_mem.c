/**
 * @file test_mem.c
 * @brief Memory svcs: heap growth, permissions and faults at the right 4 KiB
 * page (also with simulated 16 KiB host pages), MapMemory copy semantics,
 * QueryMemory, shared and transfer memory, code memory, svcGetInfo regions and the data
 * cache svcs.
 */
#include "t.h"
#include "services.h"

#include <relift/settings.h>

#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>

/** @brief svcQueryMemory output. */
typedef struct t_meminfo {
    uint64_t addr, size;
    uint32_t type, attr, perm, ipc_refs, device_refs, pad;
} t_meminfo;

static t_meminfo query(rl_ctx *c, uint64_t info, uint64_t addr)
{
    t_meminfo mi;
    memset(&mi, 0xEE, sizeof mi);
    if (t_svc(c, SVC_QUERY_MEMORY, info, 0, addr, 0, 0, 0) == 0)
        memcpy(&mi, t_mem() + info, sizeof mi);
    return mi;
}

static rl_ctx *boot_pages(uint32_t host_page)
{
    rl_cfg()->host_page = host_page;
    return t_boot(NULL);
}

TEST(heap_grow_and_shrink)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    CHECK(heap != 0);
    CHECK_EQ(heap, hos.lay.heap_start);
    CHECK(!t_write(heap, 1).faulted);
    CHECK(!t_write(heap + 0x3FFFFF, 2).faulted);
    CHECK(t_read(heap + 0x400000).faulted);
    CHECK_EQ(t_mem()[heap + 0x3FFFFF], 2);
    CHECK_EQ(t_svc(c, SVC_SET_HEAP_SIZE, 0, 0x1000, 0, 0, 0, 0), KR_INVALID_SIZE);
    CHECK_EQ(t_heap(c, 0x200000), heap);
    CHECK(t_read(heap + 0x200000).faulted);
    CHECK_EQ(t_heap(c, 0x400000), heap);
    CHECK_EQ(t_mem()[heap + 0x3FFFFF], 0);
    t_meminfo mi = query(c, heap + 0x100, heap + 0x1234);
    CHECK_EQ(mi.addr, heap);
    CHECK_EQ(mi.size, 0x400000);
    CHECK_EQ(mi.type, MS_HEAP & 0xFF);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK_EQ(t_svc(c, SVC_SET_HEAP_SIZE, 0, 0x200000000ull, 0, 0, 0, 0), KR_INVALID_SIZE);
}

static void permission_pages(uint32_t host_page)
{
    rl_ctx *c = boot_pages(host_page);
    CHECK_EQ(hos.vm.host_page, (host_page < rl_os_page_size() ? rl_os_page_size() : host_page));
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap);
    uint64_t page = heap + 0x5000;
    t_mem()[page + 0x10] = 0x5A;
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, page, 0x1000, HOS_PERM_R, 0, 0, 0), 0);
    CHECK(!t_read(page + 0x10).faulted);
    CHECK_EQ(t_mem()[page + 0x10], 0x5A);
    t_meminfo mi = query(c, heap, page);
    CHECK_EQ(mi.addr, page);
    CHECK_EQ(mi.size, 0x1000);
    CHECK_EQ(mi.perm, HOS_PERM_R);
    mi = query(c, heap, page + 0x1000);
    CHECK_EQ(mi.addr, page + 0x1000);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, page, 0x1000, HOS_PERM_NONE, 0, 0, 0), 0);
    if (hos.vm.host_page == 0x1000) {
        t_probe p = t_read(page + 0x10);
        CHECK(p.faulted);
        CHECK_EQ(p.addr, page + 0x10);
        p = t_write(page + 0xFFF, 1);
        CHECK(p.faulted);
        CHECK_EQ(p.addr, page + 0xFFF);
    } else {
        CHECK(!t_write(page - 1, 1).faulted);
        CHECK_EQ(rl_vm_host_prot(&hos.vm, page), PROT_READ | PROT_WRITE);
    }
    uint64_t big = heap + 0x40000;
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, big, 0x10000, HOS_PERM_NONE, 0, 0, 0), 0);
    t_probe p = t_read(big + 0x8000);
    CHECK(p.faulted);
    CHECK_EQ(p.addr, big + 0x8000);
    p = t_write(big + 0xFFFF, 1);
    CHECK(p.faulted);
    CHECK_EQ(p.addr, big + 0xFFFF);
    CHECK(!t_write(big + 0x10000, 1).faulted);
    CHECK(!t_write(big - 1, 1).faulted);
    mi = query(c, heap, big + 0x4000);
    CHECK_EQ(mi.addr, big);
    CHECK_EQ(mi.size, 0x10000);
    CHECK_EQ(mi.perm, 0);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, big, 0x10000, HOS_PERM_RW, 0, 0, 0), 0);
    CHECK(!t_write(big + 0x8000, 1).faulted);
    mi = query(c, heap, heap);
    CHECK_EQ(mi.addr, heap);
    CHECK_EQ(mi.size, 0x5000);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, page, 0x1000, HOS_PERM_X, 0, 0, 0), KR_INVALID_PERMISSION);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, page + 1, 0x1000, HOS_PERM_R, 0, 0, 0), KR_INVALID_ADDRESS);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, heap + 0x200000, 0x1000, HOS_PERM_R, 0, 0, 0), KR_INVALID_MEM_STATE);
}

TEST(permissions_fault_at_4k_page) { permission_pages(0x1000); }
TEST(permissions_16k_host_pages) { permission_pages(0x4000); }

TEST(policy_union_on_16k_host_pages)
{
    rl_ctx *c = boot_pages(0x4000);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t hp = heap + 0x10000;
    for (int i = 0; i < 4; i++)
        CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, hp + 0x1000u * (unsigned)i, 0x1000, HOS_PERM_NONE, 0, 0, 0), 0);
    if (hos.vm.host_page == 0x4000) {
        CHECK_EQ(rl_vm_host_prot(&hos.vm, hp), PROT_NONE);
        CHECK(t_read(hp + 0x2000).faulted);
    }
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, hp + 0x1000, 0x1000, HOS_PERM_R, 0, 0, 0), 0);
    if (hos.vm.host_page == 0x4000) {
        CHECK_EQ(rl_vm_host_prot(&hos.vm, hp), PROT_READ);
        CHECK(!t_read(hp).faulted);
        CHECK(t_write(hp + 0x1000, 1).faulted);
    }
    t_meminfo mi = query(c, heap, hp);
    CHECK_EQ(mi.addr, hp);
    CHECK_EQ(mi.size, 0x1000);
    CHECK_EQ(mi.perm, 0);
    mi = query(c, heap, hp + 0x1000);
    CHECK_EQ(mi.perm, HOS_PERM_R);
}

TEST(map_memory_copy_semantics)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t src = heap + 0x10000, size = 0x4000;
    for (uint64_t i = 0; i < size; i++)
        t_mem()[src + i] = (uint8_t)(i * 7);
    uint64_t dst = hos.lay.stack_start + 0x100000;
    CHECK_EQ(t_svc(c, SVC_MAP_MEMORY, dst, src, size, 0, 0, 0), 0);
    CHECK_EQ(t_mem()[dst + 0x1234], (uint8_t)(0x1234 * 7));
    CHECK(t_read(src).faulted);
    t_meminfo mi = query(c, heap, src);
    CHECK_EQ(mi.perm, 0);
    CHECK_EQ(mi.attr, MA_BORROWED);
    CHECK_EQ(mi.type, MS_HEAP & 0xFF);
    mi = query(c, heap, dst);
    CHECK_EQ(mi.type, MS_STACK & 0xFF);
    CHECK_EQ(mi.size, size);
    t_mem()[dst + 0x2000] = 0xAB;
    CHECK_EQ(t_svc(c, SVC_MAP_MEMORY, dst, src, size, 0, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, SVC_MAP_MEMORY, heap + 0x80000, heap + 0x90000, 0x1000, 0, 0, 0), KR_INVALID_MEM_RANGE);
    CHECK_EQ(t_svc(c, SVC_UNMAP_MEMORY, dst, src, size, 0, 0, 0), 0);
    CHECK_EQ(t_mem()[src + 0x2000], 0xAB);
    CHECK_EQ(t_mem()[src + 0x1234], (uint8_t)(0x1234 * 7));
    CHECK(t_read(dst).faulted);
    mi = query(c, heap, src);
    CHECK_EQ(mi.attr, 0);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK_EQ(query(c, heap, dst).type, 0);
    CHECK_EQ(t_svc(c, SVC_UNMAP_MEMORY, dst, src, size, 0, 0, 0), KR_INVALID_MEM_STATE);
}

static uint32_t shmem_handle(hos_shmem *s)
{
    uint32_t h = 0;
    hos_lock();
    if (hos_handle_add(&s->obj, &h) != 0)
        h = 0;
    hos_unlock();
    hos_kobj_unref(&s->obj);
    return h;
}

TEST(shared_memory_16k_host_pages)
{
    rl_ctx *c = boot_pages(0x4000);
    uint64_t heap = t_heap(c, 0x200000);
    hos_shmem *s = rl_hos_shmem_create(0x4000, HOS_PERM_RW);
    CHECK(s);
    uint32_t h = shmem_handle(s);
    CHECK(h);
    rl_hos_shmem_ptr(s)[0] = 0x11;
    uint64_t at = t_free_map_addr();
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at + 0x1000, 0x4000, HOS_PERM_RW, 0, 0), 0);
    CHECK_EQ(t_mem()[at + 0x1000], 0x11);
    CHECK(!t_write(at + 0x4FFF, 9).faulted);
    CHECK_EQ(rl_hos_shmem_ptr(s)[0x3FFF], 9);
    rl_hos_shmem_ptr(s)[0x10] = 0x22;
    CHECK_EQ(t_mem()[at + 0x1010], 0x22);
    t_meminfo mi = query(c, heap, at);
    CHECK_EQ(mi.type, 0);
    CHECK_EQ(mi.addr + mi.size, at + 0x1000);
    CHECK(mi.addr < at);
    mi = query(c, heap, at + 0x5000);
    CHECK_EQ(mi.addr, at + 0x5000);
    CHECK(mi.size > 0x3000);
    CHECK_EQ(mi.type, 0);
    CHECK_EQ(query(c, heap, at + 0x8000).addr, at + 0x5000);
    CHECK_EQ(rl_hos_map_segment(at + 0x5000, 0x1000, HOS_PERM_R, MS_CODE_STATIC), KR_INVALID_MEM_STATE);
    CHECK_EQ(query(c, heap, at + 0x1000).type, MS_SHARED_MEMORY & 0xFF);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at + 0x400000, 0x4000, HOS_PERM_R, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at + 0x401000, 0x4000, HOS_PERM_R, 0, 0), 0);
    CHECK_EQ(t_mem()[at + 0x401010], 0x22);
    CHECK(!t_write(at + 0x1020, 0x33).faulted);
    CHECK_EQ(t_mem()[at + 0x401020], 0x33);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, h, at + 0x401000, 0x4000, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, h, at + 0x1000, 0x4000, 0, 0, 0), 0);
    mi = query(c, heap, at);
    CHECK_EQ(mi.type, 0);
    CHECK(mi.addr + mi.size >= at + 0x8000);
    CHECK(t_read(at + 0x1000).faulted);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at, 0x4000, HOS_PERM_RW, 0, 0), 0);
    CHECK_EQ(t_mem()[at], 0x11);
    CHECK_EQ(t_mem()[at + 0x20], 0x33);
    CHECK_EQ(t_mem()[at + 0x3FFF], 9);
    CHECK_EQ(query(c, heap, at + 0x4000).type, 0);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, h, at, 0x4000, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, h, 0, 0, 0, 0, 0), 0);
}

TEST(shared_memory_below_the_host_page)
{
    rl_ctx *c = boot_pages(0x4000);
    uint64_t heap = t_heap(c, 0x200000);
    hos_shmem *a = rl_hos_shmem_create(0x1000, HOS_PERM_RW);
    hos_shmem *b = rl_hos_shmem_create(0x1000, HOS_PERM_R);
    CHECK(a && b);
    uint32_t ha = shmem_handle(a), hb = shmem_handle(b);
    CHECK(ha && hb);
    uint64_t at = t_free_map_addr();
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, ha, at + 0x2000, 0x1000, HOS_PERM_RW, 0, 0), 0);
    rl_hos_shmem_ptr(a)[4] = 0x5A;
    CHECK_EQ(t_mem()[at + 0x2004], 0x5A);
    CHECK(!t_write(at + 0x2FFF, 0x6B).faulted);
    CHECK_EQ(rl_hos_shmem_ptr(a)[0xFFF], 0x6B);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, hb, at + 0x3000, 0x1000, HOS_PERM_R, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, hb, at, 0x1000, HOS_PERM_R, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(rl_hos_map_segment(at + 0x1000, 0x1000, HOS_PERM_R, MS_CODE_STATIC), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, hb, at + 0x4000, 0x1000, HOS_PERM_R, 0, 0), 0);
    rl_hos_shmem_ptr(b)[0] = 1;
    CHECK_EQ(t_mem()[at + 0x4000], 1);
    CHECK(t_write(at + 0x4000, 2).faulted);
    CHECK_EQ(t_mem()[at + 0x2004], 0x5A);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, ha, at + 0x2000, 0x1000, 0, 0, 0), 0);
    CHECK_EQ(query(c, heap, at + 0x3000).type, 0);
    CHECK_EQ(rl_hos_map_segment(at + 0x1000, 0x1000, HOS_PERM_R, MS_CODE_STATIC), 0);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, ha, at + 0x2000, 0x1000, HOS_PERM_RW, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, ha, at + 0x9000, 0x1000, HOS_PERM_RW, 0, 0), 0);
    CHECK_EQ(t_mem()[at + 0x9004], 0x5A);
    CHECK_EQ(t_mem()[at + 0x9FFF], 0x6B);
    rl_hos_shmem_ptr(a)[8] = 0x7C;
    CHECK_EQ(t_mem()[at + 0x9008], 0x7C);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, ha, at + 0x9000, 0x1000, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, hb, at + 0x4000, 0x1000, 0, 0, 0), 0);
    CHECK_EQ(rl_hos_shmem_ptr(a)[8], 0x7C);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, ha, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, hb, 0, 0, 0, 0, 0), 0);
}

TEST(shared_memory_neighbors_at_4k_pages)
{
    rl_ctx *c = boot_pages(0x1000);
    if (!T_PREREQUISITE("4 KiB host pages", hos.vm.host_page <= 0x1000))
        return;
    uint64_t heap = t_heap(c, 0x200000);
    hos_shmem *a = rl_hos_shmem_create(0x1000, HOS_PERM_R);
    hos_shmem *b = rl_hos_shmem_create(0x1000, HOS_PERM_R);
    CHECK(a && b);
    uint32_t ha = shmem_handle(a), hb = shmem_handle(b);
    CHECK(ha && hb);
    uint64_t at = t_free_map_addr();
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, ha, at + 0x2000, 0x1000, HOS_PERM_R, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, hb, at + 0x3000, 0x1000, HOS_PERM_R, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, ha, at + 0x5000, 0x1000, HOS_PERM_R, 0, 0), 0);
    CHECK_EQ(query(c, heap, at + 0x1000).type, 0);
    CHECK_EQ(query(c, heap, at + 0x4000).type, 0);
    rl_hos_shmem_ptr(a)[1] = 3;
    rl_hos_shmem_ptr(b)[1] = 4;
    CHECK_EQ(t_mem()[at + 0x2001], 3);
    CHECK_EQ(t_mem()[at + 0x5001], 3);
    CHECK_EQ(t_mem()[at + 0x3001], 4);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, ha, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, hb, 0, 0, 0, 0, 0), 0);
}

TEST(transfer_memory_below_the_host_page)
{
    rl_ctx *c = boot_pages(0x4000);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t a = heap + 0x21000;
    t_mem()[a] = 0x3C;
    CHECK_EQ(t_svc(c, SVC_CREATE_TRANSFER_MEMORY, 0, a, 0x1000, HOS_PERM_R, 0, 0), 0);
    uint32_t h = (uint32_t)c->x[1];
    t_meminfo mi = query(c, heap, a);
    CHECK_EQ(mi.addr, a);
    CHECK_EQ(mi.size, 0x1000);
    CHECK_EQ(mi.attr, MA_BORROWED);
    CHECK_EQ(mi.perm, HOS_PERM_R);
    mi = query(c, heap, a - 0x1000);
    CHECK_EQ(mi.attr, 0);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK(!t_write(a - 0x1000, 1).faulted);
    CHECK(!t_write(a + 0x1000, 1).faulted);
    CHECK_EQ(t_mem()[a], 0x3C);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, h, 0, 0, 0, 0, 0), 0);
    mi = query(c, heap, a);
    CHECK_EQ(mi.attr, 0);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK(!t_write(a, 1).faulted);
}

TEST(map_memory_16k_host_pages)
{
    rl_ctx *c = boot_pages(0x4000);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t src = heap + 0x11000, size = 0x1000;
    t_mem()[src] = 0x77;
    uint64_t dst = hos.lay.stack_start + 0x101000;
    CHECK_EQ(t_svc(c, SVC_MAP_MEMORY, dst, src, size, 0, 0, 0), 0);
    CHECK_EQ(t_mem()[dst], 0x77);
    CHECK(!t_write(src - 0x1000, 1).faulted);
    CHECK(!t_write(src + 0x1000, 1).faulted);
    CHECK(!t_write(dst, 2).faulted);
    CHECK_EQ(t_svc(c, SVC_UNMAP_MEMORY, dst, src, size, 0, 0, 0), 0);
    CHECK_EQ(t_mem()[src], 2);
    CHECK(t_read(dst).faulted);
}

TEST(query_memory_edges)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    t_meminfo mi = query(c, heap, 0);
    CHECK_EQ(mi.addr, 0);
    CHECK_EQ(mi.type, 0);
    mi = query(c, heap, hos.lay.as_end + 5);
    CHECK_EQ(mi.addr, hos.lay.as_end);
    CHECK_EQ(mi.type, MS_INACCESSIBLE & 0xFF);
    CHECK_EQ(mi.addr + mi.size, 0);
    mi = query(c, heap, c->tpidrro_el0);
    CHECK_EQ(mi.type, MS_THREAD_LOCAL & 0xFF);
    CHECK_EQ(t_svc(c, SVC_QUERY_MEMORY, 0x1000, 0, heap, 0, 0, 0), KR_INVALID_MEM_STATE);
}

TEST(module_segments)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t base = hos.cfg.code_start;
    CHECK_EQ(rl_hos_map_segment(base, 0x3000, HOS_PERM_RX, MS_CODE_STATIC), 0);
    CHECK_EQ(rl_hos_map_segment(base + 0x3000, 0x1000, HOS_PERM_R, MS_CODE_STATIC), 0);
    CHECK_EQ(rl_hos_map_segment(base + 0x4000, 0x2000, HOS_PERM_RW, MS_CODE_MUTABLE), 0);
    CHECK_EQ(rl_hos_map_segment(base + 0x4000, 0x1000, HOS_PERM_RW, MS_CODE_MUTABLE), KR_INVALID_MEM_STATE);
    uint64_t heap = t_heap(c, 0x200000);
    t_meminfo mi = query(c, heap, base + 0x1000);
    CHECK_EQ(mi.addr, base);
    CHECK_EQ(mi.size, 0x3000);
    CHECK_EQ(mi.perm, HOS_PERM_RX);
    CHECK_EQ(mi.type, MS_CODE_STATIC & 0xFF);
    CHECK(!t_read(base).faulted);
    CHECK(t_write(base + 0x3000, 1).faulted);
    CHECK(!t_write(base + 0x4000, 1).faulted);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, base, 0x1000, HOS_PERM_RW, 0, 0, 0), KR_INVALID_MEM_STATE);
}

TEST(get_info_regions)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t v[16];
    for (uint32_t id = 2; id <= 5; id++) {
        CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, id, HOS_CUR_PROCESS, 0, 0, 0), 0);
        v[id] = c->x[1];
    }
    CHECK(v[3] != 0);
    CHECK_EQ(v[5], 0x180000000ull);
    CHECK(v[4] >= v[2] + v[3] || v[2] >= v[4] + v[5]);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 12, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 0x8000000);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 14, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], hos.lay.stack_start);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 18, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], hos.cfg.program_id);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 6, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], hos.cfg.total_memory);
    t_heap(c, 0x400000);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 7, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK(c->x[1] >= 0x400000);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 11, 0, 3, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 11, 0, 4, 0, 0), KR_INVALID_COMBINATION);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 2, 0x1234, 0, 0, 0), KR_INVALID_HANDLE);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 9, 0, 0, 0, 0), 0);
    uint32_t rl = (uint32_t)c->x[1];
    CHECK_EQ(t_svc(c, SVC_GET_RESOURCE_LIMIT_LIMIT_VALUE, 0, rl, RES_THREADS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], hos.cfg.max_threads);
    CHECK_EQ(t_svc(c, SVC_GET_RESOURCE_LIMIT_CURRENT_VALUE, 0, rl, RES_THREADS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 1);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 25, HOS_CUR_THREAD, UINT64_MAX, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 999, 0, 0, 0, 0), KR_INVALID_ENUM_VALUE);
}

static rl_ctx *boot_layout(uint32_t type, const char *layout)
{
    rl_switch_declare_settings();
    if (rl_settings_set("kernel.layout", layout) != RL_SETTING_OK)
        return NULL;
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    cfg.address_space_type = type;
    return t_boot(&cfg);
}

static uint64_t info(rl_ctx *c, uint32_t id)
{
    return t_svc(c, SVC_GET_INFO, 0, id, HOS_CUR_PROCESS, 0, 0, 0) == 0 ? c->x[1] : UINT64_MAX;
}

static void compact_agrees(uint32_t type, uint64_t want_end)
{
    rl_ctx *c = boot_layout(type, "compact");
    CHECK(c && hos.compact);
    uint64_t as = info(c, 12), as_size = info(c, 13);
    CHECK_EQ(as, hos.lay.code_start);
    CHECK_EQ(as + as_size, want_end);
    CHECK_EQ(hos.vm.size, want_end);
    uint64_t regions[3][2] = { { info(c, 2), info(c, 3) }, { info(c, 4), info(c, 5) }, { info(c, 14), info(c, 15) } };
    CHECK(regions[0][1] >= regions[1][1]);
    for (int i = 0; i < 3; i++)
        CHECK(regions[i][0] >= as && regions[i][0] + regions[i][1] <= as + as_size);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap);
    t_meminfo mi = query(c, heap, want_end);
    CHECK_EQ(mi.addr, want_end);
    CHECK_EQ(mi.type, MS_INACCESSIBLE & 0xFF);
    mi = query(c, heap, want_end - 0x1000);
    CHECK_EQ(mi.type, 0);
    CHECK_EQ(mi.addr + mi.size, want_end);
    CHECK(hos.layout_use.region_info > 0);
    CHECK(hos.layout_use.near_end > 0);
    uint64_t at = 0;
    while (rl_hos_reserve(1ull << 30, 0x200000, &at) == KR_SUCCESS)
        CHECK(at + (1ull << 30) <= want_end);
}

TEST(compact_layout_36_bit_agrees)
{
    compact_agrees(1, 0x380000000ull + (4ull << 30));
}

TEST(compact_layout_39_bit_agrees)
{
    if (!T_PREREQUISITE("39-bit guest address space", rl_cfg()->address_bits != 36))
        return;
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    uint64_t code_end = (cfg.code_start + cfg.code_size + 0x1FFFFF) & ~0x1FFFFFull;
    compact_agrees(3, code_end + 0x180000000ull * 2 + 0x80000000ull * 2 + (16ull << 30));
}

TEST(compact_layout_keeps_the_console_alias_for_physical_memory)
{
    if (!T_PREREQUISITE("39-bit guest address space", rl_cfg()->address_bits != 36))
        return;
    rl_switch_declare_settings();
    CHECK_EQ(rl_settings_set("kernel.layout", "compact"), RL_SETTING_OK);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    cfg.address_space_type = 3;
    cfg.system_resource_size = 16u << 20;
    rl_ctx *c = t_boot(&cfg);
    CHECK(c && hos.compact);
    uint64_t alias = info(c, 2), alias_size = info(c, 3);
    CHECK_EQ(alias_size, 0x1000000000ull);
    CHECK_EQ(info(c, 4), alias + alias_size);
    uint64_t at = alias + alias_size - (12ull << 30);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, at, 0x10000, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_UNMAP_PHYSICAL_MEMORY, at, 0x10000, 0, 0, 0, 0), 0);
}

TEST(console_layout_keeps_the_console_regions)
{
    if (!T_PREREQUISITE("39-bit guest address space", rl_cfg()->address_bits != 36))
        return;
    rl_ctx *c = boot_layout(3, "console");
    CHECK(c && !hos.compact);
    CHECK_EQ(hos.vm.size, 1ull << 39);
    CHECK_EQ(info(c, 13), 0x7ff8000000ull);
    CHECK_EQ(info(c, 3), 0x1000000000ull);
    CHECK_EQ(hos.layout_use.region_info, 0);
}

#if defined(__linux__)
TEST(compact_layout_fails_at_boot_when_the_host_cannot_reserve_it)
{
    rl_switch_declare_settings();
    CHECK_EQ(rl_settings_set("kernel.layout", "compact"), RL_SETTING_OK);
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    cfg.address_space_type = 1;
    struct rlimit old;
    CHECK_EQ(getrlimit(RLIMIT_AS, &old), 0);
    struct rlimit tight = { 8ull << 30, old.rlim_max };
    CHECK_EQ(setrlimit(RLIMIT_AS, &tight), 0);
    int rc = rl_hos_init(&cfg);
    CHECK_EQ(setrlimit(RLIMIT_AS, &old), 0);
    CHECK_EQ(rc, -1);
}
#endif

TEST(layout_36_bit)
{
    rl_ctx *c = boot_layout(1, "console");
    CHECK_EQ(hos.vm.size, 1ull << 36);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 4, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK(c->x[1] + 0x180000000ull <= 1ull << 36);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK_EQ(heap, c->x[1] ? heap : 0);
    CHECK(!t_write(heap, 1).faulted);
}

TEST(shared_memory)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    hos_shmem *s = rl_hos_shmem_create(0x4000, HOS_PERM_R);
    CHECK(s);
    rl_hos_shmem_ptr(s)[5] = 0x42;
    uint32_t h;
    hos_lock();
    CHECK_EQ(hos_handle_add(&s->obj, &h), 0);
    hos_unlock();
    hos_kobj_unref(&s->obj);
    uint64_t at = t_free_map_addr();
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at, 0x4000, HOS_PERM_RW, 0, 0), KR_INVALID_PERMISSION);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at, 0x1000, HOS_PERM_R, 0, 0), KR_INVALID_SIZE);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, heap, 0x4000, HOS_PERM_R, 0, 0), KR_INVALID_MEM_RANGE);
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at, 0x4000, HOS_PERM_R, 0, 0), 0);
    CHECK_EQ(t_mem()[at + 5], 0x42);
    CHECK(t_write(at, 1).faulted);
    rl_hos_shmem_ptr(s)[6] = 0x43;
    CHECK_EQ(t_mem()[at + 6], 0x43);
    uint64_t at2 = at + 0x400000;
    CHECK_EQ(t_svc(c, SVC_MAP_SHARED_MEMORY, h, at2, 0x4000, HOS_PERM_R, 0, 0), 0);
    CHECK_EQ(t_mem()[at2 + 6], 0x43);
    rl_hos_shmem_ptr(s)[7] = 0x44;
    CHECK_EQ(t_mem()[at + 7], 0x44);
    CHECK_EQ(t_mem()[at2 + 7], 0x44);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, h, at2, 0x4000, 0, 0, 0), 0);
    CHECK_EQ(query(c, heap, at).type, MS_SHARED_MEMORY & 0xFF);
    CHECK_EQ(t_svc(c, SVC_UNMAP_SHARED_MEMORY, h, at, 0x4000, 0, 0, 0), 0);
    CHECK(t_read(at).faulted);
    CHECK_EQ(rl_hos_shmem_ptr(s)[6], 0x43);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, h, 0, 0, 0, 0, 0), 0);
}

TEST(transfer_memory)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t a = heap + 0x20000;
    CHECK_EQ(t_svc(c, SVC_CREATE_TRANSFER_MEMORY, 0, a, 0x4000, HOS_PERM_R, 0, 0), 0);
    uint32_t h = (uint32_t)c->x[1];
    t_meminfo mi = query(c, heap, a);
    CHECK_EQ(mi.attr, MA_BORROWED);
    CHECK_EQ(mi.perm, HOS_PERM_R);
    CHECK(t_write(a, 1).faulted);
    CHECK_EQ(t_svc(c, SVC_CREATE_TRANSFER_MEMORY, 0, a, 0x4000, HOS_PERM_R, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, h, 0, 0, 0, 0, 0), 0);
    mi = query(c, heap, a);
    CHECK_EQ(mi.attr, 0);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK(!t_write(a, 1).faulted);
    CHECK_EQ(t_svc(c, SVC_CREATE_TRANSFER_MEMORY, 0, a, 0x4000, HOS_PERM_W, 0, 0), KR_INVALID_PERMISSION);
}

TEST(main_stack_in_a_free_block_past_the_region_end)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    cfg.address_space_type = 1;
    rl_ctx *c = t_boot(&cfg);
    CHECK(c != NULL);
    CHECK_EQ(hos.lay.bits, 36u);
    uint64_t top = 0;
    CHECK_EQ(rl_hos_map_main_stack(0x100000, &top), 0u);
    CHECK(top <= hos.lay.stack_end && top - 0x100000 >= hos.lay.stack_start);
    CHECK(!t_write(top - 8, 1).faulted);
}

TEST(reserved_ranges_stay_out_of_the_guest_map)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t info = t_heap(c, 0x200000);
    uint64_t a = 0;
    CHECK_EQ(rl_hos_reserve(0x400000, 0x10000, &a), 0u);
    CHECK_EQ(a & 0xFFFF, 0);
    CHECK(a >= hos.lay.tlsio_end && a >= hos.lay.heap_end && a + 0x400000 <= hos.lay.aslr_end);
    t_meminfo mi = query(c, info, a);
    CHECK_EQ(mi.type, MS_INACCESSIBLE & 0xFF);
    CHECK_EQ(mi.perm, 0);
    CHECK(t_write(a, 1).faulted);
    CHECK_EQ(rl_hos_reserve_at(a, 0x1000), KR_INVALID_MEM_STATE);
    CHECK_EQ(rl_hos_reserved_set(a + 0x1000, 0x2000, RL_VM_RW, RL_VM_FRESH), 0);
    mi = query(c, info, a + 0x1000);
    CHECK_EQ(mi.type, MS_NORMAL & 0xFF);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK(!t_write(a + 0x1000, 1).faulted);
    CHECK_EQ(rl_hos_reserved_set(a + 0x1000, 0x2000, RL_VM_NONE, RL_VM_DISCARD), 0);
    CHECK_EQ(query(c, info, a + 0x1000).type, MS_INACCESSIBLE);
    CHECK(t_write(a + 0x1000, 1).faulted);
    uint64_t code = hos.lay.code_start + 0x1000000;
    CHECK_EQ(rl_hos_reserve_at(code, 0x4000), 0u);
    CHECK_EQ(query(c, info, code).type, MS_INACCESSIBLE);
}

TEST(data_cache_svcs_check_their_range)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK_EQ(t_svc(c, 0x2A, 0, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, 0x2B, heap + 3, 0x1000, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, 0x2B, heap, 0x200000, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, 0x2B, heap, 0, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, 0x2B, heap + 0x1FF000, 0x2000, 0, 0, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, 0x2B, UINT64_MAX - 0xFFF, 0x2000, 0, 0, 0, 0), KR_INVALID_MEM_STATE);
    for (uint32_t imm = 0x5D; imm <= 0x5F; imm++) {
        CHECK_EQ(t_svc(c, imm, HOS_CUR_PROCESS, heap, 0x1000, 0, 0, 0), 0);
        CHECK_EQ(t_svc(c, imm, HOS_CUR_PROCESS, heap, 0, 0, 0, 0), KR_INVALID_SIZE);
        CHECK_EQ(t_svc(c, imm, 0x1234, heap, 0x1000, 0, 0, 0), KR_INVALID_HANDLE);
        CHECK_EQ(t_svc(c, imm, HOS_CUR_PROCESS, heap + 0x200000, 0x1000, 0, 0, 0), KR_INVALID_MEM_STATE);
    }
}

static rl_ctx *boot_system_resource(uint64_t size)
{
    rl_hos_config cfg;
    rl_hos_default_config(&cfg);
    cfg.system_resource_size = size;
    return t_boot(&cfg);
}

TEST(map_physical_memory_backs_the_alias_region)
{
    rl_ctx *c = boot_system_resource(0x4000000);
    CHECK(c);
    CHECK_EQ(t_svc(c, SVC_GET_INFO, 0, 16, HOS_CUR_PROCESS, 0, 0, 0), 0);
    CHECK_EQ(c->x[1], 0x4000000);
    uint64_t alias = hos.lay.alias_start, info = t_heap(c, 0x200000);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias + 0x1000, 0x1000, 0, 0, 0, 0), 0);
    t_mem()[alias + 0x1000] = 7;
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias, 0x4000, 0, 0, 0, 0), 0);
    CHECK_EQ(t_mem()[alias + 0x1000], 7);
    CHECK_EQ(t_mem()[alias + 0x3000], 0);
    t_meminfo mi = query(c, info, alias);
    CHECK_EQ(mi.type, MS_HEAP & 0xFF);
    CHECK_EQ(mi.size, 0x4000);
    CHECK_EQ(mi.perm, HOS_PERM_RW);
    CHECK_EQ(t_svc(c, SVC_UNMAP_PHYSICAL_MEMORY, alias + 0x2000, 0x4000, 0, 0, 0, 0), 0);
    mi = query(c, info, alias + 0x2000);
    CHECK_EQ(mi.type, 0);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias + 0x1001, 0x1000, 0, 0, 0, 0), KR_INVALID_ADDRESS);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias, 0, 0, 0, 0, 0), KR_INVALID_SIZE);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, hos.lay.heap_start, 0x1000, 0, 0, 0, 0), KR_INVALID_MEM_RANGE);
    CHECK_EQ(t_svc(c, SVC_UNMAP_PHYSICAL_MEMORY, hos.lay.heap_start, 0x1000, 0, 0, 0, 0), KR_INVALID_MEM_RANGE);
}

TEST(map_memory_takes_physical_memory_like_heap)
{
    rl_ctx *c = boot_system_resource(0x4000000);
    CHECK(c);
    uint64_t alias = hos.lay.alias_start, stack = hos.lay.stack_start, info = t_heap(c, 0x200000);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias, 0x40000, 0, 0, 0, 0), 0);
    t_mem()[alias + 0x10] = 9;
    CHECK_EQ(t_svc(c, SVC_MAP_MEMORY, stack, alias, 0x40000, 0, 0, 0), 0);
    CHECK_EQ(t_mem()[stack + 0x10], 9);
    CHECK_EQ(query(c, info, stack).type, MS_STACK & 0xFF);
    CHECK_EQ(t_svc(c, SVC_UNMAP_PHYSICAL_MEMORY, alias, 0x40000, 0, 0, 0, 0), KR_INVALID_MEM_STATE);
    CHECK_EQ(t_svc(c, SVC_UNMAP_MEMORY, stack, alias, 0x40000, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_UNMAP_PHYSICAL_MEMORY, alias, 0x40000, 0, 0, 0, 0), 0);
}

TEST(map_physical_memory_charges_only_free_pages_against_the_process_limit)
{
    rl_ctx *c = boot_system_resource(0x4000000);
    CHECK(c);
    uint64_t alias = hos.lay.alias_start, used = hos_used_memory();
    hos.cfg.total_memory = used + 2 * HOS_PAGE;
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias + HOS_PAGE, HOS_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias, 3 * HOS_PAGE, 0, 0, 0, 0), KR_RES_LIMIT_EXCEEDED);
    CHECK_EQ(hos_used_memory(), used + HOS_PAGE);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias, 2 * HOS_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(hos_used_memory(), hos.cfg.total_memory);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias, HOS_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_UNMAP_PHYSICAL_MEMORY, alias, HOS_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, alias + 2 * HOS_PAGE, HOS_PAGE, 0, 0, 0, 0), 0);
    CHECK_EQ(hos_used_memory_walk(), hos.cfg.total_memory);
}

TEST(map_physical_memory_needs_a_system_resource)
{
    rl_ctx *c = boot_system_resource(0);
    CHECK(c);
    CHECK_EQ(t_svc(c, SVC_MAP_PHYSICAL_MEMORY, hos.lay.alias_start, 0x1000, 0, 0, 0, 0), KR_INVALID_STATE);
}

TEST(permission_locked_pages_keep_their_permission)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_ATTRIBUTE, heap, 0x1000, MA_PERMISSION_LOCKED, 0, 0, 0), KR_INVALID_COMBINATION);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_ATTRIBUTE, heap, 0x1000, MA_PERMISSION_LOCKED, MA_PERMISSION_LOCKED, 0, 0),
             KR_INVALID_MEM_STATE);
    uint64_t data = hos.cfg.code_start + 0x4000;
    CHECK_EQ(rl_hos_map_segment(data, 0x2000, HOS_PERM_RW, MS_CODE_MUTABLE), 0);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, data, 0x1000, HOS_PERM_R, 0, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_ATTRIBUTE, data, 0x1000, MA_PERMISSION_LOCKED, MA_PERMISSION_LOCKED, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, data, 0x1000, HOS_PERM_RW, 0, 0, 0), KR_INVALID_MEM_STATE);
}

TEST(get_info_used_memory_follows_every_map_change)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    CHECK(heap);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    uint64_t dst = hos.lay.stack_start + 0x100000;
    CHECK_EQ(t_svc(c, SVC_MAP_MEMORY, dst, heap + 0x10000, 0x4000, 0, 0, 0), 0);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    CHECK_EQ(t_svc(c, SVC_SET_MEMORY_PERMISSION, heap + 0x20000, 0x1000, HOS_PERM_R, 0, 0, 0), 0);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    CHECK_EQ(t_svc(c, SVC_UNMAP_MEMORY, dst, heap + 0x10000, 0x4000, 0, 0, 0), 0);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    CHECK_EQ(t_heap(c, 0x200000), heap);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    CHECK_EQ(t_heap(c, 0x600000), heap);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    uint64_t at = 0;
    CHECK_EQ(rl_hos_reserve(0x10000, 0, &at), KR_SUCCESS);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    CHECK_EQ(rl_hos_reserved_set(at + 0x4000, 0x8000, RL_VM_RW, RL_VM_FRESH), 0);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    CHECK_EQ(rl_hos_reserved_set(at + 0x6000, 0x8000, RL_VM_NONE, RL_VM_DISCARD), 0);
    CHECK_EQ(info(c, 7), hos_used_memory_walk());
    if (t_svc(c, SVC_MAP_PHYSICAL_MEMORY, hos.lay.alias_start, 0x200000, 0, 0, 0, 0) == 0) {
        CHECK_EQ(info(c, 7), hos_used_memory_walk());
        CHECK_EQ(t_svc(c, SVC_UNMAP_PHYSICAL_MEMORY, hos.lay.alias_start, 0x200000, 0, 0, 0, 0), 0);
        CHECK_EQ(info(c, 7), hos_used_memory_walk());
    }
    CHECK_EQ(info(c, 22), info(c, 7));
}

TEST(code_memory_views_share_bytes_and_the_slave_is_run_time_code)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    /* Two host pages at a host-page boundary: with 16 KiB host pages (macOS, RELIFT_HOST_PAGE) a smaller range
     * shares its host page with guest pages that stay readable, and the borrowed source is only unreadable
     * when the host page holds nothing else. */
    const uint64_t hp = hos.vm.host_page;
    uint64_t src = (heap + 0x20000 + hp - 1) & ~(hp - 1), size = 2 * hp;
    t_mem()[src + 5] = 0x5A;
    CHECK_EQ(t_svc(c, 0x4B, 0, src, size, 0, 0, 0), 0);
    uint32_t h = (uint32_t)c->x[1];
    CHECK(h != 0);
    CHECK(t_read(src).faulted);
    CHECK_EQ(t_svc(c, 0x4B, 0, src, size, 0, 0, 0), KR_INVALID_MEM_STATE);
    uint64_t rw = hos.lay.aslr_start + 0x40000000ull, rx = rw + 0x100000;
    CHECK_EQ(t_svc(c, 0x4C, h, 0, rw, size, HOS_PERM_R | HOS_PERM_X, 0), KR_INVALID_PERMISSION);
    CHECK_EQ(t_svc(c, 0x4C, h, 0, rw, size, HOS_PERM_RW, 0), 0);
    CHECK_EQ(t_svc(c, 0x4C, h, 1, rx, size, HOS_PERM_R | HOS_PERM_X, 0), 0);
    CHECK_EQ(t_mem()[rw + 5], 0x5A);
    CHECK_EQ(t_mem()[rx + 5], 0x5A);
    CHECK(!t_write(rw + hp, 0x77).faulted);
    CHECK_EQ(t_mem()[rx + hp], 0x77);
    CHECK(t_write(rx, 1).faulted);
    rl_cw_page p = rl_cw_query(rx);
    CHECK_EQ(p.kind, RL_CW_RUN);
    CHECK(rl_cw_checked(rx));
    CHECK_EQ(query(c, heap, rw).type, MS_GENERATED_CODE & 0xFF);
    CHECK_EQ(query(c, heap, rx).type, MS_CODE_OUT & 0xFF);
    CHECK_EQ(query(c, heap, rx).perm, HOS_PERM_R | HOS_PERM_X);
    CHECK_EQ(t_svc(c, 0x4C, h, 3, rx, size, 0, 0), 0);
    CHECK_EQ(rl_cw_query(rx).kind, RL_CW_NONE);
    CHECK_EQ(t_svc(c, 0x4C, h, 2, rw, size, 0, 0), 0);
    CHECK_EQ(t_svc(c, SVC_CLOSE_HANDLE, h, 0, 0, 0, 0, 0), 0);
    CHECK(!t_read(src).faulted);
    CHECK_EQ(t_mem()[src + hp], 0x77);
    CHECK_EQ(t_mem()[src + 5], 0x5A);
}

/* The callers a svcBreak names: the guest's frame records from x29 (each the caller's frame pointer, then its return
 * address), stopping at a null, unmapped, misaligned or non-ascending record, and at the limit. */
TEST(frame_chain_follows_guest_frame_records_until_they_end)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    uint64_t f[4] = { heap + 0x1000, heap + 0x1100, heap + 0x1300, 0 };
    uint64_t lr[3] = { 0x8001234, 0x8005678, 0xcb7813c };
    for (int i = 0; i < 3; i++) {
        memcpy(m + f[i], &f[i + 1], 8);
        memcpy(m + f[i] + 8, &lr[i], 8);
    }
    uint64_t out[8];
    CHECK_EQ(hos_frame_chain(f[0], out, 8), 3);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(out[i], lr[i]);
    CHECK_EQ(hos_frame_chain(f[0], out, 2), 2);
    CHECK_EQ(hos_frame_chain(0, out, 8), 0);
    CHECK_EQ(hos_frame_chain(f[0] + 4, out, 8), 0);
    uint64_t back = f[0];
    memcpy(m + f[1], &back, 8);
    CHECK_EQ(hos_frame_chain(f[0], out, 8), 2);
    uint64_t unmapped = 0x10;
    memcpy(m + f[1], &unmapped, 8);
    CHECK_EQ(hos_frame_chain(f[0], out, 8), 2);
}
