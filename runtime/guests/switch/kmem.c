/**
 * @file kmem.c
 * @brief Process memory: region layout, heap, permissions, svcMapMemory,
 * svcQueryMemory, shared and transfer memory, module segments and TLS pages.
 *
 * Region sizes, the order of checks and the result codes follow Ryujinx (MIT)
 * KPageTableBase and Syscall.
 */
#include "hos.h"

#include <relift/settings.h>

#include <stdlib.h>
#include <string.h>

#define REGION_ALIGN 0x200000ull
#define COMPACT_ALIAS 0x180000000ull
/**
 * The console's 39-bit alias region. A process with a system resource size
 * maps physical memory into the alias region (svcMapPhysicalMemory takes
 * only alias addresses), and nn::os's virtual address memory reserves its
 * address regions there, so such a process keeps the console's size.
 */
#define CONSOLE_ALIAS_39 0x1000000000ull
#define COMPACT_TLSIO 0x80000000ull
#define COMPACT_ROOM_39 (16ull << 30)
#define COMPACT_REMOTE (4ull << 30)
/**
 * @brief The Switch's SetHeapSize refuses 8 GiB and more. Switch 2 programs
 * ask for more (9.5 GiB seen); there the heap region is the limit.
 */
#define SWITCH_MAIN_MEMORY (8ull << 30)
/** @brief A Switch 2 application's heap region: more than its 9809 MiB of memory. */
#define SWITCH2_HEAP (12ull << 30)
#define COMPACT_ROOM_36 (4ull << 30)
#define COMPACT_NEAR_END (1ull << 30)

static uint64_t tag_of(uint32_t state, uint32_t attr) { return state | ((uint64_t)attr << 32); }
static uint32_t state_of(const rl_vm_block *b) { return (uint32_t)b->tag; }
static uint32_t attr_of(const rl_vm_block *b) { return (uint32_t)(b->tag >> 32); }
static bool aligned(uint64_t v) { return (v & (HOS_PAGE - 1)) == 0; }
static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

static bool counts_as_used(uint32_t s)
{
    return s == MS_HEAP || s == MS_NORMAL || s == MS_CODE_STATIC || s == MS_CODE_MUTABLE || s == MS_THREAD_LOCAL;
}

/** @brief Bytes of [addr, addr + size) in a state UsedMemorySize counts. */
static uint64_t used_in(uint64_t addr, uint64_t size)
{
    uint64_t used = 0, end = addr + size;
    for (uint64_t a = addr; a < end && a < hos.vm.size;) {
        rl_vm_block b = rl_vm_query(&hos.vm, a);
        uint64_t hi = b.addr + b.size < end ? b.addr + b.size : end;
        if (counts_as_used(state_of(&b)))
            used += hi - a;
        a = hi;
    }
    return used;
}

/** @brief rl_vm_set on the guest space that keeps hos.used_bytes, so GetInfo's used memory needs no walk of the map. */
static int vm_set(uint64_t addr, uint64_t size, uint32_t perm, uint64_t tag, int content)
{
    uint64_t before = used_in(addr, size);
    int r = rl_vm_set(&hos.vm, addr, size, perm, tag, content);
    hos.used_bytes = hos.used_bytes - before + used_in(addr, size);
    return r;
}

static bool inside(uint64_t addr, uint64_t size, uint64_t start, uint64_t end)
{
    return addr >= start && addr + size <= end && addr + size > addr;
}

static bool overlaps(uint64_t addr, uint64_t size, uint64_t start, uint64_t end)
{
    return start < end && addr < end && start < addr + size;
}

static bool check(uint64_t addr, uint64_t size, uint32_t smask, uint32_t sval, uint32_t pmask, uint32_t pval,
                  uint32_t amask, uint32_t aval, rl_vm_block *out)
{
    rl_vm_block b;
    if (!rl_vm_uniform(&hos.vm, addr, size, &b))
        return false;
    if ((state_of(&b) & smask) != sval || (hos_perm(b.perm) & pmask) != pval || (attr_of(&b) & amask) != aval)
        return false;
    if (out)
        *out = b;
    return true;
}

static bool is_free(uint64_t addr, uint64_t size)
{
    return check(addr, size, 0xFFFFFFFFu, MS_FREE, 0, 0, 0, 0, NULL);
}

static uint64_t find_free_top(uint64_t start, uint64_t end, uint64_t size)
{
    if (end > hos.vm.size)
        end = hos.vm.size;
    if (end < start + size)
        return 0;
    uint64_t a = end - size;
    for (;;) {
        rl_vm_block b = rl_vm_query(&hos.vm, a);
        if (state_of(&b) == MS_FREE) {
            if (b.addr + b.size >= a + size)
                return a;
            if (b.addr + b.size < start + size)
                return 0;
            a = b.addr + b.size - size;
            continue;
        }
        if (b.addr < start + size)
            return 0;
        a = b.addr - size;
    }
}

static void layout_39(hos_layout *l, uint64_t code_start, uint64_t code_size)
{
    l->bits = 39;
    l->as_start = 0;
    l->as_end = 1ull << 39;
    l->code_start = code_start & ~(REGION_ALIGN - 1);
    l->code_end = align_up(code_start + code_size, REGION_ALIGN);
    l->aslr_start = 0x8000000;
    l->aslr_end = l->aslr_start + 0x7ff8000000ull;
    uint64_t base = (l->code_start - l->aslr_start >= l->as_end - l->code_end) ? l->aslr_start : l->code_end;
    l->alias_start = base;
    l->alias_end = base + 0x1000000000ull;
    l->heap_start = l->alias_end;
    l->heap_end = l->heap_start + 0x180000000ull;
    l->stack_start = l->heap_end;
    l->stack_end = l->stack_start + 0x80000000ull;
    l->tlsio_start = l->stack_end;
    l->tlsio_end = l->tlsio_start + 0x1000000000ull;
    l->remote_start = l->remote_end = l->tlsio_end;
    if (hos.cfg.console == RL_CONSOLE_SWITCH2) {
        l->heap_end = l->heap_start + SWITCH2_HEAP;
        l->stack_start = l->heap_end;
        l->stack_end = l->stack_start + 0x80000000ull;
        l->tlsio_start = l->stack_end;
        l->tlsio_end = l->tlsio_start + 0x1000000000ull;
        l->remote_start = l->tlsio_end;
        l->remote_end = l->remote_start + 0x1000000000ull;
    }
}

