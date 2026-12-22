/**
 * @file gcmain.c
 * @brief The GameCube program's host side: the guest space with MEM1 at
 * its cached window, the boot of the DOL, the units, and one guest thread
 * from the DOL's entry to its halt. No interrupts, video or audio yet.
 */
#include <relift/finish.h>
#include <relift/window.h>
#include "gcmain.h"
#include "gxstamp.h"
#include "ios.h"
#include "wii_settings.h"
#include "wii_ax.h"
#include <relift/settings.h>

#include "number.h"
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

typedef struct gc_launch {
    const rl_gc_program *program;
    const char *uart, *disc, *card;
    bool no_card, raw;
    rl_window *window;
    rl_gxvk *gx;
    uint8_t *picture;
    size_t picture_cap;
    bool picture_failed;
} gc_launch;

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

static bool gx_present(gc_launch *launch, uint64_t field)
{
    uint32_t w, h;
    (void)rl_gxvk_frame(launch->gx, NULL, 0, &w, &h);
    size_t pixels = (size_t)w * h;
    size_t bytes = pixels * 4;
    if (!bytes)
        return true;
    if (bytes > launch->picture_cap) {
        uint8_t *picture = realloc(launch->picture, bytes);
        if (!picture)
            return false;
        launch->picture = picture;
        launch->picture_cap = bytes;
    }
    uint32_t sw, sh;
    if (rl_gxvk_frame_shown(launch->gx, launch->picture, launch->picture_cap, &w, &h, &sw, &sh) != field)
        return true;
    for (size_t i = 0; i < (size_t)w * h; ++i)
        memmove(launch->picture + 3 * i, launch->picture + 4 * i, 3);
    return rl_window_present_rgb_shown(launch->window, launch->picture, w, h, sw, sh);
}

