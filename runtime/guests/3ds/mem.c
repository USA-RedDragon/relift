/**
 * @file mem.c
 * @brief The process's address space as host mappings: the loaded code set,
 * the main thread's stack, the heap and the linear heap svcControlMemory
 * allocates, config memory and the shared page, the TLS pages, and memory
 * blocks. Every page is host data: the code set's text is readable (literal
 * pools) but never host-executable, since code is lifted.
 *
 * The map follows 3dbrew's Memory layout for an application on kernel 11.x:
 * code at 0x00100000, heap from 0x08000000, the main stack ending at
 * 0x10000000, shared memory blocks from 0x10000000, the linear heap from
 * 0x14000000, config memory at 0x1FF80000, the shared page at 0x1FF81000 and
 * thread-local storage from 0x1FF82000 in 0x200-byte slots.
 */
#include "ctr.h"
#include "relift/finish.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief Kernel and firmware version reported in config memory: 2.57.0 (system 11.17). */
#define KERNEL_VERSION 0x02390000u

/** @brief Milliseconds from 1900-01-01 to 1970-01-01. */
#define MS_1900_TO_1970 2208988800000ull
#define IPC_MAP_BASE 0x04000000u

static uint32_t vm_perm(uint32_t p)
{
    uint32_t r = 0;
    if (p & CTR_PERM_R)
        r |= RL_VM_R;
    if (p & CTR_PERM_W)
        r |= RL_VM_RW;
    if (p & CTR_PERM_X)
        r |= RL_VM_X | RL_VM_R;
    return r;
}

typedef struct ctr_heap_alias {
    struct ctr_heap_alias *next;
    uint32_t dst, src, size;
    rl_shm shm;
} ctr_heap_alias;

static uint32_t page_up(uint32_t v) { return (v + CTR_PAGE - 1u) & ~(CTR_PAGE - 1u); }

static int map(uint32_t addr, uint32_t size, uint32_t state, uint32_t perm)
{
    return rl_vm_set(&ctr_p.vm, addr, size, vm_perm(perm), ctr_tag(state, perm), RL_VM_FRESH);
}

static void kput32(uint32_t addr, uint32_t v)
{
    uint32_t le = rl_guest_order32(v);
    rl_vm_kernel_write(&ctr_p.vm, addr, &le, 4);
}

static void kput64(uint32_t addr, uint64_t v)
{
    kput32(addr, (uint32_t)v);
    kput32(addr + 4u, (uint32_t)(v >> 32));
}

static void config_memory(void)
{
    const ctr_runtime_profile *profile = ctr_p.profile;
    uint32_t a = CTR_CONFIG_MEM;
    kput32(a + 0x00, KERNEL_VERSION);
    kput32(a + 0x10, 2u);
    uint8_t env[2] = { 1u, 0u };
    rl_vm_kernel_write(&ctr_p.vm, a + 0x14, env, sizeof env);
    kput32(a + 0x18, 0x0000F297u);
    kput32(a + 0x30, profile->appmem_type);
    kput32(a + 0x40, profile->appmem_size);
    kput32(a + 0x44, profile->sysmem_size);
    kput32(a + 0x48, profile->basemem_size);
    kput32(a + 0x60, KERNEL_VERSION);
    kput32(a + 0x64, 2u);
    kput32(a + 0x68, 0x0000F297u);
}

void ctr_shared_page_update(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    uint64_t ms = (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u + MS_1900_TO_1970;
    uint64_t tick = ctr_ticks();
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t r = CTR_SHARED_PAGE + 0x20u + 0x20u * i;
        kput64(r + 0x00, ms);
        kput64(r + 0x08, tick);
        kput64(r + 0x10, CTR_TICK_HZ);
        kput64(r + 0x18, 0);
    }
}

static void shared_page(void)
{
    uint32_t a = CTR_SHARED_PAGE;
    kput32(a + 0x00, 0u);
    uint8_t hw[2] = { 1u, 0u };
    rl_vm_kernel_write(&ctr_p.vm, a + 0x04, hw, sizeof hw);
    ctr_shared_page_update();
    uint8_t mac[6] = { 0x40, 0xD2, 0x8A, 0x00, 0x00, 0x01 };
    rl_vm_kernel_write(&ctr_p.vm, a + 0x60, mac, sizeof mac);
    uint8_t battery[3] = { 0u, 1u, 0u };
    rl_vm_kernel_write(&ctr_p.vm, a + 0x84, battery, sizeof battery);
}

static void memblock_drop(ctr_obj *o);

