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

/* __memcpy_chk, __memmove_chk and __memset_chk(dst, src|byte, len, dstlen). */
static void sysv_memmove_chk(rl_ctx *c, uint8_t *mem)
{
    if (c->r[1] < c->r[2])
        embed_fault(c, IMPORT);
    else
        sysv_memmove(c, mem);
}

static void sysv_memset_chk(rl_ctx *c, uint8_t *mem)
{
    if (c->r[1] < c->r[2])
        embed_fault(c, IMPORT);
    else
        sysv_memset(c, mem);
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

static int sysv_wide_range(rl_ctx *c, uint64_t addr, uint64_t n, int write)
{
    if (n > SIZE_MAX / 4) {
        embed_fault(c, MEMORY);
        return 0;
    }
    return sysv_range(c, addr, n * 4, write);
}

static void sysv_wcslen(rl_ctx *c, uint8_t *mem)
{
    uint64_t p = c->r[7], n = 0;
    while (embed_access(c, p + 4 * n, 4, 0, 1) && rl_ld32(mem, p + 4 * n))
        ++n;
    c->r[0] = n;
}

static void sysv_wcsncpy(rl_ctx *c, uint8_t *mem)
{
    uint64_t dst = c->r[7], src = c->r[6], n = c->r[2];
    if (!sysv_wide_range(c, dst, n, 1))
        return;
    for (uint64_t i = 0; i < n; ++i) {
        if (!embed_access(c, src + 4 * i, 4, 0, 1))
            return;
        uint32_t w = rl_ld32(mem, src + 4 * i);
        if (!w) {
            memset(mem + dst + 4 * i, 0, 4 * (n - i));
            break;
        }
        rl_st32(mem, dst + 4 * i, w);
    }
    c->r[0] = dst;
}

static void sysv_wmemmove(rl_ctx *c, uint8_t *mem)
{
    uint64_t dst = c->r[7], src = c->r[6], n = c->r[2];
    if (n && sysv_wide_range(c, dst, n, 1) && sysv_wide_range(c, src, n, 0))
        memmove(mem + dst, mem + src, n * 4);
    c->r[0] = dst;
}

static void sysv_wmemchr(rl_ctx *c, uint8_t *mem)
{
    uint64_t p = c->r[7], n = c->r[2];
    c->r[0] = 0;
    for (uint64_t i = 0; i < n; ++i, p += 4) {
        if (!embed_access(c, p, 4, 0, 1))
            return;
        if (rl_ld32(mem, p) == (uint32_t)c->r[6]) {
            c->r[0] = p;
            return;
        }
    }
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