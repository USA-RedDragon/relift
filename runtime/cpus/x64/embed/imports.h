/* Imports are guest PCs, not pointers into an ELF loader or host ICD. */
typedef struct {
    EMBED_FRAME frame;
    rl_ctx *ctx;
} embed_frame;

static void *map_arg(EMBED_FRAME *f, uint64_t addr, size_t n, int write)
{
    rl_ctx *c = ((embed_frame *)f)->ctx;
#ifdef EMBED_VULKAN
    embed_image *im = c->thread->image;
    if (contains(im->heap_lo, im->heap_top, addr, n))
        return vk_host_ptr(im, addr, n);
#endif
    return embed_access(c, addr, n, write, 1) ? c->thread->image->mem + addr : NULL;
}

static uint64_t gate_address(EMBED_FRAME *f, const char *name)
{
    for (size_t i = 0; imports[i].name; ++i)
        if (!strcmp(imports[i].name, name))
            return GATE_BASE + 4 * i;
    return 0;
}

#ifdef EMBED_WIN64
enum { PEER_BASE = 0x7ff30000 };
static uint64_t declared_module(const char *name)
{
    size_t n = strlen(name);
    if (n <= 4 || strcmp(name + n - 4, ".dll"))
        return 0;
    for (size_t i = 0; imports[i].name; ++i)
        if (!imports[i].service && !strncmp(imports[i].name, name, n) && imports[i].name[n] == '!')
            return PEER_BASE + i;
    return 0;
}
static uint64_t declared_proc(uint64_t module, const char *name, size_t len)
{
    uint64_t id = module - PEER_BASE;
    if (id >= COUNT(imports) - 1 || imports[id].service)
        return 0;
    const char *first = imports[id].name;
    const char *sep = strchr(first, '!');
    if (!sep || sep - first < 5 || memcmp(sep - 4, ".dll", 4))
        return 0;
    if (!name)
        return 1;
    size_t n = (size_t)(sep - first) + 1;
    for (size_t i = id; imports[i].name; ++i) {
        const char *key = imports[i].name;
        if (!imports[i].service && !strncmp(key, first, n) && strlen(key + n) == len && !memcmp(key + n, name, len))
            return GATE_BASE + 4 * i;
    }
    return 0;
}
#endif

static uint64_t service_gate(const char *key)
{
    for (size_t i = 0; imports[i].name; ++i)
        if (imports[i].service && !strcmp(imports[i].name, key))
            return GATE_BASE + 4 * i;
    return 0;
}

#ifdef EMBED_SYSV
static const char *embed_gate_name(uint64_t pc)
{
    uint64_t offset = pc - GATE_BASE;
    return !(offset % 4) && offset / 4 < sizeof imports / sizeof imports[0] ? imports[offset / 4].name : NULL;
}
#endif

static uint64_t gate(rl_ctx *c, uint8_t *mem)
{
    embed_image *im = c->thread->image;
    unsigned i = (c->pc - GATE_BASE) / 4;
    const embed_import *imp = &imports[i];
    uint64_t sp = c->r[4];
#ifdef EMBED_VULKAN
    if (imp->vk >= 0)
        return vkg_thunks[imp->vk](c, mem);
#endif
    if (imp->service) {
#ifdef EMBED_SYSV
        if (!embed_access(c, sp, 8, 0, 8))
#else
        if (!embed_access(c, sp, 40, 0, 8))
#endif
            return RL_PENDING;
        imp->service(c, mem);
        if (c->pend.kind != RL_PEND_NONE)
            return RL_PENDING;
        c->r[4] += 8;
        return rl_ld64(mem, sp);
    }
#ifdef EMBED_SYSV
    if (!embed_access(c, sp, 8 + (imp->count > 6 ? (imp->count - 6) * 8 : 0), 0, 1))
        return RL_PENDING;
    embed_frame call = {.ctx = c, .frame = {.map = map_arg, .gate = gate_address}};
    call.frame.errno_addr = c->thread->tp + TLS_STRIDE - 4;
    unsigned regs[] = {7, 6, 2, 1, 8, 9};
    for (unsigned j = 0; j < imp->count; ++j)
        call.frame.args[j] = j >= 6 ? rl_ld64(mem, sp + 8 + 8 * (j - 6)) : c->r[regs[j]];
#else
    if (!embed_access(c, sp, 40 + (imp->count > 4 ? (imp->count - 4) * 8 : 0), 0, 1))
        return RL_PENDING;
    embed_frame call = {.ctx = c, .frame = {.map = map_arg, .gate = gate_address}};
    unsigned regs[] = {1, 2, 8, 9};
    for (unsigned j = 0; j < imp->count; ++j)
        call.frame.args[j] = j >= 4 ? rl_ld64(mem, sp + 8 + 8 * j) :
            (imp->fp & (1u << j)) ? (uint64_t)c->xmm[j] : c->r[regs[j]];
#endif
    uint64_t value = 0;
    embed_host guest = save_host();
#ifdef EMBED_VULKAN
    vk_publish(im->vk, mem);
#endif
    restore_host(&c->thread->caller);
    int rc = im->callbacks[i](im->user, imp->name, &call.frame, &value);
    restore_host(&guest);
    if (c->pend.kind != RL_PEND_NONE)
        return RL_PENDING;
    if (rc)
        return embed_fault(c, IMPORT);
    c->r[0] = value;
    c->r[4] += 8;
    return rl_ld64(mem, sp);
}