static int map_fresh_private(uint32_t addr, uint32_t size)
{
    const uint32_t perm = CTR_PERM_R | CTR_PERM_W;
    if (ctr_p.vm.host_page != CTR_PAGE || !size)
        return map(addr, size, CTR_MS_PRIVATE, perm);
    const uint32_t pages = size / CTR_PAGE;
    ctr_memblock *b = ctr_obj_new(CTR_K_MEMBLOCK, sizeof *b + pages);
    if (!b)
        return map(addr, size, CTR_MS_PRIVATE, perm);
    b->o.drop = memblock_drop;
    if (rl_shm_create(&b->shm, size) != 0) {
        ctr_obj_unref(&b->o);
        return map(addr, size, CTR_MS_PRIVATE, perm);
    }
    b->has_shm = true;
    if (rl_vm_map_shm(&ctr_p.vm, addr, size, &b->shm) != 0) {
        ctr_obj_unref(&b->o);
        return map(addr, size, CTR_MS_PRIVATE, perm);
    }
    if (rl_vm_set(&ctr_p.vm, addr, size, RL_VM_RW, ctr_tag(CTR_MS_PRIVATE, perm), RL_VM_KEEP) != 0) {
        if (rl_vm_set(&ctr_p.vm, addr, size, RL_VM_NONE, ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0)
            rl_stop("3ds", "cannot roll back fresh private backing");
        ctr_obj_unref(&b->o);
        return -1;
    }
    b->mapped = addr;
    b->size = size;
    b->live_pages = pages;
    b->next_backing = ctr_p.private_backings;
    ctr_p.private_backings = b;
    return 0;
}

static void retire_private_pages(uint32_t addr, uint32_t size)
{
    if (!size)
        return;
    ctr_memblock **link = &ctr_p.private_backings;
    while (*link) {
        ctr_memblock *b = *link;
        const uint64_t end = (uint64_t)addr + size, backing_end = (uint64_t)b->mapped + b->size;
        if (addr < backing_end && b->mapped < end) {
            const uint32_t first = addr <= b->mapped ? 0 : (addr - b->mapped) / CTR_PAGE;
            const uint32_t last = (uint32_t)((end < backing_end ? end : backing_end) - b->mapped) / CTR_PAGE;
            for (uint32_t page = first; page < last; page++) {
                if (!b->retired[page]) {
                    b->retired[page] = 1;
                    b->live_pages--;
                }
            }
        }
        if (b->live_pages) {
            link = &b->next_backing;
        } else {
            *link = b->next_backing;
            ctr_obj_unref(&b->o);
        }
    }
}

static bool can_back_image_data(const ctr_segment *segs, uint32_t count, uint32_t index, uint32_t size)
{
    const ctr_segment *s = &segs[index];
    const uint64_t end = (uint64_t)s->addr + size;
    if (ctr_p.vm.host_page != CTR_PAGE || s->perm != (CTR_PERM_R | CTR_PERM_W) ||
        !s->addr || (s->addr & (CTR_PAGE - 1u)) || end > IPC_MAP_BASE)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        if (i != index && segs[i].size && segs[i].addr < end &&
            (uint64_t)segs[i].addr + page_up(segs[i].size) > s->addr)
            return false;
    }
    return true;
}

int ctr_mem_init(const ctr_segment *segs, uint32_t count, uint32_t stack_size)
{
    if (rl_vm_init(&ctr_p.vm, 32, 0) != 0)
        return -1;
    ctr_p.vm_ready = true;
    for (uint32_t i = 0; i < count; i++) {
        const ctr_segment *s = &segs[i];
        uint32_t size = page_up(s->size);
        if (!size)
            continue;
        uint32_t state = s->perm & CTR_PERM_X ? CTR_MS_CODE : CTR_MS_PRIVATE;
        const bool backed = can_back_image_data(segs, count, i, size);
        if ((backed ? map_fresh_private(s->addr, size) : map(s->addr, size, state, s->perm | CTR_PERM_W)) != 0)
            goto fail;
        if (s->len && rl_vm_kernel_write_checked(&ctr_p.vm, s->addr, s->bytes, s->len) != 0)
            goto fail;
        if (!(s->perm & CTR_PERM_W) &&
            rl_vm_set(&ctr_p.vm, s->addr, size, vm_perm(s->perm), ctr_tag(state, s->perm), RL_VM_KEEP) != 0)
            goto fail;
        ctr_p.committed += size;
    }
    stack_size = page_up(stack_size ? stack_size : 0x4000u);
    ctr_p.stack_bottom = CTR_STACK_TOP - stack_size;
    retire_private_pages(ctr_p.stack_bottom, stack_size);
    int stack_rc = ctr_p.stack_bottom >= CTR_HEAP_BASE ? map_fresh_private(ctr_p.stack_bottom, stack_size) :
                   map(ctr_p.stack_bottom, stack_size, CTR_MS_PRIVATE, CTR_PERM_R | CTR_PERM_W);
    if (stack_rc != 0)
        goto fail;
    ctr_p.committed += stack_size;
    if (map(0x1FF40000u, 0x40000u, CTR_MS_STATIC, CTR_PERM_R | CTR_PERM_W) != 0)
        goto fail;
    if (map(CTR_CONFIG_MEM, CTR_PAGE, CTR_MS_SHARED, CTR_PERM_R) != 0 ||
        map(CTR_SHARED_PAGE, CTR_PAGE, CTR_MS_SHARED, CTR_PERM_R | CTR_PERM_W) != 0)
        goto fail;
    config_memory();
    shared_page();
    ctr_p.linear_next = ctr_p.profile->linear_base;
    return 0;

fail:
    ctr_mem_fini();
    return -1;
}

