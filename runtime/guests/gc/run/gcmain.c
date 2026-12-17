/**
 * @file gcmain.c
 * @brief The GameCube program's host side: the guest space with MEM1 at
 * its cached window, the boot of the DOL, the units, and one guest thread
 * from the DOL's entry to its halt. No interrupts, video or audio yet.
 */
#include <relift/finish.h>
#include "gcmain.h"
#include "gxstamp.h"
#include "ios.h"

#include <stdlib.h>
#include "ppc.h"

#include <stdio.h>
#include <string.h>

#include "gxvk.h"
#include "gxresident.h"
#include "hollywood.h"

/* The GPU: linked when librelift_gpu_flipperc.a is on the link line (the
 * weak reference stays NULL otherwise, and the gather pipe's bytes drop).
 * RELIFT_GC_FRAMES=<n> ends the run after the n-th VI field (--raw-efb: the n-th display copy). */
extern rlfl *rlfl_new(const uint8_t *mem1, size_t mem1_len, const rlfl_sink *sink) __attribute__((weak));
extern void rlfl_free(rlfl *g) __attribute__((weak));
extern int rlfl_write(rlfl *g, const uint8_t *bytes, size_t n) __attribute__((weak));
extern const char *rlfl_error(const rlfl *g) __attribute__((weak));
extern int rlfl_set_pe(rlfl *g, uint32_t mode) __attribute__((weak));
extern int rlfl_set_empty_sink(rlfl *g, void (*empty)(void *, uint32_t, uint32_t)) __attribute__((weak));
extern uint32_t rlfl_zcontrol(const rlfl *g) __attribute__((weak));
extern int rlfl_set_stamps(rlfl *g, uint64_t (*stamp)(void *user, uint32_t addr, uint32_t len), void *user)
    __attribute__((weak));
extern int rlfl_set_mem2(rlfl *g, const uint8_t *mem2, size_t mem2_len) __attribute__((weak));

static rl_gc *g_mach;
static rlfl *g_fl;
static rl_gxvk *g_vk;
static uint64_t g_stop_frame;
static FILE *g_log;
/* Both cached banks: CPU stores through any bus alias reach these host pages. */
static rl_gc_gx_stamps g_stamps;

static void gx_bytes(void *user, const uint8_t *bytes, size_t n)
{
    (void)user;
    static uint64_t total;
    static int trace = -1; /* RELIFT_GC_GX_TRACE, read once: a getenv per gather-pipe write was a tenth of lesson11's time */
    if (trace < 0)
        trace = getenv("RELIFT_GC_GX_TRACE") != NULL;
    total += n;
    if (trace && (total < 64 || total % 4096 < n))
        fprintf(stderr, "gx bytes %llu\n", (unsigned long long)total);
    if (rlfl_write(g_fl, bytes, n) != 0)
        fprintf(stderr, "relift-gc: gpu: %s\n", rlfl_error(g_fl));
}

static void gx_token(void *user, uint16_t value, uint32_t interrupt)
{
    if (!user || rl_gxvk_sync(user))
        rl_gc_pe_token(g_mach, value, interrupt != 0);
}

static void gx_finish(void *user)
{
    if (!user || rl_gxvk_sync(user))
        rl_gc_pe_finish(g_mach);
}

static void gx_copy(void *user, const rlfl_copy *c)
{
    rl_gxvk_copy(user, c);
    if (!c->to_texture && g_stop_frame && c->frame >= g_stop_frame) {
        if (g_log)
            fflush(g_log);
        rl_finish_exit(0);
    }
}

static void gx_scanout(void *user, uint64_t field, uint32_t addr, uint32_t odd, uint32_t width, uint32_t height, uint32_t stride)
{
    rl_gxvk_scanout(user, field, addr, odd, width, height, stride);
    if (g_stop_frame && field >= g_stop_frame) {
        if (g_log)
            fflush(g_log);
        rl_finish_exit(0);
    }
}

static uint32_t gx_efb(void *user, const rl_gc_efb *op)
{
    return rl_gxvk_efb(user, rlfl_zcontrol(g_fl), op);
}

