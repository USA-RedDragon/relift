/** @file ps4main.c
 *  @brief PS4 GameCube entry point. The application supplies its lifted units and DOL via rl_gc_main.
 */
#include "gcmain.h"
#include "ppc.h"
#include "ps4host.h"
#include <orbis/libkernel.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RL_CODE_WINDOWS
#error "Compile the PS4 runtime and all its lifted units with RL_CODE_WINDOWS"
#endif
_Static_assert(RL_CODE_WIN_BITS == 32, "PS4 uses a 32-bit dispatch window map");

/* No host page-fault handler or write-watch pages. Flipper has no stamp callback. */
void rl_fault_thread_init(void) {}
void rl_wstamp_wrote(rl_wstamp *w, uint64_t addr, uint64_t size)
{
    (void)w;
    (void)addr;
    (void)size;
}

void ps4_say(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}

/* All renderer callbacks run synchronously on the sole guest thread. */
static jmp_buf stop;
static int stop_code;
_Noreturn void ps4_stop(int code)
{
    stop_code = code;
    longjmp(stop, 1);
}

static void gx_bytes(void *user, const uint8_t *bytes, size_t n)
{
    rlfl *fl = user;
    if (rlfl_write(fl, bytes, n) != 0)
        ps4_say("relift: Flipper: %s\n", rlfl_error(fl));
}

static void draw(void *user, const rlfl_draw *packet)
{
    (void)user;
    ps4_gx_draw(packet);
}

static void copy(void *user, const rlfl_copy *packet)
{
    (void)user;
    ps4_gx_copy(packet);
}

static void token(void *user, uint16_t value, uint32_t interrupt)
{
    ps4_gx_sync();
    rl_gc_pe_token(user, value, interrupt != 0);
}

static void finish(void *user)
{
    ps4_gx_sync();
    rl_gc_pe_finish(user);
}

static void feedback(void *user, uint32_t reg, uint32_t value)
{
    (void)user;
    ps4_gx_feedback(reg, value);
}

static uint16_t pe_read(void *user, uint32_t off)
{
    (void)user;
    return ps4_gx_pe_read(off);
}

static uint32_t efb(void *user, const rl_gc_efb *op)
{
    return ps4_gx_efb(rlfl_zcontrol(user), op);
}

/* Physical exception vectors and cached MEM1 are far apart. Declare only the
 * windows occupied by code rather than allocating a flat table across the gap. */
static int register_units(rl_startup *tx, const rl_gc_program *p)
{
    uint64_t count = 0;
    for (uint32_t u = 0; u < p->unit_count; ++u)
        count += p->units[u]->fn_count;
    if (!count || count > UINT32_MAX / 2)
        return -1;
    uint64_t *ranges = malloc(2 * count * sizeof *ranges);
    if (!ranges)
        return -1;
    uint32_t at = 0;
    for (uint32_t u = 0; u < p->unit_count; ++u) {
        const rl_unit *unit = p->units[u];
        for (uint32_t i = 0; i < unit->fn_count; ++i) {
            const rl_fn_entry *e = &unit->fns[i];
            ranges[at++] = e->guest_addr;
            ranges[at++] = e->guest_addr + (e->guest_size ? e->guest_size : 4u);
        }
    }
    int rc = rl_startup_windows(tx, ranges, (uint32_t)count, p->units, p->unit_count, NULL);
    free(ranges);
    return rc;
}

typedef struct session {
    rl_startup *tx;
    bool committed;
    void *range;
    rl_gc *machine;
    rlfl *fl;
    rl_sched *sched;
    struct rl_thread *thread;
    bool renderer;
} session;

static void uart(void *user, uint8_t byte) { fputc(byte, user); }

