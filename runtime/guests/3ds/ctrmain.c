/**
 * @file ctrmain.c
 * @brief rl_3ds_main: the process's start (address space, lifted units in
 * the dispatch table, stop-report context, the main thread) and its run to
 * the end, headless.
 */
#include "display.h"
#include "gsp.h"
#include "pica.h"
#include "ctr.h"
#include "srv_fs.h"
#include "services.h"

#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *g_debug_file;

static const char *const g_stereo_modes[] = { "off", "full", "half" };
static const char *const g_stereo_labels[] = { "Off", "Side by side, full width", "Side by side, half width" };
static const char *const g_bottom_modes[] = { "below", "beside", "hidden" };
static const char *const g_bottom_labels[] = { "Below the top screen", "Beside the top screen", "Hidden" };
static const rl_setting_def g_stereo_settings[] = {
    {
        .key = "video.ctr_stereo",
        .type = RL_SETTING_ENUM,
        .label = "3D picture",
        .apply = RL_APPLY_LIVE,
        .description = "Off uses the normal window; full sends two 1920×1080 eyes; half packs them into 1920×1080",
        .choices = g_stereo_modes,
        .nchoices = sizeof g_stereo_modes / sizeof g_stereo_modes[0],
        .choice_labels = g_stereo_labels,
        .help = "For 3D glasses and displays that take a picture for each eye.",
        .page = "Graphics",
        .section = "3D",
        .guests = "3ds",
        .order = -30,
    },
    {
        .key = "video.ctr_depth",
        .type = RL_SETTING_INT,
        .label = "3D depth",
        .apply = RL_APPLY_LIVE,
        .description = "Position of the guest's 3D slider in percent when stereo output is enabled",
        .def_int = 100,
        .min_int = 0,
        .max_int = 100,
        .help = "How much depth the game draws.",
        .slider_min_label = "Off",
        .slider_max_label = "Full",
        .locked_when = "video.ctr_stereo=off",
        .page = "Graphics",
        .section = "3D",
        .guests = "3ds",
        .order = -29,
    },
    {
        .key = "video.ctr_bottom",
        .type = RL_SETTING_ENUM,
        .apply = RL_APPLY_LIVE,
        .label = "Bottom screen in 3D",
        .choices = g_bottom_modes,
        .nchoices = sizeof g_bottom_modes / sizeof g_bottom_modes[0],
        .choice_labels = g_bottom_labels,
        .locked_when = "video.ctr_stereo=off",
        .page = "Graphics",
        .section = "3D",
        .guests = "3ds",
        .order = -28,
    },
};

int ctr_declare_stereo_settings(void)
{
    return rl_settings_declare(g_stereo_settings, sizeof g_stereo_settings / sizeof g_stereo_settings[0]);
}

static void debug_out(const char *s, size_t n)
{
    if (g_debug_file) {
        fwrite(s, 1, n, g_debug_file);
        fflush(g_debug_file);
    }
}

static bool report_peek(uint64_t a, void *out, size_t n)
{
    if (!ctr_p.vm_ready || a > 0xFFFFFFFFull || n > 0x100000000ull - a)
        return false;
    if (!ctr_mem_ok((uint32_t)a, (uint32_t)n, false))
        return false;
    rl_vm_kernel_read(&ctr_p.vm, out, a, n);
    return true;
}

static void report_where(uint64_t a, char *buf, size_t n)
{
    static const char *const states[] = { "free",     "reserved", "I/O",     "static", "code",       "private",
                                          "shared",   "linear",   "aliased", "alias",  "alias code", "locked" };
    if (!ctr_p.vm_ready || a > 0xFFFFFFFFull) {
        snprintf(buf, n, "outside the address space");
        return;
    }
    rl_vm_block b = rl_vm_query(&ctr_p.vm, a);
    uint32_t s = (uint32_t)(b.tag & 0xFFu);
    snprintf(buf, n, "%s memory", s < 12 ? states[s] : "unknown");
}

static const rl_report_guest g_report_guest = { report_peek, report_where, 0, NULL };

static int fail(const char *what)
{
    fprintf(stderr, "relift-3ds: %s\n", what);
    return 1;
}

static int run_program(const rl_3ds_program *p, const rl_3ds_launch *new_launch, int argc, char **argv);

int rl_3ds_main_with_launch(const rl_3ds_program *p, const rl_3ds_launch *launch, int argc, char **argv)
{
    if (launch->new_exclusive && launch->model == RL_3DS_MODEL_OLD)
        return fail("This title requires a New Nintendo 3DS and cannot run with model = \"old\".");
    if (launch->new_exclusive || launch->model == RL_3DS_MODEL_NEW) {
        if (launch->new_mode != 1u && launch->new_mode != 2u) {
            if (launch->new_mode == UINT8_MAX)
                rl_log(RL_LOG_DEBUG, "3ds", "New memory layout: input %s, mode absent", launch->input_kind);
            else
                rl_log(RL_LOG_DEBUG, "3ds", "New memory layout: input %s, mode %u", launch->input_kind,
                       (unsigned)launch->new_mode);
            return fail("This title uses a New Nintendo 3DS memory layout that relift doesn't support yet.");
        }
        return run_program(p, launch, argc, argv);
    }
    return rl_3ds_main(p, argc, argv);
}

