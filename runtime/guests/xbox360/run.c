/**
 * @file run.c
 * @brief Starting a XEX: the core, the 32-bit address space, the image at its
 * base with its sections' permissions, each thunk bound to the host function
 * of its export, each variable slot filled with the address of a kernel cell,
 * the processor control region in r13, the main thread's stack, and the call
 * of the entry point.
 */
#include "xbox360.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const rl_guest_desc g_guest = {.name = "xbox360", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_XBOX360_TICK_HZ};

static rl_vm g_vm;
static const rl_xbox360_image *g_image;

static uint64_t up(uint64_t v) { return (v + 0xFFFu) & ~(uint64_t)0xFFFu; }

static bool overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }

/** @brief The host function of a thunk this layer has no export for: stops with the library and ordinal. */
static uint64_t unimplemented(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const char *lib = "an unknown library";
    uint32_t ordinal = 0;
    for (uint32_t i = 0; g_image && i < g_image->nimp; i++)
        if (g_image->imp[i].thunk && g_image->imp[i].at == (uint32_t)c->pc) {
            lib = g_image->imp[i].library;
            ordinal = g_image->imp[i].ordinal;
        }
    return (uint64_t)rl_guest_fatal(c, "xbox360", "%s ordinal %u is not implemented (called from lr 0x%08x)", lib, ordinal,
                                    (uint32_t)c->lr);
}

static int bind_imports(rl_startup *tx, const rl_xbox360_image *im, uint8_t *mem)
{
    uint32_t cell = RL_XBOX360_VAR_BASE;
    for (uint32_t i = 0; i < im->nimp; i++) {
        const rl_xbox360_import *m = &im->imp[i];
        if (m->thunk) {
            rl_fn fn = rl_xbox360_kernel_find(m->library, m->ordinal);
            if (rl_startup_set(tx, m->at, fn ? fn : unimplemented) != 0)
                return -1;
        } else {
            if (cell + RL_XBOX360_VAR_CELL > RL_XBOX360_PCR_BASE)
                return -1;
            rl_xbox360_st32(mem, m->at, cell);
            cell += RL_XBOX360_VAR_CELL;
        }
    }
    return 0;
}

static bool map_image(const rl_xbox360_image *im, uint64_t stack)
{
    if (rl_vm_set(&g_vm, im->base, up(im->size), RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&g_vm, RL_XBOX360_STACK_TOP - stack, stack, RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&g_vm, RL_XBOX360_VAR_BASE, RL_XBOX360_PCR_BASE - RL_XBOX360_VAR_BASE + 0x1000u, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return false;
    rl_vm_kernel_write(&g_vm, im->base, im->memory, im->memory_len);
    return true;
}

static bool protect_code(const rl_xbox360_image *im)
{
    for (uint32_t i = 0; i < im->nsec; i++) {
        const rl_xbox360_section *s = &im->sec[i];
        if (!(s->flags & 1) || !s->size)
            continue;
        uint64_t a = s->addr & ~0xFFFull, e = up((uint64_t)s->addr + s->size);
        if (rl_vm_set(&g_vm, a, e - a, RL_VM_RX, 1, RL_VM_KEEP) != 0)
            return false;
    }
    return true;
}

int rl_xbox360_run(const rl_unit *unit, const uint8_t *bytes, size_t len)
{
    rl_xbox360_image im;
    if (rl_xbox360_image_parse(&im, bytes, len) != 0) {
        fprintf(stderr, "xbox360: not a load image\n");
        return 2;
    }
    uint64_t stack = up(im.stack < 0x10000u ? 0x10000u : im.stack);
    uint64_t isz = up(im.size);
    if (stack > 0x10000000u || (uint64_t)im.base + isz > 1ull << 32 ||
        overlaps(im.base, isz, RL_XBOX360_STACK_TOP - stack, stack) ||
        overlaps(im.base, isz, RL_XBOX360_VAR_BASE, RL_XBOX360_PCR_BASE - RL_XBOX360_VAR_BASE + 0x1000u)) {
        fprintf(stderr, "xbox360: the image or the stack does not fit the guest regions\n");
        rl_xbox360_image_free(&im);
        return 4;
    }
    if (rl_core_init(&g_guest, rl_ppc_cpu()) != 0) {
        rl_xbox360_image_free(&im);
        return 3;
    }
    rl_ppc_set_timebase_hz(RL_XBOX360_TICK_HZ);
    if (rl_vm_init_size(&g_vm, 1ull << 32, 0) != 0) {
        rl_xbox360_image_free(&im);
        return 4;
    }
    uint8_t *mem = g_vm.base;
    if (!map_image(&im, stack)) {
        rl_vm_destroy(&g_vm);
        rl_xbox360_image_free(&im);
        return 4;
    }
    rl_set_mem_base(mem);
    rl_fault_install(&g_vm);
    g_image = &im;
    rl_startup *tx = rl_startup_begin();
    struct rl_thread *t = NULL;
    int error = 6;
    if (rl_startup_flat(tx, im.base, (uint64_t)im.base + im.size, &unit, 1, NULL) != 0)
        goto fail;
    error = 7;
    if (bind_imports(tx, &im, mem) != 0 || !protect_code(&im))
        goto fail;
    error = 8;
    t = rl_thread_alloc();
    if (!t)
        goto fail;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    if (rl_startup_commit(tx) != 0) {
        tx = NULL;
        error = 9;
        goto fail;
    }
    c->r[1] = RL_XBOX360_STACK_TOP - 0x100u;
    c->r[13] = RL_XBOX360_PCR_BASE;
    c->lr = 0;
    int rc = rl_call_guest(c, mem, im.entry);
    fflush(stdout);
    g_image = NULL;
    rl_xbox360_image_free(&im);
    return rc == RL_OK ? 0 : 1;

fail:
    if (t) {
        rl_thread_bind(NULL);
        rl_thread_free(t);
    }
    rl_startup_abort(tx);
    g_image = NULL;
    rl_set_mem_base(NULL);
    rl_vm_destroy(&g_vm);
    rl_xbox360_image_free(&im);
    return error;
}
