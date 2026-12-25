/**
 * @file jvm.c
 * @brief The JVM CPU layer: the frame stack, host calls into lifted methods, the conservative frame scan jobj's
 * collector uses, and the start of a program.
 */
#include "jvm.h"

#include <relift/finish.h>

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
    if (rl_j_init(img->prog, &cfg) != 0) {
        fprintf(stderr, "relift jvm: the heap of %llu bytes cannot be had\n", (unsigned long long)heap_limit);
        return 1;
    }
    rl_j_env *e = rl_j_main_env();
    size_t words = (size_t)img->slots * RL_JVM_FRAMES;
    uint32_t *stack = calloc(words, sizeof *stack);
    static rl_ctx ctx;
    if (!stack)
        return 1;
    ctx.fp_lo = stack;
    ctx.fp = stack;
    ctx.fp_hi = stack + words;
    ctx.env = e;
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
    fflush(stdout);
    fflush(stderr);
    free(stack);
    return status;
}