void ctr_mem_release_backings(void)
{
    while (ctr_p.private_backings) {
        ctr_memblock *b = ctr_p.private_backings;
        ctr_p.private_backings = b->next_backing;
        rl_shm_destroy(&b->shm);
        b->has_shm = false;
        ctr_obj_unref(&b->o);
    }
    while (ctr_p.mapped_blocks) {
        ctr_memblock *b = ctr_p.mapped_blocks;
        ctr_p.mapped_blocks = b->next_backing;
        b->next_backing = NULL;
        ctr_obj_unref(&b->o);
    }
}

void ctr_mem_fini(void)
{
    if (ctr_p.vm_ready)
        rl_vm_destroy(&ctr_p.vm);
    ctr_p.vm_ready = false;
    ctr_mem_release_backings();
    while (ctr_p.heap_aliases) {
        ctr_heap_alias *a = ctr_p.heap_aliases;
        ctr_p.heap_aliases = a->next;
        rl_shm_destroy(&a->shm);
        free(a);
    }
}

int ctr_tls_map(uint32_t tls)
{
    uint32_t page = tls & ~(CTR_PAGE - 1u);
    rl_vm_block b = rl_vm_query(&ctr_p.vm, page);
    if (b.perm & RL_VM_W)
        return 0;
    return map(page, CTR_PAGE, CTR_MS_LOCKED, CTR_PERM_R | CTR_PERM_W);
}

bool ctr_mem_ok(uint32_t addr, uint32_t size, bool write)
{
    uint64_t end = (uint64_t)addr + size;
    uint64_t a = addr & ~(uint64_t)(CTR_PAGE - 1u);
    if (!size)
        return true;
    if (!ctr_p.vm_ready || end > (uint64_t)UINT32_MAX + 1u)
        return false;
    while (a < end) {
        rl_vm_block b = rl_vm_query(&ctr_p.vm, a);
        if (!(b.perm & RL_VM_R) || (write && !(b.perm & RL_VM_W)))
            return false;
        a = b.addr + b.size;
    }
    return true;
}

bool ctr_read(uint32_t addr, void *dst, uint32_t size)
{
    return !size || (ctr_mem_ok(addr, size, false) && rl_vm_kernel_read_checked(&ctr_p.vm, dst, addr, size) == 0);
}

bool ctr_write(uint32_t addr, const void *src, uint32_t size)
{
    return !size || (ctr_mem_ok(addr, size, true) && rl_vm_kernel_write_checked(&ctr_p.vm, addr, src, size) == 0);
}

uint32_t ctr_read32(uint32_t addr)
{
    uint32_t v = 0;
    ctr_read(addr, &v, 4);
    return rl_guest_order32(v);
}

void ctr_write32(uint32_t addr, uint32_t v)
{
    uint32_t le = rl_guest_order32(v);
    ctr_write(addr, &le, 4);
}

/** @brief Whether every page of [addr, addr + size) has state. */
static bool all_state(uint32_t addr, uint32_t size, uint32_t state)
{
    uint64_t end = (uint64_t)addr + size;
    uint64_t a = addr;
    while (a < end) {
        rl_vm_block b = rl_vm_query(&ctr_p.vm, a);
        if ((b.tag & 0xFFu) != state)
            return false;
        a = b.addr + b.size;
    }
    return true;
}

static bool ipc_backing_contains(const ctr_memblock *b, uint32_t source, uint32_t size)
{
    return b->has_shm && !b->private_map && b->mapped && source >= b->mapped &&
           (uint64_t)source + size <= (uint64_t)b->mapped + b->size;
}

