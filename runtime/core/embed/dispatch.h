uint64_t embed_fault(rl_ctx *c, int status)
{
    c->pend.kind = RL_PEND_EXIT_THREAD;
    c->pend.code = status;
    return RL_PENDING;
}

/* No external scheduler owns a synchronous call. */
RL_COLD_CALL void rl_preempt(rl_ctx *c) { c->time.budget = INT64_MAX; }

int embed_access(rl_ctx *c, uint64_t a, size_t size, int write, size_t align)
{
    struct rl_thread *t = c->thread;
    if (!(a & (align - 1))) {
#ifdef EMBED_SYSV
        uint64_t tls_end = t->tp + TLS_STRIDE_FOR(t->tls_size);
        if (contains(tls_end - 4, tls_end, a, size))
            return 1;
#endif
        if (contains(t->stack, t->stack + STACK, a, size) || contains(t->scratch, t->scratch + t->length, a, size) ||
            contains(t->tp, t->tp + t->tls_size, a, size))
            return 1;
        embed_image *im = t->image;
        if (contains(im->heap_lo, im->heap_top, a, size)) {
#ifdef EMBED_WIN64
            if (a < im->mapped_hi && a + size > im->mapped_lo)
                im->touch_heap(im->vk, im->mem, a, size);
#endif
            return 1;
        }
        for (size_t i = 0; i < t->image->count; ++i) {
            const embed_segment *s = &t->image->regions[i];
            if ((!write || s->writable) && contains(s->lo, s->hi, a, size))
                return 1;
        }
    }
    embed_fault(c, MEMORY);
    return 0;
}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem) { return embed_fault(c, GUEST); }
uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    return c->pc == COOKIE ? COOKIE : embed_fault(c, GUEST);
}
static int execute(rl_ctx *ctx, uint64_t pc)
{
    rl_ctx *c = ctx;
    while (pc != COOKIE) {
        c->pc = pc;
        pc = rl_lookup(c, pc)(c, c->thread->image->mem);
        if (c->pend.kind == RL_PEND_REDIRECT) {
            pc = c->pend.pc;
            c->pend.kind = RL_PEND_NONE;
        } else if (c->pend.kind == RL_PEND_RETURN) {
            break;
        } else if (c->pend.kind != RL_PEND_NONE || pc == RL_PENDING) {
            return c->pend.kind == RL_PEND_EXIT_THREAD ? (int)c->pend.code : GUEST;
        }
    }
    return SUCCESS;
}