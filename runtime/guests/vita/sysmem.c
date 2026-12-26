/**
 * @file sysmem.c
 * @brief The process's address space as host mappings (the module's
 * segments at their run addresses and the arena of memory blocks, stacks and
 * TLS; vita.h has the map), and the SceSysmem imports: sceKernelAllocMemBlock,
 * sceKernelGetMemBlockBase and sceKernelFreeMemBlock. Code pages are readable
 * (literal pools) but never host-executable, since code is lifted.
 *
 * Block types and their size granules follow vita-headers'
 * psp2common/kernel/sysmem.h: the main memory types (0x0C...) take whole
 * 4 KiB pages, the CDRAM types (0x09...) whole 256 KiB units, as the
 * VitaSDK samples align them. Arena addresses are bump allocated and not
 * reused after a free.
 */
#include "vita.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int vita_mem_init(const rl_vita_segment *segs, uint32_t count)
{
    if (rl_vm_init(&vita_p.vm, 32, 0) != 0)
        return -1;
    vita_p.vm_ready = true;
    for (uint32_t i = 0; i < count; i++) {
        const rl_vita_segment *s = &segs[i];
        uint32_t size = (s->size + VITA_PAGE - 1u) & ~(VITA_PAGE - 1u);
        if (!size)
            continue;
        if (rl_vm_set(&vita_p.vm, s->addr, size, RL_VM_RW, 0, RL_VM_FRESH) != 0)
            return -1;
        if (s->len)
            rl_vm_kernel_write(&vita_p.vm, s->addr, s->bytes, s->len);
        if (s->exec && rl_vm_set(&vita_p.vm, s->addr, size, RL_VM_R, 0, RL_VM_KEEP) != 0)
            return -1;
    }
    return 0;
}

uint32_t vita_arena_alloc(uint32_t size, uint32_t align)
{
    uint32_t a = (vita_p.arena + align - 1u) & ~(align - 1u);
    size = (size + VITA_PAGE - 1u) & ~(VITA_PAGE - 1u);
    if (!size || a < vita_p.arena || size > VITA_ARENA_END - a)
        return 0;
    if (rl_vm_set(&vita_p.vm, a, size, RL_VM_RW, 0, RL_VM_FRESH) != 0)
        return 0;
    vita_p.arena = a + size;
    return a;
}

void vita_arena_free(uint32_t addr, uint32_t size)
{
    rl_vm_set(&vita_p.vm, addr, size, RL_VM_NONE, 0, RL_VM_FRESH);
}

bool vita_mem_ok(uint32_t addr, uint32_t size, bool write)
{
    uint64_t end = (uint64_t)addr + size;
    uint64_t a = addr & ~(uint64_t)(VITA_PAGE - 1u);
    if (!size)
        return true;
    if (!vita_p.vm_ready)
        return false;
    while (a < end) {
        rl_vm_block b = rl_vm_query(&vita_p.vm, a);
        if (!(b.perm & RL_VM_R) || (write && !(b.perm & RL_VM_W)) || !b.size)
            return false;
        a = b.addr + b.size;
    }
    return true;
}

bool vita_read(uint32_t addr, void *dst, uint32_t size)
{
    if (!vita_mem_ok(addr, size, false))
        return false;
    rl_vm_kernel_read(&vita_p.vm, dst, addr, size);
    return true;
}

bool vita_write(uint32_t addr, const void *src, uint32_t size)
{
    if (!vita_mem_ok(addr, size, true))
        return false;
    rl_vm_kernel_write(&vita_p.vm, addr, src, size);
    return true;
}

uint32_t vita_read32(uint32_t addr)
{
    uint32_t v = 0;
    vita_read(addr, &v, 4);
    return rl_guest_order32(v);
}

void vita_write32(uint32_t addr, uint32_t v)
{
    uint32_t le = rl_guest_order32(v);
    vita_write(addr, &le, 4);
}