static void layout_36(hos_layout *l)
{
    l->bits = 36;
    l->as_start = 0;
    l->as_end = 1ull << 36;
    l->code_start = 0x8000000;
    l->code_end = 0x80000000;
    l->aslr_start = 0x8000000;
    l->aslr_end = l->aslr_start + 0xff8000000ull;
    l->alias_start = l->code_end;
    l->alias_end = l->alias_start + 0x180000000ull;
    l->heap_start = l->alias_end;
    l->heap_end = l->heap_start + 0x180000000ull;
    l->stack_start = 0x8000000;
    l->stack_end = 0x80000000;
    l->tlsio_start = 0x8000000;
    l->tlsio_end = 0x80000000;
}

/** @brief Moves every region of a layout up by origin (native execution). */
static void shift(hos_layout *l, uint64_t origin)
{
    uint64_t *f[] = { &l->as_start,   &l->as_end,     &l->code_start,  &l->code_end,   &l->aslr_start,
                      &l->aslr_end,   &l->alias_start, &l->alias_end,  &l->heap_start, &l->heap_end,
                      &l->stack_start, &l->stack_end,  &l->tlsio_start, &l->tlsio_end, &l->remote_start,
                      &l->remote_end };
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++)
        *f[i] += origin;
}

static void compact(hos_layout *l)
{
    uint64_t end;
    if (l->bits == 39) {
        uint64_t heap = hos.cfg.console == RL_CONSOLE_SWITCH2 ? SWITCH2_HEAP : 0x180000000ull;
        l->alias_start = l->code_end;
        uint64_t alias = heap > COMPACT_ALIAS ? heap : COMPACT_ALIAS;
        if (hos.cfg.system_resource_size)
            alias = CONSOLE_ALIAS_39;
        l->alias_end = l->alias_start + alias;
        l->heap_start = l->alias_end;
        l->heap_end = l->heap_start + heap;
        l->stack_start = l->heap_end;
        l->stack_end = l->stack_start + 0x80000000ull;
        l->tlsio_start = l->stack_end;
        l->tlsio_end = l->tlsio_start + COMPACT_TLSIO;
        l->remote_start = l->remote_end = l->tlsio_end;
        if (hos.cfg.console == RL_CONSOLE_SWITCH2)
            l->remote_end = l->remote_start + COMPACT_REMOTE;
        end = l->remote_end + COMPACT_ROOM_39;
    } else {
        end = l->heap_end + COMPACT_ROOM_36;
    }
    l->aslr_end = end;
    l->as_end = end;
}

int hos_mem_init(void)
{
    unsigned want = hos.cfg.address_space_type == 1 ? 36 : 39;
    if (hos.cfg.address_space_type == 0 || hos.cfg.address_space_type == 2) {
        rl_log(RL_LOG_ERROR, "kernel", "32-bit address spaces are not supported");
        return -1;
    }
    if (rl_cfg()->address_bits == 36 || rl_cfg()->address_bits == 39)
        want = rl_cfg()->address_bits;
    memset(&hos.layout_use, 0, sizeof hos.layout_use);
    hos.compact = rl_setting_enum("kernel.layout") == RL_KERNEL_LAYOUT_COMPACT;
    if (hos.cfg.native_origin) {
        uint64_t o = hos.cfg.native_origin;
        hos.compact = true;
        if (want == 39)
            layout_39(&hos.lay, hos.cfg.code_start - o, hos.cfg.code_size);
        else
            layout_36(&hos.lay);
        compact(&hos.lay);
        shift(&hos.lay, o);
        if (rl_vm_init_identity(&hos.vm, hos.lay.aslr_start, hos.lay.as_end, 0) != 0) {
            rl_log(RL_LOG_ERROR, "kernel", "native execution: host range 0x%llx-0x%llx is not free",
                   (unsigned long long)hos.lay.aslr_start, (unsigned long long)hos.lay.as_end);
            return -1;
        }
        rl_log(RL_LOG_INFO, "kernel", "native %u-bit layout at host 0x%llx-0x%llx (guest address = host address)", want,
               (unsigned long long)hos.lay.aslr_start, (unsigned long long)hos.lay.as_end);
        rl_arm64_set_va_bits(64);
        rl_set_mem_base(hos.vm.base);
        rl_fault_install(&hos.vm);
        return 0;
    }
    if (hos.compact) {
        if (want == 39)
            layout_39(&hos.lay, hos.cfg.code_start, hos.cfg.code_size);
        else
            layout_36(&hos.lay);
        compact(&hos.lay);
        if (rl_vm_init_size(&hos.vm, hos.lay.as_end, 0) != 0) {
            rl_log(RL_LOG_ERROR, "kernel", "cannot reserve the %u-bit address space: the compact layout needs %llu MiB",
                   want, (unsigned long long)((hos.lay.as_end + RL_VM_GUARD_LO + RL_VM_GUARD_HI) >> 20));
            return -1;
        }
        rl_log(RL_LOG_INFO, "kernel", "compact %u-bit layout: address space 0x%llx-0x%llx, %llu MiB reserved with guards", want,
               (unsigned long long)hos.lay.aslr_start, (unsigned long long)hos.lay.as_end,
               (unsigned long long)(hos.vm.map_len >> 20));
    } else {
        if (want == 39 && rl_vm_init(&hos.vm, 39, 0) != 0) {
            rl_log(RL_LOG_INFO, "kernel", "host cannot reserve 2^39 bytes; using the 36-bit layout");
            want = 36;
        }
        if (want == 36 && rl_vm_init(&hos.vm, 36, 0) != 0) {
            rl_log(RL_LOG_ERROR, "kernel", "cannot reserve the guest address space");
            return -1;
        }
        if (want == 39)
            layout_39(&hos.lay, hos.cfg.code_start, hos.cfg.code_size);
        else
            layout_36(&hos.lay);
    }
    rl_arm64_set_va_bits(hos.lay.bits);
    rl_set_mem_base(hos.vm.base);
    rl_fault_install(&hos.vm);
    if (rl_cw_init(&hos.vm) != 0)
        return -1;
    return 0;
}

