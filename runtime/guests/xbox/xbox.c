/**
 * @file xbox.c
 * @brief The Xbox machine (xbox.h): the address space with RAM in both views,
 * the kernel window and the reserved device windows, the image loader, and
 * the physical page allocator every kernel allocator shares.
 */
#include "xbox_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

rl_xbox *xb_m;

static const rl_guest_desc guest = {
    .name = "xbox",
    .page_size = XB_PAGE,
    .address_bits = 32,
    .tick_hz = RL_XBOX_PERF_HZ,
};

const rl_guest_desc *rl_xbox_guest(void) { return &guest; }

static void host_sink(void *user, const char *bytes, size_t n)
{
    (void)user;
    fwrite(bytes, 1, n, stdout);
    fflush(stdout);
}

static const struct {
    uint32_t base, size;
} device_windows[] = {
    {RL_XBOX_NV2A, RL_XBOX_NV2A_SIZE},   {RL_XBOX_APU, RL_XBOX_APU_SIZE},     {RL_XBOX_ACI, RL_XBOX_ACI_SIZE},
    {RL_XBOX_OHCI0, RL_XBOX_OHCI_SIZE},  {RL_XBOX_OHCI1, RL_XBOX_OHCI_SIZE},  {RL_XBOX_NVNET, RL_XBOX_NVNET_SIZE},
    {RL_XBOX_FLASH, RL_XBOX_FLASH_SIZE},
};

enum { TAG_RAM = 1, TAG_MIRROR, TAG_KERNEL, TAG_DEVICE };

static int map_space(rl_xbox *m)
{
    if (rl_vm_init_size(&m->vm, 1ull << 32, 0) != 0)
        return -1;
    if (rl_shm_create(&m->ram, RL_XBOX_RAM_SIZE) != 0)
        return -1;
    if (rl_vm_map_shm(&m->vm, 0, RL_XBOX_RAM_SIZE, &m->ram) != 0 ||
        rl_vm_map_shm(&m->vm, RL_XBOX_RAM_MIRROR, RL_XBOX_RAM_SIZE, &m->ram) != 0)
        return -1;
    if (rl_vm_set(&m->vm, 0, RL_XBOX_RAM_SIZE, RL_VM_RW | RL_VM_X, TAG_RAM, RL_VM_KEEP) != 0 ||
        rl_vm_set(&m->vm, RL_XBOX_RAM_MIRROR, RL_XBOX_RAM_SIZE, RL_VM_RW | RL_VM_X, TAG_MIRROR, RL_VM_KEEP) != 0)
        return -1;
    if (rl_vm_set(&m->vm, RL_XBOX_KERNEL, RL_XBOX_KERNEL_SIZE, RL_VM_RW, TAG_KERNEL, RL_VM_FRESH) != 0)
        return -1;
    for (size_t i = 0; i < sizeof device_windows / sizeof device_windows[0]; i++)
        if (rl_vm_set(&m->vm, device_windows[i].base, device_windows[i].size, RL_VM_NONE, TAG_DEVICE, RL_VM_KEEP) != 0)
            return -1;
    return 0;
}

rl_xbox *rl_xbox_create(void)
{
    if (xb_m)
        return NULL;
    if (!rl_core_cpu() && rl_core_init(&guest, rl_x86_cpu()) != 0)
        return NULL;
    rl_xbox *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->ram.fd = -1;
    if (map_space(m) != 0) {
        if (m->ram.host)
            rl_shm_destroy(&m->ram);
        if (m->vm.base)
            rl_vm_destroy(&m->vm);
        free(m);
        return NULL;
    }
    m->sink = host_sink;
    for (uint32_t p = 0; p < XB_LOW_PAGES; p++) {
        m->kind[p] = XB_PG_KERNEL;
        m->head[p] = 0;
    }
    m->count[0] = XB_LOW_PAGES;
    m->sys_base = xb_system_time();
    xb_sched_init(m);
    if (!m->sched) {
        rl_vm_destroy(&m->vm);
        rl_shm_destroy(&m->ram);
        free(m);
        return NULL;
    }
    xb_m = m;
    rl_set_mem_base(m->vm.base);
    xb_kernel_init(m);
    xb_sys_install(m);
    return m;
}

