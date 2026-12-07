/**
 * @file run.c
 * @brief Starting an RPX: the core, the 32-bit address space, the segments,
 * each import's stub bound to its host function, the main thread, and the
 * calls of `__preinit_user` and the entry point.
 */
#include "wiiu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SYS_BASE 0x01F00000u
#define SYS_SIZE 0x00010000u
#define STACK_TOP 0x30000000u

static const rl_guest_desc g_guest = {.name = "wiiu", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_WIIU_TICK_HZ};

static rl_vm g_vm;

static uint64_t up(uint64_t v) { return (v + 0xFFFu) & ~(uint64_t)0xFFFu; }

/** @brief The stub of an import nothing implements: stops with the name, so no call answers with a made-up value. */
static const rl_wiiu_import *g_imports;
static uint32_t g_nimports;

static uint64_t unimplemented(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const char *what = "an unknown import";
    char buf[160];
    for (uint32_t i = 0; i < g_nimports; i++)
        if (g_imports[i].at == (uint32_t)c->pc) {
            snprintf(buf, sizeof buf, "%s.%s", g_imports[i].module, g_imports[i].name);
            what = buf;
        }
    return (uint64_t)rl_guest_fatal(c, "wiiu", "%s is not implemented (called from lr 0x%08x)", what, (uint32_t)c->lr);
}

/** @brief Binds each import: functions at their stub, data imports as a cell holding the address of a slot for the function. */
static int bind_imports(const rl_wiiu_image *im, uint8_t *mem)
{
    uint32_t slot = RL_WIIU_SLOT_BASE;
    for (uint32_t i = 0; i < im->nimp; i++) {
        const rl_wiiu_import *m = &im->imp[i];
        if (!m->name[0])
            continue;
        rl_fn fn = rl_wiiu_coreinit_find(m->name);
        if (!fn)
            fn = unimplemented;
        if (m->func) {
            if (rl_dispatch_set(m->at, fn) != 0)
                return -1;
        } else {
            rl_wiiu_st32(mem, m->at, slot);
            if (rl_dispatch_set(slot, fn) != 0)
                return -1;
            slot += 4;
        }
    }
    return 0;
}

int rl_wiiu_main(const rl_unit *unit, const uint8_t *bytes, size_t len)
{
    rl_wiiu_image im;
    if (rl_wiiu_image_parse(&im, bytes, len) != 0) {
        fprintf(stderr, "wiiu: not a load image\n");
        return 2;
    }
    if (rl_core_init(&g_guest, rl_ppc_cpu()) != 0)
        return 3;
    rl_ppc_set_timebase_hz(RL_WIIU_TICK_HZ);
    if (rl_vm_init_size(&g_vm, 1ull << 32, 0) != 0)
        return 4;
    rl_set_mem_base(g_vm.base);
    rl_fault_install(&g_vm);
    uint8_t *mem = g_vm.base;
    uint64_t lo = RL_WIIU_CELL_BASE, hi = 0;
    rl_vm_set(&g_vm, SYS_BASE, SYS_SIZE, RL_VM_RW, 1, RL_VM_FRESH);
    rl_vm_set(&g_vm, 0xF4000000u, 0x02000000u, RL_VM_RW, 1, RL_VM_FRESH);
    rl_vm_set(&g_vm, 0xE0000000u, RL_WIIU_FG_SIZE, RL_VM_RW, 1, RL_VM_FRESH);
    rl_vm_set(&g_vm, 0x20000000u, 0x04000000u, RL_VM_RW, 1, RL_VM_FRESH);
    uint64_t stack = im.stack < 0x100000u ? 0x100000u : im.stack;
    rl_vm_set(&g_vm, STACK_TOP - stack, stack, RL_VM_RW, 1, RL_VM_FRESH);
    rl_vm_set(&g_vm, RL_WIIU_CELL_BASE, 0x20000, RL_VM_RW, 1, RL_VM_FRESH);
    for (uint32_t i = 0; i < im.nseg; i++) {
        const rl_wiiu_segment *s = &im.seg[i];
        /* The loader's own sections (0xC0000000 and up) are what the import binding replaces. */
        if (s->addr >= 0xC0000000u || !s->size)
            continue;
        uint64_t a = s->addr & ~0xFFFull, e = up((uint64_t)s->addr + s->size);
        rl_vm_set(&g_vm, a, e - a, RL_VM_RW, 1, RL_VM_KEEP);
        rl_vm_kernel_write(&g_vm, s->addr, s->data, s->size);
        if (s->flags & 1 && e > hi)
            hi = e;
        if (s->flags & 1)
            rl_vm_set(&g_vm, a, e - a, RL_VM_RX, 1, RL_VM_KEEP);
    }
    if (rl_dispatch_reserve(lo, hi) != 0)
        return 5;
    if (rl_units_register(&unit, 1) != 0)
        return 6;
    g_imports = im.imp;
    g_nimports = im.nimp;
    if (bind_imports(&im, mem) != 0 || rl_wiiu_dyn_init() != 0)
        return 7;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return 8;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    if (rl_wiiu_coreinit_init(c, mem) != 0)
        return 9;
    c->r[1] = STACK_TOP - 0x100u;
    c->r[2] = im.sda2;
    c->r[13] = im.sda;
    c->lr = 0;
    int rc = RL_OK;
    if (im.preinit) {
        c->r[3] = SYS_BASE + SYS_SIZE - 12;
        c->r[4] = SYS_BASE + SYS_SIZE - 8;
        c->r[5] = SYS_BASE + SYS_SIZE - 4;
        /* The handles are values; __preinit_user takes pointers to them. */
        rc = rl_call_guest(c, mem, im.preinit);
    }
    if (rc == RL_OK) {
        c->r[1] = STACK_TOP - 0x100u;
        c->r[3] = 0;
        c->r[4] = 0;
        c->lr = 0;
        rc = rl_call_guest(c, mem, im.entry);
    }
    fflush(stdout);
    rl_wiiu_image_free(&im);
    return rc == RL_OK ? 0 : 1;
}