void hos_note_layout_query(uint32_t id)
{
    if (!hos.compact)
        return;
    hos.layout_use.region_info++;
    if (rl_once(0x4C41594F55540000ull | id))
        rl_log(RL_LOG_INFO, "kernel", "the game asked svcGetInfo %u (a region of the compact layout)", id);
}

void hos_note_guest_range(uint64_t addr, uint64_t size)
{
    if (!hos.compact || addr + size + COMPACT_NEAR_END < hos.lay.aslr_end)
        return;
    hos.layout_use.near_end++;
    if (rl_once(0x4C41594F55540100ull))
        rl_log(RL_LOG_INFO, "kernel", "the game used 0x%llx-0x%llx, within 1 GiB of the compact address space end 0x%llx",
               (unsigned long long)addr, (unsigned long long)(addr + size), (unsigned long long)hos.lay.aslr_end);
}

void hos_layout_report(void)
{
    if (hos.compact)
        rl_log(RL_LOG_INFO, "stats", "compact layout: %llu region queries, %llu uses within 1 GiB of the address space end",
               (unsigned long long)hos.layout_use.region_info, (unsigned long long)hos.layout_use.near_end);
}

rl_result rl_hos_map_segment(uint64_t addr, uint64_t size, uint32_t perm, uint32_t state)
{
    rl_result rc = KR_SUCCESS;
    hos_lock();
    if (!aligned(addr) || !aligned(size) || !size)
        rc = KR_INVALID_ADDRESS;
    else if (!is_free(addr, size))
        rc = KR_INVALID_MEM_STATE;
    else if (vm_set(addr, size, hos_vm_perm(perm), tag_of(state, 0), RL_VM_FRESH))
        rc = KR_OUT_OF_MEMORY;
    hos_unlock();
    return rc;
}

rl_result rl_hos_reserve_at(uint64_t addr, uint64_t size)
{
    rl_result rc = KR_SUCCESS;
    hos_lock();
    if (!aligned(addr) || !aligned(size) || !size)
        rc = KR_INVALID_ADDRESS;
    else if (!is_free(addr, size))
        rc = KR_INVALID_MEM_STATE;
    else if (vm_set(addr, size, RL_VM_NONE, tag_of(MS_INACCESSIBLE, 0), RL_VM_DISCARD))
        rc = KR_OUT_OF_MEMORY;
    hos_unlock();
    return rc;
}

rl_result rl_hos_reserve(uint64_t size, uint64_t align, uint64_t *addr)
{
    const hos_layout *l = &hos.lay;
    uint64_t ends[6] = { l->code_end, l->heap_end, l->alias_end, l->stack_end, l->tlsio_end, l->remote_end };
    uint64_t start = 0;
    for (int i = 0; i < 6; i++)
        if (ends[i] > start)
            start = ends[i];
    if (align < HOS_PAGE)
        align = HOS_PAGE;
    size = align_up(size, HOS_PAGE);
    hos_lock();
    uint64_t a = find_free_top(start, l->aslr_end, size + align);
    hos_unlock();
    if (!a)
        return KR_OUT_OF_MEMORY;
    a = align_up(a, align);
    rl_result rc = rl_hos_reserve_at(a, size);
    if (rc == KR_SUCCESS)
        *addr = a;
    return rc;
}

rl_result rl_hos_reserve_code_top(uint64_t floor, uint64_t size, uint64_t *addr)
{
    uint64_t start = floor > hos.lay.code_start ? floor : hos.lay.code_start;
    uint64_t end = hos.lay.code_end;
    if (!size || ((start | size) & (HOS_PAGE - 1)) || end <= start || size > end - start)
        return KR_OUT_OF_MEMORY;
    hos_lock();
    uint64_t a = find_free_top(start, end, size);
    rl_result rc = KR_OUT_OF_MEMORY;
    if (a && !vm_set(a, size, RL_VM_NONE, tag_of(MS_INACCESSIBLE, 0), RL_VM_DISCARD)) {
        *addr = a;
        rc = KR_SUCCESS;
    }
    hos_unlock();
    return rc;
}

int rl_hos_reserved_set(uint64_t addr, uint64_t size, uint32_t perm, int content)
{
    hos_lock();
    int r = vm_set(addr, size, perm, tag_of(perm ? MS_NORMAL : MS_INACCESSIBLE, 0), content);
    hos_unlock();
    return r;
}

rl_result rl_hos_map_main_stack(uint64_t size, uint64_t *top)
{
    rl_result rc = KR_SUCCESS;
    size = align_up(size, HOS_PAGE);
    hos_lock();
    uint64_t a = find_free_top(hos.lay.stack_start, hos.lay.stack_end, size);
    if (!a || !size)
        rc = KR_OUT_OF_MEMORY;
    else if (vm_set(a, size, RL_VM_RW, tag_of(MS_STACK, 0), RL_VM_FRESH))
        rc = KR_OUT_OF_MEMORY;
    else {
        hos.stack_bytes += size;
        *top = a + size;
    }
    hos_unlock();
    return rc;
}

uint64_t hos_tls_alloc(void)
{
    for (uint32_t p = 0; p < hos.tls_page_count; p++)
        for (uint32_t s = 0; s < 8; s++)
            if (!(hos.tls_used[p] & (1u << s))) {
                uint64_t slot = hos.tls_pages[p] + s * 0x200u;
                hos.tls_used[p] |= (uint8_t)(1u << s);
                memset(hos.vm.base + slot, 0, 0x200);
                rl_dirty_mark_vm(&hos.vm, slot, 0x200);
                return slot;
            }
    if (hos.tls_page_count >= HOS_TLS_PAGES)
        return 0;
    uint64_t a = find_free_top(hos.lay.tlsio_start, hos.lay.tlsio_end, HOS_PAGE);
    if (!a || vm_set(a, HOS_PAGE, RL_VM_RW, tag_of(MS_THREAD_LOCAL, 0), RL_VM_FRESH))
        return 0;
    hos.tls_pages[hos.tls_page_count] = a;
    hos.tls_used[hos.tls_page_count] = 1;
    hos.tls_page_count++;
    return a;
}

