/**
 * @file jvm.c
 * @brief The JVM CPU layer: the frame stacks, host calls into lifted methods, the conservative frame scan jobj's
 * collector uses, the body of a started Java thread, and the start and end of a program.
 *
 * Every Java thread has a frame stack of its own. The main thread's context is static; a started thread runs on the
 * context jobj gave it (the core thread's, allocated with this layer's descriptor) or, as a fiber of the deterministic
 * scheduler, on one in its body's host frame.
 */
#include "jvm.h"

#include "core.h"

#include <relift/finish.h>
#include <relift/settings.h>

#include <stddef.h>

#include <stdio.h>
#include <stdlib.h>

/** @brief Frames of the frame stack: the deepest call chain a thread may make. */
#define RL_JVM_FRAMES 4096u

static void scan_frames(rl_j_env *e, void (*mark)(rl_j_ref r))
{
    rl_ctx *c = e->cpu;
    if (!c)
        return;
    for (uint32_t *w = c->fp_lo; w < c->fp_hi && w < c->fp + rl_jvm_g.slots; w++)
        if (*w)
            mark(*w);
}

rl_jvm_state rl_jvm_g;

const char *const *rl_jvm_properties;

static const rl_guest_desc jvm_guest = {
    .name = "java",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = 1000000000,
};

static const rl_cpu_desc jvm_cpu = {
    .name = "jvm",
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = offsetof(rl_ctx, pend),
};

/** @brief Gives c a new frame stack of RL_JVM_FRAMES frames for e; false when the host has no memory for it. */
static bool stack_new(rl_ctx *c, rl_j_env *e)
{
    size_t words = (size_t)rl_jvm_g.slots * RL_JVM_FRAMES;
    uint32_t *stack = calloc(words, sizeof *stack);
    if (!stack)
        return false;
    c->fp_lo = stack;
    c->fp = stack;
    c->fp_hi = stack + words;
    c->env = e;
    return true;
}

void rl_jvm_thread_body(rl_j_env *e, rl_j_ref thread, uint32_t run_slot)
{
    rl_ctx local;
    memset(&local, 0, sizeof local);
    rl_ctx *c = e->cpu ? e->cpu : &local;
    if (!stack_new(c, e)) {
        rl_j_throw_new(e, rl_jvm_g.img->prog->lib->out_of_memory, NULL);
        return;
    }
    e->cpu = c;
    uint32_t a[1] = { thread };
    rl_fn f = (rl_fn)(uintptr_t)rl_j_vcall_target(e, thread, run_slot);
    if (f)
        rl_jvm_invoke(e, f, a, 1);
    uint32_t *stack = c->fp_lo;
    c->fp_lo = c->fp = c->fp_hi = NULL;
    if (c == &local)
        e->cpu = NULL;
    free(stack);
}

/**
 * @brief Takes the `--relift-set key=value` arguments out of argv and returns how many arguments are left: jobj.sched
 * and jobj.epoch_ms go into cfg (an explicit mode wins over the runtime setting), every other key into the game's
 * defaults.
 */
static int take_settings(int argc, char **argv, rl_j_config *cfg)
{
    int n = 1;
    for (int i = 1; i < argc; i++) {
        const char *v = NULL;
        if (!strcmp(argv[i], "--relift-set") && i + 1 < argc)
            v = argv[++i];
        else if (!strncmp(argv[i], "--relift-set=", 13))
            v = argv[i] + 13;
        if (!v) {
            argv[n++] = argv[i];
            continue;
        }
        const char *eq = strchr(v, '=');
        char key[128];
        size_t kn = eq ? (size_t)(eq - v) : 0;
        if (!eq || kn == 0 || kn >= sizeof key) {
            fprintf(stderr, "relift jvm: --relift-set expects key=value\n");
            continue;
        }
        memcpy(key, v, kn);
        key[kn] = 0;
        if (!strcmp(key, "jobj.sched")) {
            if (!strcmp(eq + 1, "deterministic"))
                cfg->sched = RL_J_SCHED_DETERMINISTIC;
            else if (!strcmp(eq + 1, "free"))
                cfg->sched = RL_J_SCHED_FREE;
            else
                fprintf(stderr, "relift jvm: jobj.sched is free or deterministic\n");
            continue;
        }
        if (!strcmp(key, "jobj.epoch_ms")) {
            char *end = NULL;
            long long ms = strtoll(eq + 1, &end, 10);
            if (end == eq + 1 || *end) {
                fprintf(stderr, "relift jvm: jobj.epoch_ms expects milliseconds\n");
                continue;
            }
            cfg->epoch_set = true;
            cfg->epoch_ms = (int64_t)ms;
            continue;
        }
        const char *pair[2] = { key, eq + 1 };
        rl_settings_game_defaults(pair, 1);
    }
    return n;
}