static bool gx_attach(rl_gc *m, bool raw)
{
    if (!rlfl_new || getenv("RELIFT_GC_NO_GPU"))
        return true;
    g_mach = m;
    g_vk = rl_gxvk_create();
    rlfl_sink sink = { 0 };
    if (g_vk) {
        rl_gxvk_set_mem1(g_vk, rl_gc_mem1(m), RL_GC_MEM1_SIZE, g_stamps.mem1);
        rl_gxvk_set_mem2(g_vk, rl_gc_ram(m, RL_GC_MEM2_PHYS, 1), RL_GC_MEM2_SIZE);
        rl_gxvk_sink(g_vk, &sink);
        if (raw) {
            rl_gxvk_raw_capture(g_vk, true);
            sink.copy = gx_copy;
        } else {
            rl_gc_set_scanout(m, gx_scanout, g_vk);
        }
    } else {
        fprintf(stderr, "relift-gc: no Vulkan device; draws and copies are dropped\n");
    }
    sink.token = gx_token;
    sink.finish = gx_finish;
    g_fl = rlfl_new(rl_gc_mem1(m), RL_GC_MEM1_SIZE, &sink);
    if (!g_fl || (g_vk && rlfl_set_pe(g_fl, rl_gxvk_pe(g_vk)) != 0))
        return false;
    /* A Wii game's display lists, arrays and textures are in MEM2 as often as in MEM1. */
    const uint8_t *mem2 = rl_gc_ram(m, RL_GC_MEM2_PHYS, 1); /* NULL on a GameCube */
    if (mem2 && (!rlfl_set_mem2 || rlfl_set_mem2(g_fl, mem2, RL_GC_MEM2_SIZE) != 0))
        return false;
    /* The trace inspects full register images even for zero output vertices. */
    if (g_vk && rlfl_set_empty_sink && !getenv("RELIFT_GC_GX_TRACE"))
        rlfl_set_empty_sink(g_fl, rl_gxvk_empty);
    const char *f = getenv("RELIFT_GC_FRAMES");
    g_stop_frame = f ? strtoull(f, NULL, 10) : 0;
    rl_gc_set_gx(m, gx_bytes, NULL);
    if (rlfl_zcontrol)
        rl_gc_set_efb(m, gx_efb, g_vk);
    rl_gc_set_pe_feedback(m, rl_gxvk_pe_read, g_vk);
    if (g_stamps.mem1 && (!mem2 || g_stamps.mem2) && rlfl_set_stamps &&
        !rlfl_set_stamps(g_fl, rl_gc_gx_stamp, &g_stamps) && g_vk)
        gc_register_resident(g_fl, g_vk);
    return true;
}

static void to_file(void *user, uint8_t b) { fputc(b, (FILE *)user); }