static void gx_scanout(void *user, uint64_t field, uint32_t addr, uint32_t odd, uint32_t width, uint32_t height, uint32_t stride)
{
    gc_launch *launch = user;
    rl_gxvk_scanout(launch->gx, field, addr, odd, width, height, stride);
    if (launch->window && !launch->picture_failed && !gx_present(launch, field)) {
        launch->picture_failed = true;
        fprintf(stderr, "relift-gc: cannot present the VI frame\n");
    }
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

static bool gx_attach(rl_gc *m, gc_launch *launch)
{
    if (getenv("RELIFT_GC_NO_GPU") || (!rlfl_new && !launch->window))
        return true;
    g_mach = m;
    launch->gx = g_vk = rl_gxvk_create_for(launch->program->model != RL_GC_WII);
    if (launch->window && !g_vk)
        return false;
    rlfl_sink sink = { 0 };
    if (g_vk) {
        rl_gxvk_set_display_machine(g_vk, m);
        rl_gxvk_set_mem1(g_vk, rl_gc_mem1(m), RL_GC_MEM1_SIZE, g_stamps.mem1);
        rl_gxvk_set_mem2(g_vk, rl_gc_ram(m, RL_GC_MEM2_PHYS, 1), RL_GC_MEM2_SIZE);
        rl_gxvk_sink(g_vk, &sink);
        if (launch->raw) {
            rl_gxvk_raw_capture(g_vk, true);
            sink.copy = gx_copy;
        } else {
            rl_gc_set_scanout(m, gx_scanout, launch);
        }
    } else {
        fprintf(stderr, "relift-gc: no Vulkan device; draws and copies are dropped\n");
    }
    if (!rlfl_new)
        return true;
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
    rl_gc_set_gx(m, gx_bytes, NULL);
    if (rlfl_zcontrol)
        rl_gc_set_efb(m, gx_efb, g_vk);
    rl_gc_set_pe_feedback(m, rl_gxvk_pe_read, g_vk);
    if (g_stamps.mem1 && (!mem2 || g_stamps.mem2) && rlfl_set_stamps &&
        !rlfl_set_stamps(g_fl, rl_gc_gx_stamp, &g_stamps) && g_vk)
        gc_register_resident(g_fl, g_vk);
    return true;
}

static void gx_detach(void)
{
    if (g_fl && rlfl_free)
        rlfl_free(g_fl);
    g_fl = NULL;
    rl_gxvk_destroy(g_vk);
    g_vk = NULL;
    g_mach = NULL;
}

static void to_file(void *user, uint8_t b) { fputc(b, (FILE *)user); }

static int run_guest(gc_launch *launch);

static int run_player(void *arg)
{
    gc_launch *launch = arg;
    const rl_window_backend *backend = rl_window_backend_current();
    if (backend) {
        const char *title = launch->program->model == RL_GC_WII ? "Wii" : "GameCube";
        if (!backend->open || !backend->close || !backend->present_rgb ||
            !(launch->window = backend->open(title, 640, 480))) {
            fprintf(stderr, "relift-gc: cannot open a video window\n");
            return 1;
        }
    }
    rl_window_set_fit(launch->window, true);
    int status = run_guest(launch);
    if (launch->window)
        backend->close(launch->window);
    free(launch->picture);
    return status;
}

static void display_settings(const gc_launch *launch, int argc, char **argv)
{
    static const char *const choices[] = {"auto", "4:3", "16:9"};
    static const char *const labels[] = {"Auto", "4:3", "16:9"};
    static const rl_setting_def aspect = {
        .key = "picture.aspect", .type = RL_SETTING_ENUM, .label = "Aspect ratio", .page = "Picture",
        .order = 15, .scope = RL_SCOPE_GAME, .apply = RL_APPLY_LIVE, .env = "RELIFT_GC_ASPECT",
        .help = "Use the console default or force a display shape",
        .choices = choices, .choice_labels = labels, .nchoices = 3,
    };
    rl_settings_declare(&aspect, 1);
    bool wii = launch->program->model == RL_GC_WII;
    if (wii)
        rl_wii_declare_settings();
    FILE *disc = launch->disc ? fopen(launch->disc, "rb") : NULL;
    if (disc) {
        uint8_t code[6];
        char id[32];
        if (fread(code, 1, sizeof code, disc) == sizeof code &&
            rl_settings_make_game_id(id, sizeof id, wii ? "wii" : "gc", code, sizeof code))
            rl_settings_set_game(id);
        fclose(disc);
    }
    rl_settings_args(argc, argv);
}

int rl_gc_main(const rl_gc_program *p, int argc, char **argv)
{
    gc_launch launch = {.program = p};
    bool headless = false;
    const char *frames = getenv("RELIFT_GC_FRAMES");
    g_stop_frame = 0;
    if (frames) {
        char error[160];
        if (!rl_number_u64("RELIFT_GC_FRAMES", frames, 10, 0, UINT64_MAX, &g_stop_frame, error, sizeof error)) {
            fprintf(stderr, "relift-gc: %s\n", error);
            return 2;
        }
    }
    /* RELIFT_GC_DUMP_RAW=1 captures pre-conversion EFB copies instead of the VI-selected XFB. */
    const char *capture = getenv("RELIFT_GC_DUMP_RAW");
    launch.raw = capture && !strcmp(capture, "1");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--uart") && i + 1 < argc)
            launch.uart = argv[++i];
        else if (!strcmp(argv[i], "--disc") && i + 1 < argc)
            launch.disc = argv[++i];
        else if (!strcmp(argv[i], "--card") && i + 1 < argc)
            launch.card = argv[++i];
        else if (!strcmp(argv[i], "--no-card"))
            launch.no_card = true;
        else if (!strcmp(argv[i], "--raw-efb"))
            launch.raw = true;
        else if (!strcmp(argv[i], "--headless"))
            headless = true;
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
    display_settings(&launch, argc, argv);
    if (rlfl_new && !getenv("RELIFT_GC_NO_GPU"))
        gc_load_resident(argc, argv);
    return headless || launch.raw ? run_guest(&launch) : rl_window_main(run_player, &launch);
}

static int run_guest(gc_launch *launch)
{
    const rl_gc_program *p = launch->program;
    const char *uart = launch->uart, *disc = launch->disc, *card = launch->card;
    if (!getenv("RELIFT_GC_NO_GPU") && (rlfl_new || launch->window))
        rl_gxvk_require_for(p->model != RL_GC_WII);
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
    rl_startup *tx = rl_startup_begin();
    struct rl_thread *t = NULL;
    rl_sched *s = NULL;
    FILE *out = stdout;
    if (rl_startup_units(tx, p->units, p->unit_count) != 0) {
        fprintf(stderr, "relift-gc: the lifted units do not match this runtime\n");
        goto failed;
    }
    if (uart && !(out = fopen(uart, "wb"))) {
        fprintf(stderr, "relift-gc: cannot write %s\n", uart);
        goto failed;
    }
    rl_gc_set_uart(m, to_file, out);
    g_log = out;
    if (!gx_attach(m, launch)) {
        fprintf(stderr, "relift-gc: cannot set up the GPU\n");
        goto failed;
    }
    rl_gc_run_attach(m);
    if (rl_gc_code_init(p->units, p->unit_count, p->traced, p->traced_count) != 0)
        goto failed;
    t = rl_thread_alloc();
    if (!t)
        goto failed;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    rl_gc_boot_cpu(c);
    /* One CPU on the scheduler, a tick per cycle; lifted code charges a
     * cycle per instruction and syncs after each block. The slice bounds
     * how late an interrupt pending while MSR[EE] was clear is taken once
     * an mtmsr sets it (10 us; rl_set_irq_mask is not lowered yet). */
    rl_sched_config cfg = {.slice = cpu_hz / 100000u};
    s = rl_sched_create(&cfg);
    rl_sched_cpu *k = s ? rl_sched_add_cpu(s, 1) : NULL;
    if (!k || rl_sched_attach(k, t) != 0) {
        fprintf(stderr, "relift-gc: cannot set up the scheduler\n");
        goto failed;
    }
    rl_gc_run_clock(k);
    rl_sched_run(k);
    if (disc) {
        /* code_init captured the lifted image's hashes. Discard that image:
         * only the bytes supplied by BS2 and its disc reads may run. */
        rl_gc_code_invalidate(RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
        if (!rl_gc_mount_disc(m, disc)) {
            fprintf(stderr, "relift-gc: cannot read the disc: %s\n", disc);
            goto failed;
        }
        /* Slot A holds the game's own card, blank on first use, unless --card or --no-card says otherwise. */
        if (!card && !launch->no_card) {
            const char *dir = getenv("RELIFT_SAVE");
            if (!rl_gc_mount_default_card(m, dir && *dir ? dir : "save"))
                fprintf(stderr, "relift-gc: no memory card in slot A (cannot create the game's card)\n");
        }
        if (!rl_gc_bs2(m, c, vm.base, &entry)) {
            fprintf(stderr, "relift-gc: disc boot failed: %s\n", disc);
            goto failed;
        }
    }
    const char *coef = getenv("RELIFT_WII_DSP_COEF");
    if (p->model == RL_GC_WII && coef && *coef && !rl_wii_ax_load_coef(m, coef)) {
        fprintf(stderr, "relift-gc: invalid or unreadable DSP coefficient image: %s\n", coef);
        goto failed;
    }
    if (p->model == RL_GC_WII && !rl_wii_ios_init(m)) {
        fprintf(stderr, "relift-gc: cannot initialize IOS\n");
        goto failed;
    }
    if (rl_startup_commit(tx) != 0) {
        tx = NULL;
        goto failed;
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
    int status = !launch->picture_failed && r == RL_PENDING && c->pend.kind == RL_PEND_EXIT_PROCESS ? (int)c->pend.code : 1;
    gx_detach();
    fflush(out);
    if (out != stdout)
        fclose(out);
    rl_gc_run_attach(NULL);
    rl_gc_destroy(m);
    return status;

failed:
    rl_wii_ios_destroy(m);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    if (t) {
        rl_thread_bind(NULL);
        rl_thread_free(t);
    }
    rl_startup_abort(tx);
    rl_gc_run_attach(NULL);
    gx_detach();
    if (out && out != stdout)
        fclose(out);
    g_log = NULL;
    rl_gc_destroy(m);
    rl_wstamp_free(g_stamps.mem1);
    rl_wstamp_free(g_stamps.mem2);
    rl_set_mem_base(NULL);
    rl_vm_destroy(&vm);
    return 1;
}
