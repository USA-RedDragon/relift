/* Linux wchar_t is a signed 32-bit code unit, even on hosts with 16-bit wchar_t. */
static uint64_t sysv_length(rl_ctx *c, uint8_t *mem, uint64_t p, unsigned step, uint64_t max)
{
    uint64_t n = 0;
    for (; n < max; ++n, p += step) {
        if (!embed_access(c, p, step, 0, 1) || !(step == 1 ? mem[p] : rl_ld32(mem, p)))
            break;
    }
    return n;
}

static void sysv_dup(rl_ctx *c, uint8_t *mem, unsigned step)
{
    uint64_t src = c->r[7], bytes = (sysv_length(c, mem, src, step, UINT64_MAX) + 1) * step;
    if (c->pend.kind != RL_PEND_NONE)
        return;
    c->r[0] = heap_alloc(c->thread->image, bytes);
    if (c->r[0])
        memcpy(mem + c->r[0], mem + src, bytes);
}

static void sysv_strdup(rl_ctx *c, uint8_t *mem) { sysv_dup(c, mem, 1); }
static void sysv_wcsdup(rl_ctx *c, uint8_t *mem) { sysv_dup(c, mem, 4); }

static void sysv_append(rl_ctx *c, uint8_t *mem, int append, unsigned step, uint64_t max, uint64_t room)
{
    uint64_t dst = c->r[7], src = c->r[6];
    uint64_t off = append ? sysv_length(c, mem, dst, step, UINT64_MAX) * step : 0;
    uint64_t bytes = sysv_length(c, mem, src, step, max) * step;
    if (c->pend.kind != RL_PEND_NONE)
        return;
    if (off + bytes + step > room) {
        embed_fault(c, IMPORT);
        return;
    }
    if (!sysv_range(c, dst + off, bytes + step, 1))
        return;
    if (bytes)
        memmove(mem + dst + off, mem + src, bytes);
    memset(mem + dst + off + bytes, 0, step);
    c->r[0] = dst;
}

static void sysv_wcsncat(rl_ctx *c, uint8_t *mem) { sysv_append(c, mem, 1, 4, c->r[2], UINT64_MAX); }
static void sysv_strcat(rl_ctx *c, uint8_t *mem) { sysv_append(c, mem, 1, 1, UINT64_MAX, UINT64_MAX); }
static void sysv_strcpy(rl_ctx *c, uint8_t *mem) { sysv_append(c, mem, 0, 1, UINT64_MAX, UINT64_MAX); }

/* The fortified forms a distribution compiler (Ubuntu, Debian) emits when it
 * knows the destination size: glibc aborts when the destination is too small,
 * so a guest that would overflow faults instead of writing. */
static void sysv_strcpy_chk(rl_ctx *c, uint8_t *mem) { sysv_append(c, mem, 0, 1, UINT64_MAX, c->r[2]); }
static void sysv_strcat_chk(rl_ctx *c, uint8_t *mem) { sysv_append(c, mem, 1, 1, UINT64_MAX, c->r[2]); }

static void sysv_strncpy(rl_ctx *c, uint8_t *mem)
{
    uint64_t dst = c->r[7], src = c->r[6], n = c->r[2];
    if (!sysv_range(c, dst, n, 1))
        return;
    uint64_t len = sysv_length(c, mem, src, 1, n);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    if (len)
        memmove(mem + dst, mem + src, len);
    if (len < n)
        memset(mem + dst + len, 0, n - len);
    c->r[0] = dst;
}

static void sysv_strncpy_chk(rl_ctx *c, uint8_t *mem)
{
    if (c->r[1] < c->r[2])
        embed_fault(c, IMPORT);
    else
        sysv_strncpy(c, mem);
}

static void sysv_wcompare(rl_ctx *c, uint8_t *mem, int string)
{
    uint64_t a = c->r[7], b = c->r[6];
    c->r[0] = 0;
    for (uint64_t n = 0; string || n < c->r[2]; ++n, a += 4, b += 4) {
        if (!embed_access(c, a, 4, 0, 1) || !embed_access(c, b, 4, 0, 1))
            return;
        int32_t x = rl_ld32(mem, a), y = rl_ld32(mem, b);
        if (x != y || (string && !x)) {
            c->r[0] = (uint32_t)((x > y) - (x < y));
            return;
        }
    }
}

static void sysv_wmemcmp(rl_ctx *c, uint8_t *mem) { sysv_wcompare(c, mem, 0); }
static void sysv_wcscmp(rl_ctx *c, uint8_t *mem) { sysv_wcompare(c, mem, 1); }

static void sysv_wmemset(rl_ctx *c, uint8_t *mem)
{
    uint64_t dst = c->r[7], n = c->r[2];
    if (!sysv_wide_range(c, dst, n, 1))
        return;
    for (uint64_t i = 0; i < n; ++i)
        rl_st32(mem, dst + 4 * i, c->r[6]);
    c->r[0] = dst;
}

static void sysv_parse_integer(rl_ctx *c, uint8_t *mem, int negative)
{
    uint64_t input = c->r[7], at = c->r[6];
    int base = (int)c->r[2];
    sysv_length(c, mem, input, 1, UINT64_MAX);
    if (c->pend.kind != RL_PEND_NONE || (at && !embed_access(c, at, 8, 1, 1)))
        return;
    char *first = (char *)mem + input, *end = first;
    int saved = errno;
    errno = 0;
    c->r[0] = negative ? (uint64_t)strtoll(first, &end, base) : strtoull(first, &end, base);
    if (errno)
        rl_st32(mem, c->thread->tp + TLS_STRIDE - 4, errno == ERANGE ? 34 : 22);
    errno = saved;
    if (at)
        rl_st64(mem, at, input + (uint64_t)(end - first));
}

static void sysv_strtol(rl_ctx *c, uint8_t *mem) { sysv_parse_integer(c, mem, 1); }
static void sysv_strtoul(rl_ctx *c, uint8_t *mem) { sysv_parse_integer(c, mem, 0); }
static void sysv_strtoull(rl_ctx *c, uint8_t *mem) { sysv_parse_integer(c, mem, 0); }

static void sysv_search(rl_ctx *c, uint8_t *mem, unsigned kind)
{
    uint64_t a = c->r[7], b = c->r[6];
    sysv_length(c, mem, a, 1, UINT64_MAX);
    if (kind == 2)
        sysv_length(c, mem, b, 1, UINT64_MAX);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    char *s = (char *)mem + a;
    char *p = kind == 2 ? strstr(s, (char *)mem + b) : kind ? strrchr(s, (uint8_t)b) : strchr(s, (uint8_t)b);
    c->r[0] = p ? a + (uint64_t)(p - s) : 0;
}

static void sysv_strchr(rl_ctx *c, uint8_t *mem) { sysv_search(c, mem, 0); }
static void sysv_strrchr(rl_ctx *c, uint8_t *mem) { sysv_search(c, mem, 1); }
static void sysv_strstr(rl_ctx *c, uint8_t *mem) { sysv_search(c, mem, 2); }