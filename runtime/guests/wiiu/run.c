/**
 * @file run.c
 * @brief Starting an RPX: the core, the 32-bit address space, the segments,
 * each import's stub bound to its host function, the main thread, and the
 * calls of `__preinit_user` and the entry point.
 */
#include "wiiu.h"
#include "quit.h"

#include <relift/ports.h>
#include <relift/screens.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SYS_BASE 0x01F00000u
#define SYS_SIZE 0x00010000u
#define HEAP_BASE 0x20000000u
#define HEAP_SIZE 0x04000000u
#define STACK_TOP 0x30000000u
#define LOADER_BASE 0xC0000000u

static const rl_guest_desc g_guest = {.name = "wiiu", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_WIIU_TICK_HZ};

static rl_vm g_vm;

bool rl_wiiu_span(uint64_t addr, uint64_t size, uint32_t perms)
{
    if (!g_vm.base || addr >= g_vm.size || size > g_vm.size - addr)
        return false;
    for (uint64_t end = addr + size; addr < end;) {
        rl_vm_block b = rl_vm_query(&g_vm, addr);
        uint64_t next = b.addr + b.size;
        if ((b.perm & perms) != perms || next <= addr)
            return false;
        addr = next;
    }
    return true;
}

#define CALLBACK_RETURN 0x01FFBFF0u

static uint64_t callback_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rl_guest_fatal(c, "wiiu", "guest callback returned past its caller");
}

int rl_wiiu_call_callback(rl_ctx *c, uint8_t *mem, uint32_t at, const uint32_t *args, unsigned n, uint32_t *value)
{

    uint8_t regs[offsetof(rl_ctx, excl)];
    memcpy(regs, c, sizeof regs);
    for (unsigned i = 0; i < n && i < 8; ++i)
        c->r[3 + i] = args[i];
    c->r[1] = (c->r[1] - 0x40) & ~UINT64_C(15);
    c->lr = CALLBACK_RETURN;
    int rc = rl_call_guest(c, mem, at);
    if (rc == RL_OK) {
        if (value)
            *value = (uint32_t)c->r[3];
        memcpy(c, regs, sizeof regs);
    }
    return rc;
}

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
static int bind_imports(rl_startup *tx, const rl_wiiu_image *im, uint8_t *mem)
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
            if (rl_startup_set(tx, m->at, fn) != 0)
                return -1;
        } else {
            rl_wiiu_st32(mem, m->at, slot);
            if (rl_startup_set(tx, slot, fn) != 0)
                return -1;
            slot += 4;
        }
    }
    return 0;
}