static ctr_memblock *ipc_shared_source(uint32_t source, uint32_t size)
{
    if (all_state(source, size, CTR_MS_PRIVATE)) {
        for (ctr_memblock *b = ctr_p.private_backings; b; b = b->next_backing) {
            if (!ipc_backing_contains(b, source, size))
                continue;
            const uint32_t offset = source - b->mapped;
            const uint32_t first = offset / CTR_PAGE, last = page_up(offset + size) / CTR_PAGE;
            if (!memchr(b->retired + first, 1, last - first))
                return b;
        }
    }
    if (!all_state(source, size, CTR_MS_SHARED))
        return NULL;
    for (ctr_memblock *b = ctr_p.mapped_blocks; b; b = b->next_backing) {
        if (ipc_backing_contains(b, source, size))
            return b;
    }
    return NULL;
}

static bool ipc_copy_edge(uint32_t dst, uint32_t src, uint32_t size)
{
    uint8_t data[CTR_PAGE];
    return !size || (ctr_read(src, data, size) && ctr_write(dst, data, size));
}

static bool ipc_map_abort(ctr_ipc_mapping *m, const char *failure)
{
    if (ctr_ipc_unmap(m))
        *m = (ctr_ipc_mapping){0};
    m->failure = failure;
    return false;
}

bool ctr_ipc_map(ctr_ipc_mapping *m, uint32_t source, uint32_t descriptor)
{
    *m = (ctr_ipc_mapping){0};
    const uint32_t base = IPC_MAP_BASE, end = CTR_HEAP_BASE;
    const uint32_t offset = source & (CTR_PAGE - 1u), size = descriptor >> 4;
    if (ctr_p.vm.host_page != CTR_PAGE) {
        m->failure = "mapped IPC buffers require 4 KiB host pages";
        return false;
    }
    if (!size || size > end - base - 2u * CTR_PAGE ||
        (uint64_t)source + size > UINT32_MAX || !ctr_mem_ok(source, size, (descriptor & 0xFu) == 0xCu))
        return false;
    uint32_t head = offset ? CTR_PAGE - offset : 0;
    if (head > size)
        head = size;
    const uint32_t tail = (size - head) & (CTR_PAGE - 1u);
    const uint32_t middle = size - head - tail;
    if (!middle && head && tail)
        return false;
    ctr_memblock *shared = ipc_shared_source(source, size);
    if (!shared) {
        if (middle || !all_state(source, size, CTR_MS_PRIVATE))
            return false;
        if (source + size > base) {
            if (source >= CTR_HEAP_BASE)
                m->failure = "cannot establish backing for an IPC heap fragment";
            return false;
        }
    }
    const uint32_t span = page_up(offset + size);
    for (uint32_t guard = base; guard + span + 2u * CTR_PAGE <= end; guard += CTR_PAGE) {
        if (!all_state(guard, span + 2u * CTR_PAGE, CTR_MS_FREE))
            continue;
        const uint32_t page = guard + CTR_PAGE, target = page + offset;
        const uint32_t last = size - tail, rw = CTR_PERM_R | CTR_PERM_W;
        const uint32_t backing_offset = shared ? source - shared->mapped : 0;
        ctr_obj *owner = shared ? &shared->o : NULL;
        if (owner)
            ctr_obj_ref(owner);
        *m = (ctr_ipc_mapping){ .source = source, .target = target, .descriptor = descriptor,
                                .span = span, .head = head, .tail = tail,
                                .backing_offset = backing_offset, .shared_owner = owner };
        if (head && map(page, CTR_PAGE, CTR_MS_SHARED, rw) != 0)
            return ipc_map_abort(m, "cannot allocate IPC head page");
        if (tail && map(target + last, CTR_PAGE, CTR_MS_SHARED, rw) != 0)
            return ipc_map_abort(m, "cannot allocate IPC tail page");
        if (middle && rl_vm_map_shm_range(&ctr_p.vm, target + head, middle, &shared->shm,
                                         backing_offset + head) != 0)
            return ipc_map_abort(m, "cannot alias IPC whole pages");
        if (middle && rl_vm_set(&ctr_p.vm, target + head, middle, RL_VM_RW,
                                ctr_tag(CTR_MS_SHARED, rw), RL_VM_KEEP) != 0)
            return ipc_map_abort(m, "cannot tag IPC whole pages");
        if (!ipc_copy_edge(target, source, head))
            return ipc_map_abort(m, "cannot copy IPC head page");
        if (!ipc_copy_edge(target + last, source + last, tail))
            return ipc_map_abort(m, "cannot copy IPC tail page");
        return true;
    }
    return false;
}

bool ctr_ipc_can_copy_back(const ctr_ipc_mapping *m)
{
    const uint32_t size = m->descriptor >> 4;
    if (!ctr_mem_ok(m->source, size, true))
        return false;
    if (m->shared_owner && (m->head || m->tail)) {
        const ctr_memblock *current = ipc_shared_source(m->source, size);
        return current && &current->o == m->shared_owner && m->source - current->mapped == m->backing_offset;
    }
    return true;
}