bool vita_read_str(uint32_t addr, char *buf, size_t n)
{
    for (size_t i = 0; i + 1 < n; i++) {
        uint8_t ch;
        if (!vita_read(addr + (uint32_t)i, &ch, 1)) {
            buf[i] = 0;
            return false;
        }
        buf[i] = (char)ch;
        if (!ch)
            return true;
    }
    buf[n - 1] = 0;
    return true;
}

/** @brief The size granule of a block type, or 0 for a type a user process may not allocate. */
static uint32_t granule(uint32_t type)
{
    switch (type) {
    case 0x0C20D060u:
    case 0x0C20D040u:
    case 0x0C208060u:
    case 0x0C200860u:
    case 0x0C50D060u:
    case 0x0C80D060u:
    case 0x0D808060u:
    case 0x0CF0D060u:
    case 0x0CF08060u:
        return VITA_PAGE;
    case 0x09408060u:
    case 0x09408040u:
    case 0x09404060u:
        return 0x40000u;
    default:
        return 0;
    }
}

static int alloc_mem_block(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t name = c->r[0], type = c->r[1], size = c->r[2];
    uint32_t g = granule(type);
    if (!g) {
        c->r[0] = SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK_TYPE;
        return RL_OK;
    }
    if (!size || size % g) {
        c->r[0] = SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK_SIZE;
        return RL_OK;
    }
    char n[VITA_NAME] = "";
    if (name && !vita_read_str(name, n, sizeof n)) {
        c->r[0] = SCE_KERNEL_ERROR_ILLEGAL_ADDR;
        return RL_OK;
    }
    vita_memblock *b = calloc(1, sizeof *b);
    uint32_t base = b ? vita_arena_alloc(size, g) : 0;
    if (!base || vita_obj_add(&b->o, VITA_K_MEMBLOCK, n, 0) != 0) {
        if (base)
            vita_arena_free(base, size);
        free(b);
        c->r[0] = SCE_KERNEL_ERROR_NO_MEMORY;
        return RL_OK;
    }
    b->base = base;
    b->size = size;
    b->type = type;
    c->r[0] = b->o.uid;
    return RL_OK;
}

static int get_mem_block_base(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_memblock *b = (vita_memblock *)vita_obj_get(c->r[0], VITA_K_MEMBLOCK);
    if (!b) {
        c->r[0] = SCE_KERNEL_ERROR_INVALID_UID;
        return RL_OK;
    }
    if (!vita_mem_ok(c->r[1], 4, true)) {
        c->r[0] = SCE_KERNEL_ERROR_ILLEGAL_ADDR;
        return RL_OK;
    }
    vita_write32(c->r[1], b->base);
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int free_mem_block(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_memblock *b = (vita_memblock *)vita_obj_get(c->r[0], VITA_K_MEMBLOCK);
    if (!b) {
        c->r[0] = SCE_KERNEL_ERROR_INVALID_UID;
        return RL_OK;
    }
    vita_obj_remove(&b->o);
    vita_arena_free(b->base, b->size);
    free(b);
    c->r[0] = SCE_OK;
    return RL_OK;
}

/// coverage: vita/imports SceSysmem:0xB9D5EBDE SceSysmem:0xB8EF5818 SceSysmem:0xA91E15EE
const vita_hle vita_hle_sysmem[] = {
    { VITA_LIB_SCESYSMEM, 0xB9D5EBDEu, "sceKernelAllocMemBlock", alloc_mem_block },
    { VITA_LIB_SCESYSMEM, 0xB8EF5818u, "sceKernelGetMemBlockBase", get_mem_block_base },
    { VITA_LIB_SCESYSMEM, 0xA91E15EEu, "sceKernelFreeMemBlock", free_mem_block },
};
const uint32_t vita_hle_sysmem_count = sizeof vita_hle_sysmem / sizeof vita_hle_sysmem[0];