void rl_xbox_destroy(rl_xbox *m)
{
    if (!m)
        return;
    if (xb_m == m) {
        xb_m = NULL;
        rl_set_mem_base(NULL);
        xb_sys_remove();
    }
    xb_sched_destroy(m);
    rl_vm_destroy(&m->vm);
    rl_shm_destroy(&m->ram);
    free(m->msrs);
    free(m);
}

uint8_t *rl_xbox_mem(rl_xbox *m) { return m->vm.base; }
rl_vm *rl_xbox_vm(rl_xbox *m) { return &m->vm; }
const char *rl_xbox_last_stop(rl_xbox *m) { return m->last_stop; }

void rl_xbox_set_sink(rl_xbox *m, rl_xbox_sink *sink, void *user)
{
    m->sink = sink ? sink : host_sink;
    m->sink_user = user;
}

static bool within(uint32_t va, uint32_t len, uint32_t lo, uint32_t size)
{
    return va >= lo && va - lo <= size && len <= size - (va - lo);
}

bool rl_xbox_is_ram(uint32_t va, uint32_t len)
{
    return within(va, len, 0, RL_XBOX_RAM_SIZE) || within(va, len, RL_XBOX_RAM_MIRROR, RL_XBOX_RAM_SIZE);
}

bool rl_xbox_load_image(rl_xbox *m, uint32_t base, const uint8_t *bytes, size_t len)
{
    if (len == 0 || len > RL_XBOX_RAM_SIZE || !rl_xbox_is_ram(base, (uint32_t)len))
        return false;
    uint32_t first = xb_page_of(base), last = xb_page_of(base + (uint32_t)len - 1u);
    for (uint32_t p = first; p <= last; p++)
        if (m->kind[p] != XB_PG_FREE && m->kind[p] != XB_PG_IMAGE)
            return false;
    memcpy(m->vm.base + (base & RL_XBOX_PHYS_MASK), bytes, len);
    for (uint32_t p = first; p <= last; p++) {
        m->kind[p] = XB_PG_IMAGE;
        m->head[p] = first;
    }
    m->count[first] = last - first + 1u;
    return true;
}

static bool run_free(const rl_xbox *m, uint32_t p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (m->kind[p + i] != XB_PG_FREE)
            return false;
    return true;
}

int64_t xb_pages_alloc(rl_xbox *m, uint32_t n, uint32_t lo, uint32_t hi, uint32_t align, bool top, uint8_t kind)
{
    if (n == 0 || align == 0 || (align & (align - 1u)) != 0)
        return -1;
    if (hi >= XB_PAGES)
        hi = XB_PAGES - 1u;
    if (lo < XB_LOW_PAGES)
        lo = XB_LOW_PAGES;
    if (lo > hi || hi - lo + 1u < n)
        return -1;
    uint32_t first = (lo + align - 1u) & ~(align - 1u);
    uint32_t last = (hi + 1u - n) & ~(align - 1u);
    if (first > hi + 1u - n || last < first)
        return -1;
    for (uint32_t i = 0;; i++) {
        uint32_t p = top ? last - i * align : first + i * align;
        if ((top && p < first) || (!top && p > last))
            break;
        if (run_free(m, p, n)) {
            for (uint32_t j = 0; j < n; j++) {
                m->kind[p + j] = kind;
                m->head[p + j] = p;
                m->persist[p + j] = 0;
            }
            m->count[p] = n;
            memset(m->vm.base + (uint64_t)p * XB_PAGE, 0, (size_t)n * XB_PAGE);
            return p;
        }
        if (top && p < align)
            break;
    }
    return -1;
}

uint32_t xb_pages_free(rl_xbox *m, uint32_t p, uint8_t kind)
{
    if (p >= XB_PAGES || m->kind[p] != kind || m->head[p] != p)
        return 0;
    uint32_t n = m->count[p];
    for (uint32_t j = 0; j < n; j++) {
        m->kind[p + j] = XB_PG_FREE;
        m->head[p + j] = 0;
        m->persist[p + j] = 0;
    }
    m->count[p] = 0;
    return n;
}