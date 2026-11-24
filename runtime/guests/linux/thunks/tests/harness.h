/**
 * @file harness.h
 * @brief A stand-in for the x86 CPU layer and the guest memory of the i386
 * Linux guest, for testing generated thunks on the host: a guest window,
 * a bump allocator in it, the tg_i386_* register functions over a small
 * register file, and cdecl calls framed on a guest stack.
 */
#include "../tg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/** @brief The registers a thunk touches. */
struct rl_ctx {
    uint32_t esp, eax, edx;
    uint8_t st0[10];
    int x87_depth;
};

/** @brief Guest window size; guest address 0 stays unused (NULL). */
#define WINDOW (64u << 20)
/** @brief Top of the guest stack. */
#define STACK_TOP (WINDOW - 4096)
/** @brief The return address calls use; a thunk must return to it. */
#define RET_SENTINEL 0x0badc0deu

static uint8_t *mem;
static uint32_t brk_next = 0x10000;
static struct rl_ctx ctx;

uint32_t tg_i386_esp(rl_ctx *c) { return c->esp; }
void tg_i386_set_eax(rl_ctx *c, uint32_t v) { c->eax = v; }
void tg_i386_set_edx(rl_ctx *c, uint32_t v) { c->edx = v; }

void tg_i386_push_x87(rl_ctx *c, const uint8_t v[10])
{
    memcpy(c->st0, v, 10);
    c->x87_depth++;
}

uint64_t tg_i386_return(rl_ctx *c, uint8_t *m, uint32_t pop)
{
    uint32_t ret;
    memcpy(&ret, m + c->esp, 4);
    c->esp += 4 + pop;
    return ret;
}

uint32_t tg_guest_alloc(size_t n)
{
    uint32_t a = (brk_next + 15) & ~15u;
    if ((uint64_t)a + n > STACK_TOP - (1u << 20)) {
        fprintf(stderr, "harness: guest window full\n");
        exit(2);
    }
    brk_next = a + (uint32_t)n;
    memset(mem + a, 0, n);
    return a;
}

void tg_guest_free(uint32_t g, size_t n)
{
    memset(mem + g, 0xa5, n);
}

typedef uint32_t gaddr;

static gaddr galloc(size_t n)
{
    return tg_guest_alloc(n);
}

static uint8_t *gp(gaddr a)
{
    return mem + a;
}

/** @brief Maps the guest window. */
static void harness_init(void)
{
    mem = mmap(NULL, WINDOW, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        perror("mmap");
        exit(2);
    }
}

/** @brief Runs the thunk of name in lib with n i386 cdecl argument slots; returns eax. */
static uint32_t harness_call(const tg_lib *lib, const char *name, const uint32_t *args, unsigned n)
{
    rl_fn fn = NULL;
    for (uint32_t i = 0; i < lib->count; i++)
        if (strcmp(lib->fns[i].name, name) == 0)
            fn = lib->fns[i].thunk;
    if (!fn) {
        fprintf(stderr, "harness: no thunk %s\n", name);
        exit(2);
    }
    uint32_t esp = ((STACK_TOP - 4 * n) & ~15u) - 4;
    uint32_t ret = RET_SENTINEL;
    memcpy(mem + esp, &ret, 4);
    if (n)
        memcpy(mem + esp + 4, args, 4 * n);
    ctx.esp = esp;
    ctx.eax = 0xcccccccc;
    uint64_t back = fn(&ctx, mem);
    if (back != RET_SENTINEL || ctx.esp != esp + 4) {
        fprintf(stderr, "harness: %s returned to %llx with esp %x (want %x)\n", name,
                (unsigned long long)back, ctx.esp, esp + 4);
        exit(2);
    }
    return ctx.eax;
}