void hos_tls_free(uint64_t slot)
{
    for (uint32_t p = 0; p < hos.tls_page_count; p++)
        if (slot >= hos.tls_pages[p] && slot < hos.tls_pages[p] + HOS_PAGE)
            hos.tls_used[p] &= (uint8_t) ~(1u << ((slot - hos.tls_pages[p]) / 0x200u));
}

uint64_t hos_used_memory(void) { return hos.stack_bytes + hos.used_bytes; }

uint64_t hos_used_memory_walk(void)
{
    return hos.stack_bytes + used_in(0, hos.vm.size);
}

size_t hos_rw_regions(void *user, uint64_t (*out)[2], size_t cap)
{
    (void)user;
    size_t n = 0;
    for (uint64_t a = 0; a < hos.vm.size;) {
        rl_vm_block b = rl_vm_query(&hos.vm, a);
        if (!b.size)
            break;
        if ((b.perm & RL_VM_RW) == RL_VM_RW && counts_as_used(state_of(&b))) {
            if (n < cap) {
                out[n][0] = b.addr;
                out[n][1] = b.addr + b.size;
            }
            n++;
        }
        a = b.addr + b.size;
    }
    return n;
}

rl_result hos_set_heap_size(uint64_t size, uint64_t *out)
{
    rl_result rc = KR_SUCCESS;
    if ((!hos_switch2() && size >= SWITCH_MAIN_MEMORY) || (size & 0x1fffffull))
        return KR_INVALID_SIZE;
    hos_lock();
    uint64_t start = hos.lay.heap_start, cur = hos.heap_size;
    if (size > hos.lay.heap_end - hos.lay.heap_start) {
        rc = KR_OUT_OF_MEMORY;
    } else if (size > cur) {
        if (!is_free(start + cur, size - cur))
            rc = KR_INVALID_MEM_STATE;
        else if (vm_set(start + cur, size - cur, RL_VM_RW, tag_of(MS_HEAP, 0), RL_VM_FRESH))
            rc = KR_OUT_OF_MEMORY;
    } else if (size < cur) {
        if (!check(start + size, cur - size, 0xFFFFFFFFu, MS_HEAP, 0xFFFFFFFFu, HOS_PERM_RW, 0xFF, 0, NULL))
            rc = KR_INVALID_MEM_STATE;
        else if (vm_set(start + size, cur - size, RL_VM_NONE, 0, RL_VM_DISCARD))
            rc = KR_OUT_OF_MEMORY;
    }
    if (rc == KR_SUCCESS) {
        hos.heap_size = size;
        *out = start;
    }
    hos_unlock();
    return rc;
}

rl_result hos_set_memory_permission(uint64_t addr, uint64_t size, uint32_t perm)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (addr + size <= addr)
        return KR_INVALID_MEM_STATE;
    if (perm != HOS_PERM_NONE && (perm | HOS_PERM_W) != HOS_PERM_RW)
        return KR_INVALID_PERMISSION;
    rl_result rc = KR_SUCCESS;
    rl_vm_block b;
    hos_lock();
    if (!rl_vm_contains(&hos.vm, addr, size) ||
        !check(addr, size, MS_PERMISSION_CHANGE_ALLOWED, MS_PERMISSION_CHANGE_ALLOWED, 0, 0,
               0xFFu & ~(uint32_t)(MA_IPC_MAPPED | MA_DEVICE_MAPPED), 0, &b))
        rc = KR_INVALID_MEM_STATE;
    else if (hos_vm_perm(perm) != b.perm && vm_set(addr, size, hos_vm_perm(perm), b.tag, RL_VM_KEEP))
        rc = KR_OUT_OF_MEMORY;
    hos_unlock();
    return rc;
}

rl_result hos_set_memory_attribute(uint64_t addr, uint64_t size, uint32_t mask, uint32_t value)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    uint32_t all = mask | value;
    if (mask != all || (all | MA_UNCACHED | MA_PERMISSION_LOCKED) != (MA_UNCACHED | MA_PERMISSION_LOCKED))
        return KR_INVALID_COMBINATION;
    if ((mask & MA_PERMISSION_LOCKED) != (value & MA_PERMISSION_LOCKED))
        return KR_INVALID_COMBINATION;
    rl_result rc = KR_SUCCESS;
    rl_vm_block b;
    uint32_t smask = ((mask & MA_UNCACHED) ? MS_ATTRIBUTE_CHANGE_ALLOWED : 0) |
                     ((mask & MA_PERMISSION_LOCKED) ? MS_PERMISSION_LOCK_ALLOWED : 0);
    hos_lock();
    if (!rl_vm_contains(&hos.vm, addr, size) ||
        !check(addr, size, smask, smask, 0, 0, MA_BORROWED | MA_IPC_MAPPED, 0, &b))
        rc = KR_INVALID_MEM_STATE;
    else {
        uint32_t attr = (attr_of(&b) & ~mask) | (mask & value);
        if (vm_set(addr, size, b.perm, tag_of(state_of(&b), attr), RL_VM_KEEP))
            rc = KR_OUT_OF_MEMORY;
    }
    hos_unlock();
    return rc;
}

/**
 * @brief svcSetGpuMemoryAttribute (Switch 2, 0x80): address, size, mask and value over the one new attribute bit,
 * which nn::gpu::sdk and nn::gs set before they register memory with the GPU and clear on destruction. Checked as
 * svcSetMemoryAttribute is, for that bit alone (inferred: Eglantine).
 */
