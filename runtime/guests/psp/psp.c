/**
 * @file psp.c
 * @brief The PSP machine (psp.h): memory, the image loader, the bus of
 * lifted code, the intrinsics, exceptions and the run.
 */
#include "psp_int.h"

#include <relift/finish.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_psp *g_psp;

static void host_sink(void *user, int fd, const uint8_t *bytes, size_t n)
{
    (void)user;
    FILE *f = fd == 2 ? stderr : stdout;
    fwrite(bytes, 1, n, f);
    fflush(f);
}

rl_psp *rl_psp_create(void)
{
    rl_psp *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->mem = calloc(1, RL_PSP_MEM_SIZE);
    if (!m->mem) {
        free(m);
        return NULL;
    }
    m->sink = host_sink;
    m->next_uid = 0x00010001u;
    m->sdk_version = 0x06060010u;
    snprintf(m->cwd, sizeof m->cwd, "host0:");
    return m;
}

void rl_psp_destroy(rl_psp *m)
{
    if (!m)
        return;
    if (g_psp == m) {
        __atomic_store_n(&g_psp, NULL, __ATOMIC_RELEASE);
        rl_set_mem_base(NULL);
    }
    if (m->t && rl_thread_current() == m->t)
        rl_thread_bind(NULL);
    for (unsigned i = 0; i < RL_PSP_THREADS; i++) {
        rl_psp_thread *t = m->threads[i];
        if (!t)
            continue;
        if (t->own_fiber && t != m->cur)
            rl_fiber_free(&t->fiber);
        if (t->rt && t->rt != m->t)
            rl_thread_free(t->rt);
        free(t);
    }
    for (unsigned i = 0; i < RL_PSP_FILES; i++)
        if (m->files[i].f)
            fclose(m->files[i].f);
    rl_thread_free(m->t);
    free(m->mem);
    free(m);
}

uint8_t *rl_psp_mem(rl_psp *m) { return m->mem; }

void rl_psp_set_sink(rl_psp *m, rl_psp_sink *sink, void *user)
{
    m->sink = sink ? sink : host_sink;
    m->sink_user = user;
}

static bool within(uint32_t pa, uint32_t len, uint32_t lo, uint32_t size)
{
    return pa >= lo && pa - lo <= size && len <= size - (pa - lo);
}

bool rl_psp_plain(uint32_t va, uint32_t len)
{
    uint32_t pa = va & RL_PSP_PHYS_MASK;
    return within(pa, len, RL_PSP_RAM, RL_PSP_RAM_SIZE) || within(pa, len, RL_PSP_VRAM, RL_PSP_VRAM_SIZE) ||
           within(pa, len, RL_PSP_SCRATCHPAD, RL_PSP_SCRATCHPAD_SIZE);
}

bool rl_psp_load_image(rl_psp *m, uint32_t base, const uint8_t *bytes, size_t len)
{
    if (len > RL_PSP_RAM_SIZE || !rl_psp_plain(base, (uint32_t)len))
        return false;
    memcpy(m->mem + (base & RL_PSP_PHYS_MASK), bytes, len);
    m->image_lo = base & ~0xFFu;
    m->image_hi = (uint32_t)((base + len + 0xFFu) & ~0xFFu);
    return true;
}

static int g_warned;

static void unknown(const char *what, uint32_t addr, uint32_t n)
{
    if (g_warned++ < 32)
        fprintf(stderr, "psp: %s of %u bytes at 0x%08x is not modeled\n", what, n, addr);
}

uint64_t rl_psp_io_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)c;
    (void)mem;
    unknown("a load", (uint32_t)addr, size);
    return 0;
}

void rl_psp_io_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)c;
    (void)mem;
    (void)value;
    unknown("a store", (uint32_t)addr, size);
}

void rl_psp_syscall(rl_ctx *c, uint32_t code, uint32_t runs)
{
    if (!runs)
        return;
    (void)c;
    rl_stop("unserved syscall", "SYSCALL 0x%05x outside an import stub: firmware calls go through the module's stubs",
            code);
}

void rl_psp_cache(rl_ctx *c, uint32_t op, uint32_t va, uint32_t runs)
{
    (void)c;
    (void)op;
    (void)va;
    (void)runs;
}

void rl_psp_cp0_sync(rl_ctx *c, uint32_t runs)
{
    (void)c;
    (void)runs;
}

uint32_t rl_psp_sys_read(rl_ctx *c, uint32_t space, uint32_t rd)
{
    (void)c;
    (void)space;
    (void)rd;
    return 0;
}

void rl_psp_sys_write(rl_ctx *c, uint32_t space, uint32_t rd, uint32_t v, uint32_t runs)
{
    (void)rd;
    (void)v;
    (void)c;
    if (runs && space == 2)
        rl_stop("halt", "HALT: no interrupt can wake the CPU");
}

int rl_psp_exception(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "exception", pc, "exception %u at 0x%08llx (instruction 0x%08x)%s",
                            code & 0x1Fu, (unsigned long long)pc, insn,
                            code & RL_ALLEGREX_GUARD_IN_DELAY ? " in a delay slot" : "");
}

uint64_t rl_psp_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    (void)pc;
    if (to == RL_PENDING && c->pend.kind != RL_PEND_NONE)
        return RL_PENDING;
    return (uint64_t)rl_allegrex_redirect(c, to);
}

int rl_psp_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "psp", "trap %u: no import stub has this index", code);
}

static const rl_guest_desc guest = {.name = "psp", .page_size = 0x1000, .address_bits = 32, .tick_hz = 222000000};

static void publish_psp(void *data)
{
    __atomic_store_n(&g_psp, data, __ATOMIC_RELEASE);
    rl_set_mem_base(g_psp->mem);
}

int rl_psp_run_unit(rl_psp *m, uint32_t entry, uint32_t gp, const rl_unit *unit)
{
    if (!rl_core_cpu() && rl_core_init(&guest, rl_allegrex_cpu()) != 0)
        return RL_PENDING;
    rl_startup *tx = unit ? rl_startup_replace() : rl_startup_begin();
    if ((unit && rl_startup_units(tx, &unit, 1) != 0) || rl_startup_defer(tx, publish_psp, NULL, m) != 0) {
        rl_startup_abort(tx);
        return RL_PENDING;
    }
    m->t = rl_thread_alloc();
    if (!m->t) {
        rl_startup_abort(tx);
        return RL_PENDING;
    }
    if (rl_startup_commit(tx) != 0)
        return RL_PENDING;
    rl_thread_bind(m->t);
    rl_ctx *c = m->t->ctx;
    c->machine = m;
    c->time.budget = INT64_MAX / 2;
    c->cp0_status = 0x20000000u;
    c->r[28] = gp;
    c->r[31] = 0;
    m->gp = gp;
    if (rl_psp_kernel_start(m, c) != 0)
        return rl_guest_fatal(c, "psp", "no memory for the first thread's stack");
    m->threads[0]->entry = entry;
    int r = rl_allegrex_run(c, m->mem, entry);
    rl_psp_thread_end(m, r);
}