void rl_jvm_overflow(rl_j_env *e) { rl_j_throw_new(e, rl_jvm_g.img->prog->lib->stack_overflow, NULL); }

uint64_t rl_jvm_invoke(rl_j_env *e, rl_fn fn, const uint32_t *args, uint32_t n)
{
    rl_ctx *c = e->cpu;
    uint32_t *f = c->fp;
    uint32_t *nf = f + rl_jvm_g.slots;
    if (nf + rl_jvm_g.slots > c->fp_hi) {
        rl_jvm_overflow(e);
        return 0;
    }
    for (uint32_t i = 0; i < n; i++)
        nf[i] = args[i];
    c->fp = nf;
    fn(c, rl_j_heap_base());
    c->fp = f;
    return c->res;
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_stop("jvm", "computed transfer to %#llx outside its method", (unsigned long long)c->pc);
}

int rl_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)c;
    (void)mem;
    rl_stop("jvm", "undefined instruction %#x at %#llx", insn, (unsigned long long)pc);
}

int rl_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)c;
    (void)mem;
    rl_stop("jvm", "trap %#x", code);
}

static void uncaught(rl_j_env *e, rl_j_ref exc)
{
    char name[256];
    rl_j_ref msg = 0;
    const rl_j_class *cls = rl_j_class_of(exc);
    size_t n = strlen(cls->name);
    if (n >= sizeof name)
        n = sizeof name - 1;
    for (size_t i = 0; i < n; i++)
        name[i] = cls->name[i] == '/' ? '.' : cls->name[i];
    name[n] = 0;
    uint32_t off = rl_jvm_g.img->prog->lib->throwable_message;
    if (off)
        memcpy(&msg, rl_j_obj(exc) + off, sizeof msg);
    fflush(stdout);
    if (msg) {
        size_t len = rl_j_string_mutf8_into(msg, NULL, 0);
        char *buf = malloc(len + 1);
        if (buf) {
            rl_j_string_mutf8_into(msg, buf, len + 1);
            fprintf(stderr, "Exception in thread \"main\" %s: %s\n", name, buf);
            free(buf);
            return;
        }
    }
    (void)e;
    fprintf(stderr, "Exception in thread \"main\" %s\n", name);
}

int rl_jvm_main(const rl_jvm_image *img, uint64_t heap_limit, int argc, char **argv)
{
    rl_j_config cfg = {
        .heap_limit = heap_limit,
        .scanner = scan_frames,
    };
    rl_jvm_g.img = img;
    rl_jvm_g.slots = img->slots;
    argc = take_settings(argc, argv, &cfg);
    if (rl_core_init(&jvm_guest, &jvm_cpu) != 0)
        return 1;
    if (rl_j_init(img->prog, &cfg) != 0) {
        fprintf(stderr, "relift jvm: the heap of %llu bytes cannot be had\n", (unsigned long long)heap_limit);
        return 1;
    }
    rl_j_env *e = rl_j_main_env();
    static rl_ctx ctx;
    if (!stack_new(&ctx, e))
        return 1;
    uint32_t *stack = ctx.fp_lo;
    e->cpu = &ctx;
    for (uint32_t i = 0; i < img->static_string_count; i++) {
        rl_j_ref s = rl_j_string(e, img->static_strings[i][1]);
        memcpy(rl_jvm_statics + img->static_strings[i][0], &s, sizeof s);
    }
    int status = 0;
    const rl_j_class *sa = NULL;
    for (uint32_t i = 0; i < img->prog->class_count; i++)
        if (strcmp(img->prog->classes[i]->name, "[Ljava/lang/String;") == 0)
            sa = img->prog->classes[i];
    rl_j_ref args = sa ? rl_j_array_new(e, sa, argc > 1 ? argc - 1 : 0) : 0;
    stack[0] = args;
    for (int i = 1; i < argc && !e->exc; i++) {
        rl_j_ref s = rl_j_string_mutf8(e, argv[i], (uint32_t)strlen(argv[i]));
        if (s)
            rl_j_astore_ref(e, args, i - 1, s);
    }
    if (!e->exc && !rl_j_class_ready(img->main_class))
        rl_j_class_init(e, img->main_class);
    if (!e->exc) {
        uint32_t a[1] = {args};
        rl_jvm_invoke(e, img->main, a, 1);
    }
    if (e->exc) {
        uncaught(e, rl_j_exception_take(e));
        status = 1;
    }
    while (rl_j_thread_count() > 1) {
        rl_j_thread_sleep(e, 1, 0);
        e->exc = 0;
    }
    fflush(stdout);
    fflush(stderr);
    free(stack);
    return status;
}