int rl_gc_main(const rl_gc_program *p, int argc, char **argv)
{
    const char *uart = NULL, *disc = NULL, *card = NULL;
    bool no_card = false;
    /* RELIFT_GC_DUMP_RAW=1 captures pre-conversion EFB copies instead of the VI-selected XFB. */
    const char *capture = getenv("RELIFT_GC_DUMP_RAW");
    bool raw = capture && !strcmp(capture, "1");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--uart") && i + 1 < argc)
            uart = argv[++i];
        else if (!strcmp(argv[i], "--disc") && i + 1 < argc)
            disc = argv[++i];
        else if (!strcmp(argv[i], "--card") && i + 1 < argc)
            card = argv[++i];
        else if (!strcmp(argv[i], "--no-card"))
            no_card = true;
        else if (!strcmp(argv[i], "--raw-efb"))
            raw = true;
        else if ((!strcmp(argv[i], "--relift-set") || !strcmp(argv[i], "--relift-settings")) && i + 1 < argc)
            ++i;
        else if (!strncmp(argv[i], "--relift-set=", sizeof "--relift-set=" - 1) ||
                 !strncmp(argv[i], "--relift-settings=", sizeof "--relift-settings=" - 1))
            continue;
        else {
            fprintf(stderr, "relift-gc: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (rlfl_new && !getenv("RELIFT_GC_NO_GPU")) {
        gc_load_resident(argc, argv);
        rl_gxvk_require();
    }
    const uint32_t cpu_hz = p->model == RL_GC_WII ? RL_WII_CPU_HZ : RL_GC_CPU_HZ;
    rl_guest_desc guest = {.name = "gc", .page_size = 0x1000, .address_bits = 32, .tick_hz = cpu_hz};
    if (rl_core_init(&guest, rl_ppc_cpu()) != 0)
        return 1;
    static rl_vm vm;
    if (rl_vm_init_size(&vm, 1ull << 32, 0) != 0) {
        fprintf(stderr, "relift-gc: cannot reserve the guest address space\n");
        return 1;
    }
    rl_set_mem_base(vm.base);
    if (rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH) != 0) {
        fprintf(stderr, "relift-gc: cannot map MEM1\n");
        return 1;
    }
    rl_fault_install(&vm);
    g_stamps = (rl_gc_gx_stamps){rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE), NULL};
    uint8_t *mem2 = NULL;
    if (p->model == RL_GC_WII) {
        if (rl_vm_set(&vm, RL_GC_MEM2_CACHED, RL_GC_MEM2_SIZE, RL_VM_RW, 0, RL_VM_FRESH) != 0)
            return 1;
        mem2 = vm.base + RL_GC_MEM2_CACHED;
        g_stamps.mem2 = rl_wstamp_new(&vm, RL_GC_MEM2_CACHED, RL_GC_MEM2_SIZE);
    }
    rl_gc *m = rl_gc_create_model_on(p->model, vm.base + RL_GC_MEM1_CACHED, mem2);
    if (!m) {
        fprintf(stderr, "relift-gc: cannot create the machine\n");
        return 1;
    }
    if (card && !rl_gc_mount_card(m, card)) {
        fprintf(stderr, "relift-gc: cannot open raw memory card %s\n", card);
        rl_gc_destroy(m);
        return 1;
    }
    uint32_t entry = 0;
    rl_gc_boot_err e = rl_gc_boot_dol(m, p->dol, p->dol_len, &entry);
    if (e != RL_GC_BOOT_OK) {
        fprintf(stderr, "relift-gc: the DOL does not boot (error %d)\n", (int)e);
        return 1;
    }
    if (rl_units_register(p->units, p->unit_count) != 0) {
        fprintf(stderr, "relift-gc: the lifted units do not match this runtime\n");
        return 1;
    }
    FILE *out = stdout;
    if (uart && !(out = fopen(uart, "wb"))) {
        fprintf(stderr, "relift-gc: cannot write %s\n", uart);
        return 1;
    }
    rl_gc_set_uart(m, to_file, out);
    g_log = out;
    if (!gx_attach(m, raw)) {
        fprintf(stderr, "relift-gc: cannot set up the GPU\n");
        return 1;
    }
    rl_gc_run_attach(m);
    if (rl_gc_code_init(p->units, p->unit_count, p->traced, p->traced_count) != 0)
        return 1;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return 1;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    rl_gc_boot_cpu(c);
    /* One CPU on the scheduler, a tick per cycle; lifted code charges a
     * cycle per instruction and syncs after each block. The slice bounds
     * how late an interrupt pending while MSR[EE] was clear is taken once
     * an mtmsr sets it (10 us; rl_set_irq_mask is not lowered yet). */
    rl_sched_config cfg = {.slice = cpu_hz / 100000u};
    rl_sched *s = rl_sched_create(&cfg);
    rl_sched_cpu *k = s ? rl_sched_add_cpu(s, 1) : NULL;
    if (!k || rl_sched_attach(k, t) != 0) {
        fprintf(stderr, "relift-gc: cannot set up the scheduler\n");
        return 1;
    }
    rl_gc_run_clock(k);
    rl_sched_run(k);
    if (disc) {
        /* code_init captured the lifted image's hashes. Discard that image:
         * only the bytes supplied by BS2 and its disc reads may run. */
        rl_gc_code_invalidate(RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
        if (!rl_gc_mount_disc(m, disc)) {
            fprintf(stderr, "relift-gc: cannot read the disc: %s\n", disc);
            rl_sched_destroy(s);
            rl_gc_destroy(m);
            return 1;
        }
        /* Slot A holds the game's own card, blank on first use, unless --card or --no-card says otherwise. */
        if (!card && !no_card) {
            const char *dir = getenv("RELIFT_SAVE");
            if (!rl_gc_mount_default_card(m, dir && *dir ? dir : "save"))
                fprintf(stderr, "relift-gc: no memory card in slot A (cannot create the game's card)\n");
        }
        if (!rl_gc_bs2(m, c, vm.base, &entry)) {
            fprintf(stderr, "relift-gc: disc boot failed: %s\n", disc);
            rl_sched_destroy(s);
            rl_gc_destroy(m);
            return 1;
        }
    }
    if (p->model == RL_GC_WII && !rl_wii_ios_init(m)) {
        fprintf(stderr, "relift-gc: cannot initialize IOS\n");
        rl_sched_destroy(s);
        rl_gc_destroy(m);
        return 1;
    }
    int r = rl_call_guest(c, vm.base, entry);
    rl_wii_ios_destroy(m);
    if (getenv("RELIFT_GC_STATS")) {
        const rl_gc_run_stats *g = rl_gc_run_get_stats();
        const rl_ppc_stats *a = rl_ppc_get_stats();
        uint64_t cyc = rl_sched_cycles(k);
        /* Per guest second at the CPU clock, for the thread-switch costs
         * (docs/abi.md, "The Gekko"): a switch drops the host frames above
         * the run loop, and each later return into one of them goes
         * through dispatch (returns elsewhere). */
        double secs = (double)cyc / cpu_hz;
        fprintf(stderr,
                "relift-gc: cycles %llu (%.3f guest s), interrupts %llu, switches at interrupts %llu, "
                "returns elsewhere %llu (%.0f/s), misses %llu\n",
                (unsigned long long)cyc, secs, (unsigned long long)g->irqs, (unsigned long long)g->switches,
                (unsigned long long)a->elsewhere, secs > 0 ? (double)a->elsewhere / secs : 0.0,
                (unsigned long long)a->misses);
    }
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    int status = r == RL_PENDING && c->pend.kind == RL_PEND_EXIT_PROCESS ? (int)c->pend.code : 1;
    fflush(out);
    if (out != stdout)
        fclose(out);
    rl_gc_destroy(m);
    return status;
}
