#include "core/embed/heap.h"
#include "bytes.h"

static void sysv_malloc(rl_ctx *c, uint8_t *mem)
{
    c->r[0] = heap_alloc(c->thread->image, c->r[7]);
}

static void sysv_free(rl_ctx *c, uint8_t *mem)
{
    heap_free(c, c->r[7]);
}

static void sysv_realloc(rl_ctx *c, uint8_t *mem)
{
    uint64_t p = c->r[7], n = c->r[6];
    unsigned b;
    if (!p) {
        c->r[0] = heap_alloc(c->thread->image, n);
        return;
    }
    if (!heap_block(c, p, &b))
        return;
    if (!n) {
        heap_free(c, p);
        c->r[0] = 0;
        return;
    }
    uint64_t capacity = (UINT64_C(1) << b) - 16;
    if (n <= capacity) {
        c->r[0] = p;
        return;
    }
    c->r[0] = heap_alloc(c->thread->image, n);
    if (c->r[0]) {
        memcpy(mem + c->r[0], mem + p, capacity);
        heap_free(c, p);
    }
}

/* Finalizers belong to this guest image, never the host's exit list. */
struct sysv_exit {
    uint64_t pc, arg, dso;
    struct sysv_exit *next;
};

static struct sysv_exit sysv_pop(struct sysv_exit **slot)
{
    struct sysv_exit *node = *slot, entry = *node;
    *slot = entry.next;
    free(node);
    return entry;
}

static void sysv_atexit(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    struct sysv_exit *node = malloc(sizeof(*node));
    if (!node) {
        embed_fault(c, RESOURCE);
        return;
    }
    *node = (struct sysv_exit){c->r[7], c->r[6], c->r[2], im->exits};
    im->exits = node;
    c->r[0] = 0;
}

static void sysv_finalize(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    for (;;) {
        struct sysv_exit **slot = &im->exits;
        while (*slot && c->r[7] && (*slot)->dso != c->r[7])
            slot = &(*slot)->next;
        if (!*slot)
            return;
        struct sysv_exit e = sysv_pop(slot);
        rl_ctx nested = *c;
        nested.r[7] = e.arg;
        nested.r[4] -= 16;
        if (!embed_access(c, nested.r[4], 8, 1, 8))
            return;
        rl_st64(mem, nested.r[4], COOKIE);
        int rc = execute(&nested, e.pc);
        if (rc) {
            c->pc = nested.pc;
            embed_fault(c, rc);
            return;
        }
    }
}