rl_result hos_set_gpu_memory_attribute(uint64_t addr, uint64_t size, uint32_t mask, uint32_t value)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if ((value & ~mask) != 0 || ((mask | value) & ~(uint32_t)MA_GPU_ACCESSIBLE) != 0)
        return KR_INVALID_COMBINATION;
    rl_result rc = KR_SUCCESS;
    rl_vm_block b;
    hos_lock();
    if (addr + size <= addr || !rl_vm_contains(&hos.vm, addr, size) ||
        !check(addr, size, MS_ATTRIBUTE_CHANGE_ALLOWED, MS_ATTRIBUTE_CHANGE_ALLOWED, 0, 0, MA_BORROWED | MA_IPC_MAPPED, 0,
               &b))
        rc = KR_INVALID_MEM_STATE;
    else {
        uint32_t attr = (attr_of(&b) & ~mask) | (mask & value);
        if (vm_set(addr, size, b.perm, tag_of(state_of(&b), attr), RL_VM_KEEP))
            rc = KR_OUT_OF_MEMORY;
    }
    hos_unlock();
    return rc;
}

rl_result hos_cache_range(uint64_t addr, uint64_t size)
{
    rl_result rc = KR_SUCCESS;
    hos_lock();
    if (addr + size < addr || !rl_vm_contains(&hos.vm, addr, size))
        rc = KR_INVALID_MEM_STATE;
    for (uint64_t at = addr; rc == KR_SUCCESS && at < addr + size;) {
        rl_vm_block b = rl_vm_query(&hos.vm, at);
        uint32_t s = state_of(&b);
        if ((s & 0xFF) == MS_FREE || s == MS_INACCESSIBLE || !b.size)
            rc = KR_INVALID_MEM_STATE;
        at = b.addr + b.size;
    }
    hos_unlock();
    return rc;
}

static rl_result map_args(uint64_t dst, uint64_t src, uint64_t size)
{
    if (!aligned(src | dst))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (src + size <= src || dst + size <= dst)
        return KR_INVALID_MEM_STATE;
    if (!inside(src, size, hos.lay.as_start, hos.lay.as_end))
        return KR_INVALID_MEM_STATE;
    if (!inside(dst, size, hos.lay.stack_start, hos.lay.stack_end) ||
        overlaps(dst, size, hos.lay.heap_start, hos.lay.heap_end) ||
        overlaps(dst, size, hos.lay.alias_start, hos.lay.alias_end))
        return KR_INVALID_MEM_RANGE;
    return KR_SUCCESS;
}

rl_result hos_map_memory(uint64_t dst, uint64_t src, uint64_t size)
{
    hos_note_guest_range(dst, size);
    rl_result rc = map_args(dst, src, size);
    if (rc)
        return rc;
    rl_vm_block b;
    hos_lock();
    if (!check(src, size, MS_MAP_ALLOWED, MS_MAP_ALLOWED, 0xFFFFFFFFu, HOS_PERM_RW,
               0xFFu & ~(uint32_t)(MA_IPC_MAPPED | MA_DEVICE_MAPPED), 0, &b) ||
        !is_free(dst, size)) {
        rc = KR_INVALID_MEM_STATE;
    } else if (vm_set(dst, size, RL_VM_RW, tag_of(MS_STACK, 0), RL_VM_FRESH)) {
        rc = KR_OUT_OF_MEMORY;
    } else {
        rl_vm_kernel_copy(&hos.vm, dst, src, size);
        if (vm_set(src, size, RL_VM_NONE, tag_of(state_of(&b), MA_BORROWED), RL_VM_KEEP))
            rc = KR_OUT_OF_MEMORY;
    }
    hos_unlock();
    return rc;
}

rl_result hos_unmap_memory(uint64_t dst, uint64_t src, uint64_t size)
{
    rl_result rc = map_args(dst, src, size);
    if (rc)
        return rc;
    rl_vm_block b;
    hos_lock();
    if (!check(src, size, MS_MAP_ALLOWED, MS_MAP_ALLOWED, 0xFFFFFFFFu, HOS_PERM_NONE, 0xFF, MA_BORROWED, &b) ||
        !check(dst, size, 0xFFFFFFFFu, MS_STACK, 0, 0, 0xFFu & ~(uint32_t)(MA_IPC_MAPPED | MA_DEVICE_MAPPED), 0, NULL)) {
        rc = KR_INVALID_MEM_STATE;
    } else if (vm_set(src, size, RL_VM_RW, tag_of(state_of(&b), 0), RL_VM_KEEP)) {
        rc = KR_OUT_OF_MEMORY;
    } else {
        rl_vm_kernel_copy(&hos.vm, src, dst, size);
        if (vm_set(dst, size, RL_VM_NONE, 0, RL_VM_DISCARD))
            rc = KR_OUT_OF_MEMORY;
    }
    hos_unlock();
    return rc;
}

static rl_result physical_args(uint64_t addr, uint64_t size)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (addr + size <= addr)
        return KR_INVALID_MEM_RANGE;
    if (!hos.cfg.system_resource_size)
        return KR_INVALID_STATE;
    if (!inside(addr, size, hos.lay.alias_start, hos.lay.alias_end))
        return KR_INVALID_MEM_RANGE;
    return KR_SUCCESS;
}

rl_result hos_map_physical_memory(uint64_t addr, uint64_t size)
{
    hos_note_guest_range(addr, size);
    rl_result rc = physical_args(addr, size);
    if (rc)
        return rc;
    hos_lock();
    /* Already backed pages cost nothing. Check all holes before filling any,
     * so a failed reservation leaves the original mappings intact. */
    uint64_t used = hos_used_memory();
    uint64_t available = used < hos.cfg.total_memory ? hos.cfg.total_memory - used : 0;
    if (size > available) {
        for (uint64_t at = addr; at < addr + size;) {
            rl_vm_block b = rl_vm_query(&hos.vm, at);
            uint64_t end = b.addr + b.size < addr + size ? b.addr + b.size : addr + size;
            if (state_of(&b) == MS_FREE) {
                if (end - at > available) {
                    hos_unlock();
                    return KR_RES_LIMIT_EXCEEDED;
                }
                available -= end - at;
            }
            at = end;
        }
    }
    for (uint64_t at = addr; rc == KR_SUCCESS && at < addr + size;) {
        rl_vm_block b = rl_vm_query(&hos.vm, at);
        uint64_t end = b.addr + b.size < addr + size ? b.addr + b.size : addr + size;
        if (state_of(&b) == MS_FREE && vm_set(at, end - at, RL_VM_RW, tag_of(MS_HEAP, 0), RL_VM_FRESH))
            rc = KR_OUT_OF_MEMORY;
        at = end;
    }
    hos_unlock();
    return rc;
}