static bool map_image(const rl_wiiu_image *im, uint64_t stack, uint64_t *hi)
{
    if (rl_vm_set(&g_vm, SYS_BASE, SYS_SIZE, RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&g_vm, 0xF4000000u, 0x02000000u, RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&g_vm, 0xE0000000u, RL_WIIU_FG_SIZE, RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&g_vm, HEAP_BASE, HEAP_SIZE, RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&g_vm, STACK_TOP - stack, stack, RL_VM_RW, 1, RL_VM_FRESH) != 0 ||
        rl_vm_set(&g_vm, RL_WIIU_CELL_BASE, 0x20000, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return false;
    for (uint32_t i = 0; i < im->nseg; i++) {
        const rl_wiiu_segment *s = &im->seg[i];
        if (s->addr >= LOADER_BASE || !s->size)
            continue;
        uint64_t a = s->addr & ~0xFFFull, e = up((uint64_t)s->addr + s->size);
        if (e > LOADER_BASE || rl_vm_set(&g_vm, a, e - a, RL_VM_RW, 1, RL_VM_KEEP) != 0)
            return false;
        rl_vm_kernel_write(&g_vm, s->addr, s->data, s->size);
        if (s->flags & 1 && e > *hi)
            *hi = e;
        if ((s->flags & 1) && rl_vm_set(&g_vm, a, e - a, RL_VM_RX, 1, RL_VM_KEEP) != 0)
            return false;
    }
    return true;
}

static int run_rpx(const rl_unit *unit, const uint8_t *bytes, size_t len)
{
    rl_wiiu_image im;
    if (rl_wiiu_image_parse(&im, bytes, len) != 0) {
        fprintf(stderr, "wiiu: not a load image\n");
        return 2;
    }
    uint64_t stack = up(im.stack < 0x100000u ? 0x100000u : im.stack);
    if (stack > STACK_TOP - (HEAP_BASE + HEAP_SIZE)) {
        fprintf(stderr, "wiiu: the requested stack does not fit its guest region\n");
        rl_wiiu_image_free(&im);
        return 4;
    }
    if (rl_core_init(&g_guest, rl_ppc_cpu()) != 0) {
        rl_wiiu_image_free(&im);
        return 3;
    }
    rl_ppc_set_timebase_hz(RL_WIIU_TICK_HZ);
    if (rl_vm_init_size(&g_vm, 1ull << 32, 0) != 0) {
        rl_wiiu_image_free(&im);
        return 4;
    }
    uint8_t *mem = g_vm.base;
    uint64_t lo = RL_WIIU_CELL_BASE, hi = 0;
    if (!map_image(&im, stack, &hi)) {
        rl_vm_destroy(&g_vm);
        rl_wiiu_image_free(&im);
        return 4;
    } else {
        rl_set_mem_base(mem);
        rl_fault_install(&g_vm);
    }
    rl_startup *tx = rl_startup_begin();
    struct rl_thread *t = NULL;
    int error = 6;
    if (rl_startup_flat(tx, lo, hi, &unit, 1, NULL) != 0)
        goto fail;
    error = 7;
    if (bind_imports(tx, &im, mem) != 0 || rl_wiiu_dyn_init(tx) != 0 ||
        rl_startup_set(tx, CALLBACK_RETURN, callback_return) != 0)
        goto fail;
    error = 8;
    t = rl_thread_alloc();
    if (!t)
        goto fail;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    error = 9;
    if (rl_wiiu_coreinit_init(c, mem) != 0)
        goto fail;
    if (rl_startup_commit(tx) != 0) {
        tx = NULL;
        goto fail;
    }
    g_imports = im.imp;
    g_nimports = im.nimp;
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

fail:
    if (t) {
        rl_thread_bind(NULL);
        rl_thread_free(t);
    }
    rl_startup_abort(tx);
    rl_set_mem_base(NULL);
    rl_vm_destroy(&g_vm);
    rl_wiiu_image_free(&im);
    return error;
}

typedef struct wiiu_run {
    const rl_unit *unit;
    const uint8_t *bytes;
    size_t len;
    const rl_wiiu_options *options;
} wiiu_run;

static const rl_setting_def g_separate_windows = {
    .key = "video.wiiu_separate_windows",
    .type = RL_SETTING_BOOL,
    .apply = RL_APPLY_LIVE,
    .label = "Separate GamePad window",
    .description = "Shows Wii U TV and GamePad output in separate desktop windows instead of sharing one window.",
    .env = "RELIFT_WIIU_SEPARATE_WINDOWS",
    .hosts = RL_HOST_DESKTOP,
    .def_int = 1,
    .page = "Screens",
    .order = 10,
};

static bool quit;

bool rl_wiiu_window_quit(void) { return __atomic_load_n(&quit, __ATOMIC_ACQUIRE); }

static void on_window(void *user, rl_window *window, int event)
{
    (void)user;
    (void)window;
    if (event == RL_WINDOW_CLOSE && !__atomic_exchange_n(&quit, true, __ATOMIC_ACQ_REL))
        rl_quit_request(0);
}

static int run_window(void *arg)
{
    const wiiu_run *run = arg;
    const rl_window_backend *backend = rl_window_backend_current();
    rl_window *window = backend && backend->present_rgb ? backend->open("relift - Wii U TV", 1280, 720) : NULL;
    if (backend && !window) {
        fprintf(stderr, "wiiu: cannot open a video window\n");
        return 1;
    }
    rl_wiiu_fs_init(run->bytes, run->len, run->options);
    rl_wiiu_ax_configure(run->options);
    rl_wiiu_gx2_window(window);
    rl_wiiu_vpad_window(window);
    int result = run_rpx(run->unit, run->bytes, run->len);
    rl_wiiu_ax_shutdown();
    if (!rl_wiiu_fs_shutdown()) {
        fprintf(stderr, "wiiu: cannot close filesystem handles\n");
        if (!result)
            result = 1;
    }
    rl_wiiu_vpad_window(NULL);
    rl_wiiu_gx2_window(NULL);
    if (window)
        backend->close(window);
    return result;
}

static int launch_image(const rl_unit *unit, const uint8_t *bytes, size_t len, const rl_wiiu_options *options,
                        int argc, char *const *argv)
{
    static const rl_setting_def defs[] = {
        {.key = "wiiu.content_dir", .type = RL_SETTING_STRING, .label = "Wii U content directory",
         .audience = RL_AUDIENCE_DEBUG},
        {.key = "wiiu.title_id", .type = RL_SETTING_INT, .label = "Wii U title ID",
         .min_int = 0, .max_int = INT64_MAX, .env = "RELIFT_WIIU_TITLE_ID", .audience = RL_AUDIENCE_DEBUG},
        {.key = "wiiu.account_id", .type = RL_SETTING_INT, .label = "Wii U save account ID",
         .min_int = 0, .max_int = UINT32_MAX, .env = "RELIFT_WIIU_ACCOUNT_ID", .audience = RL_AUDIENCE_DEBUG},
        {.key = "wiiu.no_audio", .type = RL_SETTING_BOOL, .label = "Disable Wii U audio output",
         .env = "RELIFT_WIIU_NO_AUDIO", .audience = RL_AUDIENCE_DEBUG},
        {.key = "wiiu.audio_gamepad", .type = RL_SETTING_BOOL, .label = "Output GamePad audio instead of TV audio",
         .env = "RELIFT_WIIU_AUDIO_GAMEPAD", .audience = RL_AUDIENCE_DEBUG},
    };
    if (rl_settings_declare(defs, sizeof defs / sizeof defs[0]) < 0 ||
        rl_settings_declare(&g_separate_windows, 1) < 0)
        return 1;
    if (!rl_settings_app())
        rl_settings_set_app("relift");

    uint64_t title = options && options->title_id ? options->title_id
                                                : (uint64_t)rl_settings_read_cli_int("wiiu.title_id", argc, argv);
    if (title) {
        char game[sizeof "wiiu-0000000000000000"];
        snprintf(game, sizeof game, "wiiu-%016" PRIx64, title);
        rl_settings_set_game(game);
    }
    rl_settings_args(argc, argv);
    const char *content = rl_setting_str("wiiu.content_dir");
    if (options && options->content_dir)
        content = options->content_dir;
    else if (!*content)
        content = getenv("RELIFT_WIIU_CONTENT");
    char *content_dir = content && *content ? strdup(content) : NULL;
    if (content && *content && !content_dir)
        return 1;
    const rl_wiiu_options resolved = {
        .content_dir = content_dir,
        .title_id = title,
        .account_id = options && options->account_id ? options->account_id : (uint32_t)rl_setting_int("wiiu.account_id"),
        .no_audio = options ? options->no_audio : rl_setting_bool("wiiu.no_audio"),
        .audio_gamepad = options ? options->audio_gamepad : rl_setting_bool("wiiu.audio_gamepad"),
    };
    wiiu_run run = {unit, bytes, len, &resolved};
    __atomic_store_n(&quit, false, __ATOMIC_RELEASE);
    rl_ports_bind_defaults();
    rl_window_set_events(on_window, NULL);
    int result = rl_window_main(run_window, &run);
    rl_window_set_events(NULL, NULL);
    free(content_dir);
    return result;
}

int rl_wiiu_main_with_args(const rl_unit *unit, const uint8_t *bytes, size_t len, int argc, char *const *argv)
{
    return launch_image(unit, bytes, len, NULL, argc, argv);
}

int rl_wiiu_main_with_options(const rl_unit *unit, const uint8_t *bytes, size_t len, const rl_wiiu_options *options)
{
    return launch_image(unit, bytes, len, options, 0, NULL);
}

int rl_wiiu_main(const rl_unit *unit, const uint8_t *bytes, size_t len)
{
    return rl_wiiu_main_with_args(unit, bytes, len, 0, NULL);
}