int rl_3ds_main(const rl_3ds_program *p, int argc, char **argv)
{
    return run_program(p, NULL, argc, argv);
}

static int run_program(const rl_3ds_program *p, const rl_3ds_launch *new_launch, int argc, char **argv)
{
    const char *debug_path = NULL;
    ctr_display_opts screens = { .title = p->title };
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless")) {
            screens.headless = true;
            continue;
        }
        if (!strcmp(a, "--stats"))
            continue;
        if (!strcmp(a, "--debug-out") && i + 1 < argc)
            debug_path = argv[++i];
        else if (!strcmp(a, "--png") && i + 1 < argc)
            screens.png = argv[++i];
        else if (!strcmp(a, "--png-dir") && i + 1 < argc)
            screens.png_dir = argv[++i];
        else if ((!strcmp(a, "--png-every") || !strcmp(a, "--frames")) && i + 1 < argc) {
            char *end;
            unsigned long n = strtoul(argv[++i], &end, 10);
            if (*end || n > UINT32_MAX) {
                fprintf(stderr, "relift-3ds: %s needs a number\n", a);
                return 2;
            }
            *(a[2] == 'p' ? &screens.png_every : &screens.frames) = (uint32_t)n;
        } else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-3ds: unknown option %s\n", a);
            return 2;
        }
    }
    if (debug_path)
        g_debug_file = strcmp(debug_path, "-") ? fopen(debug_path, "wb") : stdout;
    if (debug_path && !g_debug_file)
        return fail("cannot open the --debug-out file");
    if (!rl_cfg()->loaded)
        rl_config_load();
    rl_settings_set_game(p->project);
    if (ctr_declare_stereo_settings() < 0)
        return fail("cannot register the stereo settings");
    rl_settings_args(argc, argv);
    ctr_pica_require();
    static const rl_guest_desc guest = { .name = "3ds", .page_size = CTR_PAGE, .address_bits = 32, .tick_hz = CTR_TICK_HZ };
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return fail("cannot start the runtime core");
    if (new_launch) {
        if (new_launch->new_mode == 2u)
            ctr_process_init_new_dev1();
        else
            ctr_process_init_new_prod();
        ctr_p.new_cpu_config = new_launch->cpu_config & 3u;
        rl_log(RL_LOG_DEBUG, "3ds", "New CPU controls: fast clock %s, L2 %s; CPU and cache timing are not modeled",
               ctr_p.new_cpu_config & 1u ? "on" : "off", ctr_p.new_cpu_config & 2u ? "on" : "off");
    } else {
        ctr_process_init();
    }
    ctr_services_install();
    ctr_p.uploads = p->uploads;
    ctr_p.identity = p->identity;
    ctr_p.allowed = p->services;
    ctr_p.allowed_count = p->service_count;
    ctr_p.debug_out = g_debug_file ? debug_out : NULL;
    if (ctr_mem_init(p->segments, p->segment_count, p->stack_size) != 0 || ctr_gsp_init() != 0) {
        ctr_mem_release_backings();
        return fail("cannot map the code set");
    }
    rl_set_mem_base(ctr_p.vm.base);
    rl_fault_install(&ctr_p.vm);
    rl_report_set_guest(&g_report_guest);
    rl_report_info("guest", "3ds");
    if (p->title)
        rl_report_info("title", p->title);
    ctr_fs_configure(p->romfs);
    ctr_shared_font_use(p->font);
    rl_report_info("shared font", p->font ? "game.font" : "relift's own");
    for (uint32_t i = 0; i < p->segment_count; i++) {
        static const char *const names[] = { "text", "rodata", "data" };
        rl_report_module(i < 3 ? names[i] : "segment", p->segments[i].addr, p->segments[i].size, NULL);
    }
    rl_startup *tx = rl_startup_begin();
    if (rl_startup_units(tx, p->units, p->unit_count) != 0 || rl_startup_commit(tx) != 0) {
        rl_startup_abort(tx);
        ctr_mem_release_backings();
        return fail("cannot register the lifted units");
    }
    ctr_pica_start();
    uint32_t code = 0;
    if (screens.png_dir && !screens.png_every)
        screens.png_every = 1;
    int status = ctr_display_run(&screens, p->entry, p->priority, &code);
    if (status != 0) {
        ctr_lock();
        ctr_process_exit(1);
        ctr_unlock();
    }
    ctr_pica_stop();
    if (g_debug_file && g_debug_file != stdout)
        fclose(g_debug_file);
    g_debug_file = NULL;
    if (status != 0)
        return fail("cannot start the main thread");
    rl_log(RL_LOG_INFO, "3ds", "process exited with code %u", code);
    return (int)code;
}