rl_result hos_unmap_physical_memory(uint64_t addr, uint64_t size)
{
    rl_result rc = physical_args(addr, size);
    if (rc)
        return rc;
    hos_lock();
    for (uint64_t at = addr; at < addr + size;) {
        rl_vm_block b = rl_vm_query(&hos.vm, at);
        if (state_of(&b) != MS_FREE && (state_of(&b) != MS_HEAP || attr_of(&b) != 0)) {
            rc = KR_INVALID_MEM_STATE;
            break;
        }
        at = b.addr + b.size;
    }
    for (uint64_t at = addr; rc == KR_SUCCESS && at < addr + size;) {
        rl_vm_block b = rl_vm_query(&hos.vm, at);
        uint64_t end = b.addr + b.size < addr + size ? b.addr + b.size : addr + size;
        if (state_of(&b) == MS_HEAP && vm_set(at, end - at, RL_VM_NONE, 0, RL_VM_DISCARD))
            rc = KR_OUT_OF_MEMORY;
        at = end;
    }
    hos_unlock();
    return rc;
}

bool hos_user_range(uint64_t addr, uint64_t size, uint32_t perm)
{
    uint64_t a = addr;
    if (!rl_vm_contains(&hos.vm, addr, size))
        return false;
    while (a < addr + size) {
        rl_vm_block b = rl_vm_query(&hos.vm, a);
        if (!(state_of(&b) & MS_MAPPED) || (hos_perm(b.perm) & perm) != perm)
            return false;
        a = b.addr + b.size;
    }
    return true;
}

uint64_t hos_writable_below(uint64_t addr)
{
    hos_lock();
    uint64_t lo = addr;
    while (lo && lo <= hos.vm.size) {
        rl_vm_block b = rl_vm_query(&hos.vm, lo - 1);
        if (!(state_of(&b) & MS_MAPPED) || (hos_perm(b.perm) & HOS_PERM_RW) != HOS_PERM_RW)
            break;
        lo = b.addr;
    }
    hos_unlock();
    return lo;
}

rl_result hos_query_memory(uint64_t info_addr, uint64_t addr, uint32_t *page_info)
{
    struct {
        uint64_t addr, size;
        uint32_t type, attr, perm, ipc_refs, device_refs, pad;
    } mi;
    memset(&mi, 0, sizeof mi);
    *page_info = 0;
    hos_note_guest_range(addr, 1);
    hos_lock();
    if (addr >= hos.lay.as_end) {
        mi.addr = hos.lay.as_end;
        mi.size = 0 - hos.lay.as_end;
        mi.type = MS_INACCESSIBLE;
    } else {
        rl_vm_block b = rl_vm_query(&hos.vm, addr);
        mi.addr = b.addr;
        mi.size = b.size;
        if ((state_of(&b) & 0xFF) == MS_FREE) {
            for (rl_vm_block p; mi.addr && (p = rl_vm_query(&hos.vm, mi.addr - 1), (state_of(&p) & 0xFF) == MS_FREE);) {
                mi.size += mi.addr - p.addr;
                mi.addr = p.addr;
            }
            for (rl_vm_block n; mi.addr + mi.size < hos.vm.size &&
                                (n = rl_vm_query(&hos.vm, mi.addr + mi.size), (state_of(&n) & 0xFF) == MS_FREE);)
                mi.size = n.addr + n.size - mi.addr;
        }
        mi.type = state_of(&b) & 0xFF;
        mi.attr = attr_of(&b);
        mi.perm = hos_perm(b.perm);
    }
    rl_result rc = KR_SUCCESS;
    if (!hos_user_range(info_addr, sizeof mi, HOS_PERM_W))
        rc = KR_INVALID_MEM_STATE;
    else
        rl_vm_kernel_write(&hos.vm, info_addr, &mi, sizeof mi);
    hos_unlock();
    return rc;
}

