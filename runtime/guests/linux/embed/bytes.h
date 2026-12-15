/* Never pass guest pointers through to host libc unchecked. */
static int sysv_range(rl_ctx *c, uint64_t addr, uint64_t n, int write)
{
    return !n || embed_access(c, addr, n, write, 1);
}

static void sysv_memmove(rl_ctx *c, uint8_t *mem)
{
    uint64_t dst = c->r[7], src = c->r[6], n = c->r[2];
    if (n && sysv_range(c, dst, n, 1) && sysv_range(c, src, n, 0))
        memmove(mem + dst, mem + src, n);
    c->r[0] = dst;
}

static void sysv_memset(rl_ctx *c, uint8_t *mem)
{
    uint64_t dst = c->r[7], n = c->r[2];
    if (n && sysv_range(c, dst, n, 1))
        memset(mem + dst, (uint8_t)c->r[6], n);
    c->r[0] = dst;
}

static void sysv_memchr(rl_ctx *c, uint8_t *mem)
{
    uint64_t src = c->r[7], n = c->r[2];
    uint8_t *p = n && sysv_range(c, src, n, 0) ? memchr(mem + src, (uint8_t)c->r[6], n) : NULL;
    c->r[0] = p ? (uint64_t)(p - mem) : 0;
}

static void sysv_memcmp(rl_ctx *c, uint8_t *mem)
{
    uint64_t a = c->r[7], b = c->r[6], n = c->r[2];
    if (sysv_range(c, a, n, 0) && sysv_range(c, b, n, 0))
        c->r[0] = n ? (uint32_t)memcmp(mem + a, mem + b, n) : 0;
}

static void sysv_strlen(rl_ctx *c, uint8_t *mem)
{
    uint64_t p = c->r[7], n = 0;
    while (embed_access(c, p + n, 1, 0, 1) && mem[p + n])
        ++n;
    c->r[0] = n;
}

static void sysv_strncmp(rl_ctx *c, uint8_t *mem)
{
    uint64_t a = c->r[7], b = c->r[6];
    for (uint64_t n = 0; n < c->r[2]; ++n) {
        if (!embed_access(c, a + n, 1, 0, 1) || !embed_access(c, b + n, 1, 0, 1))
            return;
        int diff = mem[a + n] - mem[b + n];
        if (diff || !mem[a + n]) {
            c->r[0] = (uint32_t)diff;
            return;
        }
    }
    c->r[0] = 0;
}

static void sysv_strcmp(rl_ctx *c, uint8_t *mem)
{
    c->r[2] = UINT64_MAX;
    sysv_strncmp(c, mem);
}