static int run(session *s, const rl_gc_program *p, const char *disc)
{
    if (setjmp(stop))
        return stop_code;
    void *range = NULL;
    if (sceKernelReserveVirtualRange(&range, 1ull << 32, 0, 16384))
        return 1;
    s->range = range;
    uint8_t *base = range;
    void *mem = base + RL_GC_MEM1_CACHED;
    if (sceKernelMapNamedFlexibleMemory(&mem, RL_GC_MEM1_SIZE, 3, 0x10, "mem1") || mem != base + RL_GC_MEM1_CACHED)
        return 1;
    rl_set_mem_base(base);
    rl_gc *m = s->machine = rl_gc_create_on(mem);
    uint32_t entry;
    s->tx = rl_startup_begin();
    if (!m || !s->tx || rl_gc_boot_dol(m, p->dol, p->dol_len, &entry) != RL_GC_BOOT_OK || register_units(s->tx, p))
        return 1;
    rl_gc_set_uart(m, uart, stdout);
    s->renderer = true;
    ps4_gx_set_mem1(mem, RL_GC_MEM1_SIZE);
    rlfl_sink sink = {.user = m, .draw = draw, .copy = copy, .finish = finish, .token = token, .feedback = feedback};
    s->fl = rlfl_new(mem, RL_GC_MEM1_SIZE, &sink);
    if (!s->fl || rlfl_set_pe(s->fl, RLFL_PE_ORDERED))
        return 1;
    rl_gc_set_gx(m, gx_bytes, s->fl);
    rl_gc_set_efb(m, efb, s->fl);
    rl_gc_set_pe_feedback(m, pe_read, NULL);
    rl_gc_set_scanout(m, ps4_scanout, mem);
    rl_gc_run_attach(m);
    if (rl_gc_code_init(p->units, p->unit_count, p->traced, p->traced_count))
        return 1;
    s->thread = rl_thread_alloc();
    if (!s->thread)
        return 1;
    rl_thread_bind(s->thread);
    rl_ctx *ctx = s->thread->ctx;
    rl_gc_boot_cpu(ctx);
    rl_sched_config cfg = {.slice = RL_GC_CPU_HZ / 100000u};
    s->sched = rl_sched_create(&cfg);
    rl_sched_cpu *cpu = s->sched ? rl_sched_add_cpu(s->sched, 1) : NULL;
    if (!cpu || rl_sched_attach(cpu, s->thread))
        return 1;
    rl_gc_run_clock(cpu);
    rl_sched_run(cpu);
    if (disc) {
        rl_gc_code_invalidate(RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
        if (!rl_gc_mount_disc(m, disc) || !rl_gc_bs2(m, ctx, base, &entry))
            return 1;
    }
    s->committed = rl_startup_commit(s->tx) == 0;
    s->tx = NULL;
    if (!s->committed)
        return 1;
    int rc = rl_call_guest(ctx, base, entry);
    return rc == RL_PENDING && ctx->pend.kind == RL_PEND_EXIT_PROCESS ? (int)ctx->pend.code : 1;
}

int rl_gc_main(const rl_gc_program *p, int argc, char **argv)
{
    rl_report_prepare();
    const char *disc = NULL;
    if (argc == 3 && !strcmp(argv[1], "--disc"))
        disc = argv[2];
    else if (argc > 1)
        return 2;
    static const rl_guest_desc guest = {.name = "gc", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    if (rlfl_abi() != RLFL_ABI || rl_core_init(&guest, rl_ppc_cpu()))
        return 1;
    session s = {0};
    int rc = run(&s, p, disc);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s.sched);
    rl_thread_bind(NULL);
    rl_thread_free(s.thread);
    if (s.fl)
        rlfl_free(s.fl);
    if (s.renderer)
        ps4_gx_release();
    ps4_video_close();
    ps4_input_close();
    rl_gc_run_attach(NULL);
    rl_gc_destroy(s.machine);
    rl_startup_abort(s.tx);
    if (s.committed)
        rl_units_reset();
    rl_set_mem_base(NULL);
    if (s.range)
        sceKernelMunmap(s.range, 1ull << 32);
    return rc;
}