static void shmem_destroy(hos_kobj *o)
{
    hos_shmem *s = (hos_shmem *)o;
    rl_shm_destroy(&s->shm);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

hos_shmem *rl_hos_shmem_create(uint64_t size, uint32_t user_perm)
{
    hos_shmem *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    size = align_up(size, HOS_PAGE);
    uint64_t hp = hos.vm.host_page > HOS_PAGE ? hos.vm.host_page : HOS_PAGE;
    uint64_t pages = align_up(size, hp) + (hp > HOS_PAGE ? hp : 0);
    if (rl_shm_create(&s->shm, pages) != 0) {
        free(s);
        return NULL;
    }
    pthread_mutex_init(&s->lock, NULL);
    hos_kobj_init(&s->obj, KOBJ_SHARED_MEMORY, shmem_destroy);
    s->size = size;
    s->user_perm = user_perm;
    return s;
}

uint8_t *rl_hos_shmem_ptr(hos_shmem *s)
{
    return s->shm.host + s->offset;
}

uint8_t *rl_hos_shmem_lock(hos_shmem *s)
{
    pthread_mutex_lock(&s->lock);
    return s->shm.host + s->offset;
}

void rl_hos_shmem_unlock(hos_shmem *s) { pthread_mutex_unlock(&s->lock); }

static int shmem_view(const hos_shmem *s, uint64_t addr)
{
    for (int i = 0; i < HOS_SHMEM_VIEWS; i++)
        if (s->views[i] == addr && addr)
            return i;
    return -1;
}

static bool shmem_has_views(const hos_shmem *s)
{
    for (int i = 0; i < HOS_SHMEM_VIEWS; i++)
        if (s->views[i])
            return true;
    return false;
}

static void shmem_move(hos_shmem *s, uint64_t offset)
{
    pthread_mutex_lock(&s->lock);
    uint8_t *p = s->shm.host;
    memmove(p + offset, p + s->offset, s->size);
    memset(p, 0, offset);
    memset(p + offset + s->size, 0, s->shm.size - offset - s->size);
    s->offset = offset;
    for (int i = 0; i < HOS_SHMEM_VIEWS; i++)
        if (s->views[i])
            rl_dirty_mark_vm(&hos.vm, s->views[i], s->shm.size);
    pthread_mutex_unlock(&s->lock);
}

static void shmem_refuse(uint64_t addr, uint64_t size, uint64_t key, const char *why)
{
    if (rl_once(0x53484D454D000000ull | key))
        rl_log(RL_LOG_WARN, "kernel", "shared memory at 0x%llx size 0x%llx refused: %s (0x%llx host pages)",
               (unsigned long long)addr, (unsigned long long)size, why, (unsigned long long)hos.vm.host_page);
}

static rl_result shmem_map(hos_shmem *s, uint64_t addr, uint64_t size, uint32_t perm)
{
    uint64_t hp = hos.vm.host_page;
    uint64_t lo = addr & ~(hp - 1), hi = align_up(addr + size, hp);
    if ((lo < addr && !is_free(lo, addr - lo)) || (hi > addr + size && !is_free(addr + size, hi - addr - size))) {
        shmem_refuse(addr, size, 1, "another mapping shares a host page with it");
        return KR_INVALID_MEM_STATE;
    }
    if (addr - lo != s->offset) {
        if (addr - lo + size > s->shm.size) {
            shmem_refuse(addr, size, 3, "it was created before the address space and has no room to move");
            return KR_INVALID_ADDRESS;
        }
        if (shmem_has_views(s)) {
            shmem_refuse(addr, size, 2, "another view sits at a different offset in its host page");
            return KR_INVALID_MEM_STATE;
        }
        shmem_move(s, addr - lo);
    }
    if (rl_vm_map_shm(&hos.vm, lo, hi - lo, &s->shm))
        return KR_OUT_OF_MEMORY;
    uint64_t pad = tag_of(MS_HOST_RESERVED, 0);
    if ((lo < addr && vm_set(lo, addr - lo, RL_VM_NONE, pad, RL_VM_KEEP)) ||
        (hi > addr + size && vm_set(addr + size, hi - addr - size, RL_VM_NONE, pad, RL_VM_KEEP)) ||
        vm_set(addr, size, hos_vm_perm(perm), tag_of(MS_SHARED_MEMORY, 0), RL_VM_KEEP)) {
        vm_set(lo, hi - lo, RL_VM_NONE, 0, RL_VM_DISCARD);
        return KR_OUT_OF_MEMORY;
    }
    return KR_SUCCESS;
}

rl_result hos_map_shared_memory(uint32_t h, uint64_t addr, uint64_t size, uint32_t perm)
{
    hos_note_guest_range(addr, size);
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (addr + size <= addr)
        return KR_INVALID_MEM_STATE;
    if ((perm | HOS_PERM_W) != HOS_PERM_RW)
        return KR_INVALID_PERMISSION;
    rl_result rc = KR_SUCCESS;
    hos_lock();
    hos_shmem *s = (hos_shmem *)hos_handle_get(h, KOBJ_SHARED_MEMORY);
    int slot = s ? shmem_view(s, 0) : -1;
    if (s)
        for (int i = 0; i < HOS_SHMEM_VIEWS && slot < 0; i++)
            if (!s->views[i])
                slot = i;
    if (!s)
        rc = KR_INVALID_HANDLE;
    else if (!inside(addr, size, hos.lay.aslr_start, hos.lay.aslr_end) ||
             overlaps(addr, size, hos.lay.heap_start, hos.lay.heap_end) ||
             overlaps(addr, size, hos.lay.alias_start, hos.lay.alias_end))
        rc = KR_INVALID_MEM_RANGE;
    else if (size != s->size)
        rc = KR_INVALID_SIZE;
    else if ((perm & ~s->user_perm) != 0)
        rc = KR_INVALID_PERMISSION;
    else if (!is_free(addr, size))
        rc = KR_INVALID_MEM_STATE;
    else if (slot < 0)
        rc = KR_OUT_OF_RESOURCE;
    else if ((rc = shmem_map(s, addr, size, perm)) == KR_SUCCESS)
        s->views[slot] = addr;
    hos_unlock();
    if (s)
        hos_kobj_unref(&s->obj);
    return rc;
}

rl_result hos_unmap_shared_memory(uint32_t h, uint64_t addr, uint64_t size)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (addr + size <= addr)
        return KR_INVALID_MEM_STATE;
    rl_result rc = KR_SUCCESS;
    uint64_t hp = hos.vm.host_page;
    uint64_t lo = addr & ~(hp - 1), hi = align_up(addr + size, hp);
    hos_lock();
    hos_shmem *s = (hos_shmem *)hos_handle_get(h, KOBJ_SHARED_MEMORY);
    int slot = s ? shmem_view(s, addr) : -1;
    if (!s)
        rc = KR_INVALID_HANDLE;
    else if (slot < 0 || s->size != size || !check(addr, size, 0xFFFFFFFFu, MS_SHARED_MEMORY, 0, 0, 0xFF, 0, NULL))
        rc = KR_INVALID_MEM_STATE;
    else {
        s->views[slot] = 0;
        if (vm_set(lo, hi - lo, RL_VM_NONE, 0, RL_VM_DISCARD))
            rc = KR_OUT_OF_MEMORY;
    }
    hos_unlock();
    if (s)
        hos_kobj_unref(&s->obj);
    return rc;
}

static void tmem_destroy(hos_kobj *o)
{
    hos_tmem *t = (hos_tmem *)o;
    rl_vm_block b;
    hos_lock();
    if (check(t->addr, t->size, MS_TRANSFER_MEMORY_ALLOWED, MS_TRANSFER_MEMORY_ALLOWED, 0, 0, 0xFF, MA_BORROWED, &b))
        vm_set(t->addr, t->size, RL_VM_RW, tag_of(state_of(&b), 0), RL_VM_KEEP);
    hos_unlock();
    free(t);
}

