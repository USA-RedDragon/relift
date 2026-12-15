/* The outer-call registry serializes an instance. A lock held by another
 * guest thread cannot make progress while this thread owns the instance. */
static int sysv_call(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t arg)
{
    uint64_t sp = ((c->r[4] - 512) & ~UINT64_C(15)) - 8;
    if (!embed_access(c, sp, 8, 1, 8))
        return MEMORY;
    rl_ctx nested = *c;
    nested.r[7] = arg;
    nested.r[4] = sp;
    rl_st64(mem, sp, COOKIE);
    int rc = execute(&nested, pc);
    c->r[0] = nested.r[0];
    if (rc) {
        c->pc = nested.pc;
        embed_fault(c, rc);
    }
    return rc;
}

static void sysv_qsort(rl_ctx *c, uint8_t *mem)
{
    uint64_t base = c->r[7], count = c->r[6], size = c->r[2], cmp = c->r[1];
    if (count < 2 || !size)
        return;
    if (count > SIZE_MAX / size) {
        embed_fault(c, MEMORY);
        return;
    }
    if (!embed_access(c, base, count * size, 1, 1))
        return;
    for (uint64_t i = 1; i < count; ++i) {
        for (uint64_t j = i; j; --j) {
            uint64_t right = base + j * size, left = right - size;
            c->r[6] = right;
            if (sysv_call(c, mem, cmp, left))
                return;
            if ((int32_t)c->r[0] <= 0)
                break;
            for (uint64_t k = 0; k < size; ++k) {
                uint8_t temp = mem[left + k];
                mem[left + k] = mem[right + k];
                mem[right + k] = temp;
            }
        }
    }
}

static void sysv_once(rl_ctx *c, uint8_t *mem)
{
    uint64_t p = c->r[7];
    if (!embed_access(c, p, 4, 1, 4))
        return;
    uint32_t state = rl_ld32(mem, p);
    if (!state) {
        rl_st32(mem, p, 1);
        int rc = sysv_call(c, mem, c->r[6], 0);
        rl_st32(mem, p, rc ? 0 : 2);
    } else if (state != 2) {
        embed_fault(c, BUSY);
        return;
    }
    c->r[0] = 0;
}

static void sysv_self(rl_ctx *c, uint8_t *mem) { c->r[0] = c->thread->tp; }
static void sysv_errno(rl_ctx *c, uint8_t *mem) { c->r[0] = c->thread->tp + TLS_STRIDE - 4; }

static void sysv_mutex(rl_ctx *c, uint8_t *mem, int take)
{
    uint64_t p = c->r[7];
    if (!embed_access(c, p, 40, 1, 8))
        return;
    uint32_t kind = rl_ld32(mem, p + 16), depth = rl_ld32(mem, p + 4);
    uint32_t id = 1 + (uint32_t)((c->thread->tp - c->thread->image->end) / TLS_STRIDE);
    if (kind > 1) {
        embed_fault(c, IMPORT);
        return;
    }
    if ((depth && rl_ld32(mem, p + 8) != id) || (take && depth && !kind) || (!take && !depth) ||
        (take && depth == UINT32_MAX)) {
        embed_fault(c, BUSY);
        return;
    }
    depth = take ? depth + 1 : depth - 1;
    rl_st32(mem, p, depth != 0);
    rl_st32(mem, p + 4, depth);
    rl_st32(mem, p + 8, depth ? id : 0);
    c->r[0] = 0;
}

static void sysv_lock(rl_ctx *c, uint8_t *mem) { sysv_mutex(c, mem, 1); }
static void sysv_unlock(rl_ctx *c, uint8_t *mem) { sysv_mutex(c, mem, 0); }

static int sysv_environment(embed_image *im, const char *const *env)
{
    for (; env && *env; ++env) {
        size_t size = strlen(*env) + 1;
        uint64_t addr = heap_alloc(im, size);
        if (!addr)
            return RESOURCE;
        struct sysv_var *v = malloc(sizeof *v);
        if (!v)
            return RESOURCE;
        memcpy(im->mem + addr, *env, size);
        *v = (struct sysv_var){addr, size, im->env};
        im->env = v;
    }
    return SUCCESS;
}

static void sysv_getenv(rl_ctx *c, uint8_t *mem)
{
    sysv_strlen(c, mem);
    uint64_t n = c->r[0], name = c->r[7];
    if (c->pend.kind != RL_PEND_NONE)
        return;
    c->r[0] = 0;
    for (struct sysv_var *v = c->thread->image->env; n && v; v = v->next) {
        if (v->size > n + 1 && mem[v->addr + n] == '=' && !memcmp(mem + v->addr, mem + name, n))
            c->r[0] = v->addr + n + 1;
    }
}