bool ctr_ipc_copy_back(const ctr_ipc_mapping *m)
{
    const uint32_t last = (m->descriptor >> 4) - m->tail;
    return ipc_copy_edge(m->source, m->target, m->head) &&
           ipc_copy_edge(m->source + last, m->target + last, m->tail);
}

bool ctr_ipc_unmap(const ctr_ipc_mapping *m)
{
    const uint32_t page = m->target & ~(CTR_PAGE - 1u);
    if (!ctr_p.vm_ready || rl_vm_set(&ctr_p.vm, page, m->span, RL_VM_NONE,
                                    ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0)
        return false;
    ctr_obj_unref(m->shared_owner);
    return true;
}

enum { OP_FREE = 1, OP_RESERVE = 2, OP_COMMIT = 3, OP_MAP = 4, OP_UNMAP = 5, OP_PROTECT = 6, OP_LINEAR = 0x10000 };

static bool heap_alias_map(uint32_t dst, uint32_t src, uint32_t size, uint32_t perm)
{
    if ((perm != CTR_PERM_R && perm != (CTR_PERM_R | CTR_PERM_W)) ||
        !all_state(src, size, CTR_MS_PRIVATE) || !ctr_mem_ok(src, size, true) ||
        !all_state(dst, size, CTR_MS_FREE))
        return false;
    ctr_heap_alias *a = calloc(1, sizeof *a);
    if (!a)
        return false;
    if (rl_shm_create(&a->shm, size) != 0) {
        free(a);
        return false;
    }
    if (rl_vm_kernel_read_checked(&ctr_p.vm, a->shm.host, src, size) != 0 ||
        rl_vm_map_shm(&ctr_p.vm, dst, size, &a->shm) != 0)
        goto fail;
    if (rl_vm_set(&ctr_p.vm, dst, size, vm_perm(perm), ctr_tag(CTR_MS_ALIAS, perm), RL_VM_KEEP) != 0 ||
        rl_vm_map_shm(&ctr_p.vm, src, size, &a->shm) != 0)
        goto discard_dst;
    retire_private_pages(src, size);
    if (rl_vm_set(&ctr_p.vm, src, size, RL_VM_NONE, ctr_tag(CTR_MS_ALIASED, 0), RL_VM_KEEP) != 0) {
        if (rl_vm_host_reapply(&ctr_p.vm, src, size) != 0)
            rl_stop("3ds", "cannot restore private heap protection after remap");
        goto discard_dst;
    }
    a->dst = dst;
    a->src = src;
    a->size = size;
    a->next = ctr_p.heap_aliases;
    ctr_p.heap_aliases = a;
    return true;

discard_dst:
    if (rl_vm_set(&ctr_p.vm, dst, size, RL_VM_NONE, ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0)
        rl_stop("3ds", "cannot discard failed heap alias destination");
fail:
    rl_shm_destroy(&a->shm);
    free(a);
    return false;
}

static bool heap_alias_unmap(uint32_t dst, uint32_t src, uint32_t size)
{
    ctr_heap_alias **link = &ctr_p.heap_aliases;
    while (*link && ((*link)->src != src || (*link)->dst != dst || (*link)->size != size))
        link = &(*link)->next;
    ctr_heap_alias *a = *link;
    if (!a || !all_state(dst, size, CTR_MS_ALIAS) || !all_state(src, size, CTR_MS_ALIASED))
        return false;
    if (rl_vm_set(&ctr_p.vm, dst, size, RL_VM_NONE, ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0 ||
        rl_vm_set(&ctr_p.vm, src, size, RL_VM_NONE, ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0 ||
        map(src, size, CTR_MS_PRIVATE, CTR_PERM_R | CTR_PERM_W) != 0 ||
        rl_vm_kernel_write_checked(&ctr_p.vm, src, a->shm.host, size) != 0)
        return false;
    *link = a->next;
    rl_shm_destroy(&a->shm);
    free(a);
    return true;
}

bool ctr_heap_alias_change(uint32_t op, uint32_t dst, uint32_t src, uint32_t size, uint32_t perm)
{
    if (ctr_p.current[2] != 1 || !size || ((dst | src | size) & (ctr_p.vm.host_page - 1u)) ||
        src < CTR_HEAP_BASE || (uint64_t)src + size > ctr_p.stack_bottom ||
        dst < CTR_SHARED_BASE || (uint64_t)dst + size > CTR_SHARED_END)
        return false;
    if (op == OP_MAP)
        return heap_alias_map(dst, src, size, perm);
    return op == OP_UNMAP && !perm && heap_alias_unmap(dst, src, size);
}

static bool linear_range(uint32_t base, uint32_t limit, uint32_t at, uint32_t size)
{
    return at >= base && (uint64_t)(at - base) + size <= limit;
}

bool ctr_linear_range(uint32_t at, uint32_t size)
{
    return linear_range(ctr_p.profile->linear_base, ctr_p.profile->linear_size, at, size);
}

static bool linear_alloc_range(uint32_t at, uint32_t size)
{
    return linear_range(ctr_p.profile->linear_base, ctr_p.profile->linear_alloc_size, at, size);
}

uint32_t ctr_linear_phys_offset(void) { return CTR_FCRAM_PHYS - ctr_p.profile->linear_base; }

uint32_t ctr_linear_to_phys(uint32_t address)
{
    return ctr_linear_range(address, 1) ? address + ctr_linear_phys_offset() : 0;
}

uint32_t ctr_linear_from_phys(uint32_t address, uint32_t size)
{
    return linear_range(CTR_FCRAM_PHYS, ctr_p.profile->linear_size, address, size) ? address - ctr_linear_phys_offset() : 0;
}

static uint32_t alloc_linear(uint32_t size, uint32_t perm, uint32_t *out)
{
    if (!linear_alloc_range(ctr_p.linear_next, size))
        return CTR_OUT_OF_MEMORY;
    uint32_t a = ctr_p.linear_next;
    if (!all_state(a, size, CTR_MS_FREE) || map(a, size, CTR_MS_CONTINUOUS, perm) != 0)
        return CTR_OUT_OF_MEMORY;
    ctr_p.linear_next += size;
    ctr_p.committed += size;
    *out = a;
    return CTR_OK;
}

uint32_t ctr_control_memory(uint32_t op, uint32_t addr0, uint32_t addr1, uint32_t size, uint32_t perm, uint32_t *out)
{
    (void)addr1;
    *out = 0;
    if ((addr0 | size) & (CTR_PAGE - 1u))
        return (addr0 & (CTR_PAGE - 1u)) ? CTR_INVALID_ADDRESS : CTR_INVALID_SIZE;
    perm &= CTR_PERM_R | CTR_PERM_W;
    uint32_t kind = op & 0xFFu;
    bool linear = (op & OP_LINEAR) != 0;
    if (kind == OP_COMMIT && linear) {
        if (ctr_p.committed + size > ctr_p.limit[1])
            return CTR_OUT_OF_MEMORY;
        if (addr0 == 0)
            return alloc_linear(size, perm, out);
        if (!linear_alloc_range(addr0, size) || !all_state(addr0, size, CTR_MS_FREE))
            return CTR_INVALID_ADDRESS;
        if (map(addr0, size, CTR_MS_CONTINUOUS, perm) != 0)
            return CTR_OUT_OF_MEMORY;
        ctr_p.committed += size;
        if (addr0 + size > ctr_p.linear_next)
            ctr_p.linear_next = addr0 + size;
        *out = addr0;
        return CTR_OK;
    }
    if (kind == OP_COMMIT) {
        if (addr0 < CTR_HEAP_BASE || addr0 + (uint64_t)size > CTR_HEAP_END)
            return CTR_INVALID_ADDRESS;
        if (!all_state(addr0, size, CTR_MS_FREE))
            return CTR_INVALID_ADDRESS;
        if (ctr_p.committed + size > ctr_p.limit[1])
            return CTR_OUT_OF_MEMORY;
        int rc = perm == (CTR_PERM_R | CTR_PERM_W) ? map_fresh_private(addr0, size) :
                 map(addr0, size, CTR_MS_PRIVATE, perm);
        if (rc != 0)
            return CTR_OUT_OF_MEMORY;
        ctr_p.committed += size;
        *out = addr0;
        return CTR_OK;
    }
    if (kind == OP_FREE) {
        bool heap = addr0 >= CTR_HEAP_BASE && addr0 + (uint64_t)size <= CTR_HEAP_END && all_state(addr0, size, CTR_MS_PRIVATE);
        bool lin = ctr_linear_range(addr0, size) && all_state(addr0, size, CTR_MS_CONTINUOUS);
        if (!heap && !lin)
            return CTR_INVALID_ADDRESS;
        if (rl_vm_set(&ctr_p.vm, addr0, size, RL_VM_NONE, ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0)
            return CTR_INVALID_ADDRESS;
        if (heap)
            retire_private_pages(addr0, size);
        ctr_p.committed -= size;
        *out = addr0;
        return CTR_OK;
    }
    if (kind == OP_PROTECT) {
        rl_vm_block b = rl_vm_query(&ctr_p.vm, addr0);
        uint32_t state = (uint32_t)(b.tag & 0xFFu);
        if (state != CTR_MS_PRIVATE && state != CTR_MS_CONTINUOUS && state != CTR_MS_ALIAS)
            return CTR_INVALID_ADDRESS;
        if (state == CTR_MS_CONTINUOUS && !ctr_linear_range(addr0, size))
            return CTR_INVALID_ADDRESS;
        if (!all_state(addr0, size, state) ||
            rl_vm_set(&ctr_p.vm, addr0, size, vm_perm(perm), ctr_tag(state, perm), RL_VM_KEEP) != 0)
            return CTR_INVALID_ADDRESS;
        *out = addr0;
        return CTR_OK;
    }
    return CTR_INVALID_COMBINATION;
}

uint32_t ctr_query_memory(uint32_t addr, uint32_t out[4])
{
    rl_vm_block b = rl_vm_query(&ctr_p.vm, addr);
    out[0] = (uint32_t)b.addr;
    out[1] = (uint32_t)b.size;
    out[2] = (uint32_t)(b.tag >> 8) & 7u;
    out[3] = (uint32_t)(b.tag & 0xFFu);
    return CTR_OK;
}

/** @brief A retained subrange, addressed relative to its original allocation,
 * not the guest address that may since have been reused. */
typedef struct ctr_backing_run {
    ctr_memblock *owner;
    uint32_t offset, size;
} ctr_backing_run;

static bool retain_runs(ctr_memblock *b)
{
    uint32_t used = 0, capacity = 0;
    for (uint32_t at = 0; at < b->size;) {
        uint32_t addr = b->addr + at;
        ctr_memblock *owner = ipc_shared_source(addr, CTR_PAGE);
        if (!owner) {
            used = 0;
            break;
        }
        uint32_t offset = addr - owner->mapped;
        uint32_t size = owner->size - offset;
        if (size > b->size - at)
            size = b->size - at;
        if (owner->live_pages) {
            const uint8_t *begin = owner->retired + offset / CTR_PAGE;
            const uint8_t *hole = memchr(begin, 1, size / CTR_PAGE);
            if (hole)
                size = (uint32_t)(hole - begin) * CTR_PAGE;
        }
        if (used == capacity) {
            capacity = capacity ? 2 * capacity : 4;
            ctr_backing_run *next = realloc(b->runs, sizeof *next * capacity);
            if (!next)
                return false;
            b->runs = next;
        }
        b->runs[used++] = (ctr_backing_run){owner, offset, size};
        at += size;
    }
    for (uint32_t i = 0; i < used; ++i)
        ctr_obj_ref(&b->runs[i].owner->o);
    b->run_count = used;
    if (!used) {
        free(b->runs);
        b->runs = NULL;
    }
    return true;
}

static bool write_part(ctr_memblock *owner, uint32_t pos, const void *data, uint32_t size)
{
    if (!owner || !owner->has_shm || pos > owner->size || size > owner->size - pos)
        return false;
    if (owner->private_map)
        return owner->mapped && rl_vm_kernel_write_checked(&ctr_p.vm, owner->mapped + pos, data, size) == 0;
    memcpy((uint8_t *)owner->shm.host + pos, data, size);
    return true;
}

bool ctr_memblock_write(ctr_memblock *b, uint32_t offset, const void *data, uint32_t size)
{
    if (!(b->other_perm & CTR_PERM_W) || offset > b->size || size > b->size - offset)
        return false;
    if (!b->run_count)
        return write_part(b->has_shm ? b : b->backing, b->backing_offset + offset, data, size);
    const uint8_t *src = data;
    for (uint32_t i = 0; i < b->run_count && size; ++i) {
        const ctr_backing_run *run = &b->runs[i];
        if (offset >= run->size) {
            offset -= run->size;
            continue;
        }
        uint32_t part = run->size - offset;
        if (part > size)
            part = size;
        if (!write_part(run->owner, run->offset + offset, src, part))
            return false;
        src += part;
        size -= part;
        offset = 0;
    }
    return !size;
}

static void memblock_drop(ctr_obj *o)
{
    ctr_memblock *b = (ctr_memblock *)o;
    for (uint32_t i = 0; i < b->run_count; ++i)
        ctr_obj_unref(&b->runs[i].owner->o);
    free(b->runs);
    if (b->backing)
        ctr_obj_unref(&b->backing->o);
    if (b->has_shm)
        rl_shm_destroy(&b->shm);
}

uint32_t ctr_memblock_create(uint32_t addr, uint32_t size, uint32_t my_perm, uint32_t other_perm, uint32_t *out)
{
    if ((addr | size) & (CTR_PAGE - 1u) || !size)
        return addr & (CTR_PAGE - 1u) ? CTR_INVALID_ADDRESS : CTR_INVALID_SIZE;
    if (addr && !ctr_mem_ok(addr, size, false))
        return CTR_INVALID_ADDRESS;
    ctr_memblock *b = ctr_obj_new(CTR_K_MEMBLOCK, sizeof *b);
    if (!b)
        return CTR_OUT_OF_MEMORY;
    b->o.drop = memblock_drop;
    b->addr = addr;
    b->size = size;
    b->my_perm = my_perm;
    b->other_perm = other_perm;
    if (addr && ctr_mem_ok(addr, size, true)) {
        b->backing = ipc_shared_source(addr, size);
        if (b->backing) {
            b->backing_offset = addr - b->backing->mapped;
            ctr_obj_ref(&b->backing->o);
        } else if (size > CTR_PAGE && !retain_runs(b)) {
            ctr_obj_unref(&b->o);
            return CTR_OUT_OF_MEMORY;
        }
    }
    if (!addr) {
        if (rl_shm_create(&b->shm, size) != 0) {
            ctr_obj_unref(&b->o);
            return CTR_OUT_OF_MEMORY;
        }
        b->has_shm = true;
    }
    uint32_t r = ctr_handle_add(&b->o, out);
    ctr_obj_unref(&b->o);
    return r;
}

uint32_t ctr_memblock_map(ctr_memblock *b, uint32_t addr, uint32_t perm)
{
    if (addr & (CTR_PAGE - 1u))
        return CTR_INVALID_ADDRESS;
    if (!b->has_shm) {
        if (addr == b->addr)
            return CTR_OK;
        return CTR_INVALID_COMBINATION;
    }
    if (!addr && b->fixed)
        addr = b->fixed;
    bool fixed = b->fixed && addr == b->fixed;
    if (b->mapped)
        return fixed ? CTR_INVALID_ADDRESS_STATE : CTR_INVALID_COMBINATION;
    if (!fixed && (addr < CTR_SHARED_BASE || addr + (uint64_t)b->size > CTR_SHARED_END))
        return CTR_INVALID_ADDRESS;
    if (!all_state(addr, b->size, CTR_MS_FREE))
        return fixed ? CTR_INVALID_ADDRESS_STATE : CTR_INVALID_ADDRESS;
    if (perm == CTR_PERM_DONTCARE)
        perm = b->other_perm;
    perm &= CTR_PERM_R | CTR_PERM_W;
    const bool private_map = rl_vm_map_shm(&ctr_p.vm, addr, b->size, &b->shm) != 0;
    if (rl_vm_set(&ctr_p.vm, addr, b->size, vm_perm(perm), ctr_tag(CTR_MS_SHARED, perm),
                  private_map ? RL_VM_FRESH : RL_VM_KEEP) != 0 ||
        (private_map && rl_vm_kernel_write_checked(&ctr_p.vm, addr, b->shm.host, b->size) != 0)) {
        if (rl_vm_set(&ctr_p.vm, addr, b->size, RL_VM_NONE, ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0)
            return CTR_MEMBLOCK_MAP_ROLLBACK_ERROR;
        return CTR_MEMBLOCK_MAP_HOST_ERROR;
    }
    b->private_map = private_map;
    b->mapped = addr;
    b->next_backing = ctr_p.mapped_blocks;
    ctr_p.mapped_blocks = b;
    ctr_obj_ref(&b->o);
    return CTR_OK;
}

uint8_t *ctr_memblock_host(ctr_memblock *b)
{
    if (!b->has_shm)
        return NULL;
    return b->private_map ? (uint8_t *)ctr_p.vm.base + b->mapped : b->shm.host;
}

uint32_t ctr_memblock_unmap(ctr_memblock *b, uint32_t addr)
{
    if (!b->has_shm)
        return addr == b->addr ? CTR_OK : CTR_INVALID_ADDRESS;
    if (!b->mapped || addr != b->mapped)
        return CTR_INVALID_ADDRESS;
    if (b->private_map)
        rl_vm_kernel_read(&ctr_p.vm, b->shm.host, addr, b->size);
    if (rl_vm_set(&ctr_p.vm, addr, b->size, RL_VM_NONE, ctr_tag(CTR_MS_FREE, 0), RL_VM_DISCARD) != 0)
        return CTR_INVALID_ADDRESS_STATE;
    ctr_memblock **link = &ctr_p.mapped_blocks;
    while (*link != b)
        link = &(*link)->next_backing;
    *link = b->next_backing;
    b->next_backing = NULL;
    b->private_map = false;
    b->mapped = 0;
    ctr_obj_unref(&b->o);
    return CTR_OK;
}