rl_result hos_create_transfer_memory(uint32_t *out, uint64_t addr, uint64_t size, uint32_t perm)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (addr + size <= addr)
        return KR_INVALID_MEM_STATE;
    if (perm > HOS_PERM_RW || perm == HOS_PERM_W)
        return KR_INVALID_PERMISSION;
    hos_tmem *t = calloc(1, sizeof *t);
    if (!t)
        return KR_OUT_OF_RESOURCE;
    hos_kobj_init(&t->obj, KOBJ_TRANSFER_MEMORY, tmem_destroy);
    t->addr = addr;
    t->size = size;
    t->perm = perm;
    rl_result rc = KR_SUCCESS;
    rl_vm_block b;
    hos_lock();
    if (!check(addr, size, MS_TRANSFER_MEMORY_ALLOWED, MS_TRANSFER_MEMORY_ALLOWED, 0xFFFFFFFFu, HOS_PERM_RW, 0xFF, 0, &b))
        rc = KR_INVALID_MEM_STATE;
    else if (vm_set(addr, size, hos_vm_perm(perm), tag_of(state_of(&b), MA_BORROWED), RL_VM_KEEP))
        rc = KR_OUT_OF_MEMORY;
    else
        rc = hos_handle_add(&t->obj, out);
    hos_unlock();
    hos_kobj_unref(&t->obj);
    return rc;
}

/** @brief A code memory object (svcCreateCodeMemory). */
typedef struct hos_codemem {
    /** @brief Base. */
    hos_kobj obj;
    /** @brief The bytes, shared by both views. */
    hos_shmem *mem;
    /** @brief The source heap range. */
    uint64_t src, size;
    /** @brief The source's memory state, given back when the object goes. */
    uint32_t src_state;
    /** @brief The owner's and the slave's view, 0 when unmapped. */
    uint64_t owner, slave;
} hos_codemem;

static void codemem_destroy(hos_kobj *o)
{
    hos_codemem *m = (hos_codemem *)o;
    hos_lock();
    if (m->owner)
        rl_vm_set(&hos.vm, m->owner, m->size, RL_VM_NONE, 0, RL_VM_DISCARD);
    if (m->slave) {
        rl_cw_set(m->slave, m->size, RL_CW_NONE);
        rl_vm_set(&hos.vm, m->slave, m->size, RL_VM_NONE, 0, RL_VM_DISCARD);
    }
    rl_vm_set(&hos.vm, m->src, m->size, RL_VM_RW, tag_of(m->src_state, 0), RL_VM_KEEP);
    rl_vm_kernel_write(&hos.vm, m->src, rl_hos_shmem_ptr(m->mem), m->size);
    hos_unlock();
    hos_kobj_unref(&m->mem->obj);
    free(m);
}

rl_result hos_create_code_memory(uint32_t *out, uint64_t addr, uint64_t size)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (addr + size <= addr)
        return KR_INVALID_MEM_STATE;
    rl_vm_block b;
    hos_lock();
    if (!check(addr, size, MS_CODE_MEMORY_ALLOWED, MS_CODE_MEMORY_ALLOWED, 0xFFFFFFFFu, HOS_PERM_RW, 0xFF, 0, &b)) {
        hos_unlock();
        return KR_INVALID_MEM_STATE;
    }
    hos_codemem *m = calloc(1, sizeof *m);
    hos_shmem *mem = m ? rl_hos_shmem_create(size, HOS_PERM_RW) : NULL;
    if (!mem) {
        free(m);
        hos_unlock();
        return KR_OUT_OF_MEMORY;
    }
    hos_kobj_init(&m->obj, KOBJ_CODE_MEMORY, codemem_destroy);
    m->mem = mem;
    m->src = addr;
    m->size = size;
    m->src_state = state_of(&b);
    rl_vm_kernel_read(&hos.vm, rl_hos_shmem_ptr(mem), addr, size);
    rl_result rc = KR_SUCCESS;
    if (rl_vm_set(&hos.vm, addr, size, RL_VM_NONE, tag_of(m->src_state, MA_BORROWED), RL_VM_KEEP))
        rc = KR_OUT_OF_MEMORY;
    hos_unlock();
    if (rc == KR_SUCCESS)
        rc = hos_handle_add(&m->obj, out);
    hos_kobj_unref(&m->obj);
    return rc;
}

rl_result hos_control_code_memory(uint32_t h, uint32_t op, uint64_t addr, uint64_t size, uint32_t perm)
{
    if (!aligned(addr))
        return KR_INVALID_ADDRESS;
    if (!aligned(size) || size == 0)
        return KR_INVALID_SIZE;
    if (op > 3)
        return KR_INVALID_ENUM_VALUE;
    if ((op == 0 && perm != HOS_PERM_RW) || (op == 1 && perm != (HOS_PERM_R | HOS_PERM_X)))
        return KR_INVALID_PERMISSION;
    rl_result rc = KR_SUCCESS;
    hos_lock();
    hos_codemem *m = (hos_codemem *)hos_handle_get(h, KOBJ_CODE_MEMORY);
    uint64_t *view = m ? (op == 0 || op == 2 ? &m->owner : &m->slave) : NULL;
    if (!m)
        rc = KR_INVALID_HANDLE;
    else if (size != m->size)
        rc = KR_INVALID_SIZE;
    else if (op <= 1) {
        if (*view || !inside(addr, size, hos.lay.aslr_start, hos.lay.aslr_end) || !is_free(addr, size))
            rc = KR_INVALID_MEM_STATE;
        else if ((rc = shmem_map(m->mem, addr, size, perm)) == KR_SUCCESS) {
            rl_vm_set(&hos.vm, addr, size, hos_vm_perm(perm), tag_of(op ? MS_CODE_OUT : MS_GENERATED_CODE, 0),
                      RL_VM_KEEP);
            *view = addr;
            if (op == 1) {
                rl_cw_set(addr, size, RL_CW_RUN);
                rl_cw_set_checked(addr, size);
            }
        }
    } else if (*view != addr) {
        rc = KR_INVALID_MEM_STATE;
    } else {
        if (op == 3)
            rl_cw_set(addr, size, RL_CW_NONE);
        *view = 0;
        if (rl_vm_set(&hos.vm, addr, size, RL_VM_NONE, 0, RL_VM_DISCARD))
            rc = KR_OUT_OF_MEMORY;
    }
    hos_unlock();
    if (m)
        hos_kobj_unref(&m->obj);
    return rc;
}
