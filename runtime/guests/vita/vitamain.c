/**
 * @file vitamain.c
 * @brief rl_vita_main: the process's start (address space, lifted units in
 * the dispatch table, stop-report context, the file system's folders, the
 * main thread running module_start) and its run to the end with its screen
 * (display.c).
 */
#include "vita.h"

#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *g_debug_file;

static void debug_out(const char *s, size_t n)
{
    if (g_debug_file) {
        fwrite(s, 1, n, g_debug_file);
        fflush(g_debug_file);
    }
}

static bool report_peek(uint64_t a, void *out, size_t n)
{
    if (!vita_p.vm_ready || a > 0xFFFFFFFFull || n > 0x100000000ull - a)
        return false;
    if (!vita_mem_ok((uint32_t)a, (uint32_t)n, false))
        return false;
    rl_vm_kernel_read(&vita_p.vm, out, a, n);
    return true;
}

static void report_where(uint64_t a, char *buf, size_t n)
{
    if (!vita_p.vm_ready || a > 0xFFFFFFFFull) {
        snprintf(buf, n, "outside the address space");
        return;
    }
    rl_vm_block b = rl_vm_query(&vita_p.vm, a);
    if (!(b.perm & RL_VM_R))
        snprintf(buf, n, "unmapped memory");
    else if (a >= VITA_ARENA_BASE && a < VITA_ARENA_END)
        snprintf(buf, n, "memory block, stack or TLS memory");
    else
        snprintf(buf, n, "module memory");
}

static const rl_report_guest g_report_guest = { report_peek, report_where, 0, NULL };

static int fail(const char *what)
{
    fprintf(stderr, "relift-vita: %s\n", what);
    return 1;
}

int rl_vita_main(const rl_vita_program *p, int argc, char **argv)
{
    const char *debug_path = NULL;
    vita_display_opts screen = { .title = p->title };
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless")) {
            screen.headless = true;
            continue;
        }
        if (!strcmp(a, "--stats"))
            continue;
        if (!strcmp(a, "--debug-out") && i + 1 < argc)
            debug_path = argv[++i];
        else if (!strcmp(a, "--png") && i + 1 < argc)
            screen.png = argv[++i];
        else if (!strcmp(a, "--png-dir") && i + 1 < argc)
            screen.png_dir = argv[++i];
        else if ((!strcmp(a, "--png-every") || !strcmp(a, "--frames")) && i + 1 < argc) {
            char *end;
            unsigned long n = strtoul(argv[++i], &end, 10);
            if (*end || n > 0xFFFFFFFFul) {
                fprintf(stderr, "relift-vita: %s takes a count\n", a);
                return 2;
            }
            *(a[2] == 'p' ? &screen.png_every : &screen.frames) = (uint32_t)n;
        }
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-vita: unknown option %s\n", a);
            return 2;
        }
    }
    if (debug_path)
        g_debug_file = strcmp(debug_path, "-") ? fopen(debug_path, "wb") : stdout;
    if (debug_path && !g_debug_file)
        return fail("cannot open the --debug-out file");
    if (screen.png_dir && !screen.png_every)
        screen.png_every = 1;
    if (!rl_cfg()->loaded)
        rl_config_load();
    if (!vita_ctrl_declare())
        return fail("cannot declare the input ports");
    rl_settings_args(argc, argv);
    static const rl_guest_desc guest = { .name = "vita", .page_size = VITA_PAGE, .address_bits = 32, .tick_hz = 1000000 };
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0)
        return fail("cannot start the runtime core");
    vita_process_init(p);
    vita_fs_configure(p->app_dir, p->title);
    vita_p.debug_out = g_debug_file ? debug_out : NULL;
    if (vita_mem_init(p->segments, p->segment_count) != 0)
        return fail("cannot map the module");
    rl_set_mem_base(vita_p.vm.base);
    rl_fault_install(&vita_p.vm);
    rl_report_set_guest(&g_report_guest);
    rl_report_info("guest", "vita");
    if (p->title)
        rl_report_info("title", p->title);
    for (uint32_t i = 0; i < p->segment_count; i++)
        rl_report_module(p->segments[i].exec ? "code" : "data", p->segments[i].addr, p->segments[i].size, NULL);
    rl_startup *tx = rl_startup_begin();
    if (rl_startup_units(tx, p->units, p->unit_count) != 0 || rl_startup_commit(tx) != 0) {
        rl_startup_abort(tx);
        return fail("cannot register the lifted units");
    }
    if (!p->module_start)
        return fail("the module has no module_start");
    uint32_t code = 0;
    if (vita_display_run(&screen, p->module_start, &code) != 0)
        return fail("cannot start the main thread");
    rl_log(RL_LOG_INFO, "vita", "process exited with code %u", code);
    if (g_debug_file && g_debug_file != stdout)
        fclose(g_debug_file);
    g_debug_file = NULL;
    return (int)code;
}
