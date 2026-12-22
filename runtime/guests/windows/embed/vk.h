/**
 * @file vk.h
 * @brief Vulkan for an embedded Windows DLL. Generated Win64 thunks forward
 * to the host application's loader. Guest lookups return guest thunk addresses
 * at VK_BASE + 4 * command. Mapped memory is shadowed in checked guest memory
 * on demand; dirty bytes publish before control crosses to the host.
 */
#define EMBED_VULKAN 1
#include <stdio.h>
#include "vkg.h"

enum { VK_BASE = 0x8000, VK_BOUND = 1024, VK_MAPS = 256, VK_ALIGN = 64 };
_Static_assert(VK_BASE + 4 * VKG_COUNT <= SPACE, "thunk addresses below the image");

typedef struct vkf_fns {
    void (*f[VKG_COUNT])(void);
} vkf_fns;

enum { VK_CHUNK = 256 };
typedef struct {
    uint64_t memory, block, g, size;
    uint8_t *host, *seen;
    uint32_t *next, head;
} vk_shadow;

typedef struct embed_vk {
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkGetDeviceProcAddr gdpa;
    vkf_fns global;
    uint64_t instance, device, device_token;
    struct { uint64_t handle; uint32_t kind; vkf_fns *fns; } bound[VK_BOUND];
    unsigned count;
    struct { uint64_t memory, size; } allocs[VK_MAPS];
    vk_shadow maps[VK_MAPS];
    int touched;
    unsigned nallocs, nmaps, mapping;
    uintptr_t report_token;
    uint64_t report_pc, report_user;
    VkInstance report_instance;
    VkDebugReportCallbackEXT report;
    VkFence fences[64];
    unsigned nfences;
    pthread_mutex_t lock;
} embed_vk;

struct vkf_call {
    rl_ctx *c;
    uint8_t *mem;
    embed_vk *vk;
    const vkf_fns *fns;
    void **blocks;
    size_t nblocks;
    uint64_t chain[256];
    unsigned depth;
};

static void vk_publish(embed_vk *vk, uint8_t *mem);

static void vkf_begin(vkf_call *k, rl_ctx *c, uint8_t *mem)
{
    *k = (vkf_call){.c = c, .mem = mem, .vk = c->thread->image->vk};
    k->fns = &k->vk->global;
    vk_publish(k->vk, mem);
}

static int vkf_failed(const vkf_call *k) { return k->c->pend.kind != RL_PEND_NONE; }

static uint64_t vkf_end(vkf_call *k)
{
    for (size_t i = 0; i < k->nblocks; ++i)
        free(k->blocks[i]);
    free(k->blocks);
    rl_ctx *c = k->c;
    if (vkf_failed(k) || !embed_access(c, c->r[4], 8, 0, 8))
        return RL_PENDING;
    uint64_t ret = rl_ld64(k->mem, c->r[4]);
    c->r[4] += 8;
    return ret;
}

static void *vkf_alloc(vkf_call *k, size_t n)
{
    void **grown = realloc(k->blocks, (k->nblocks + 1) * sizeof *grown);
    void *p = grown ? calloc(1, n ? n : 1) : NULL;
    if (grown)
        k->blocks = grown;
    if (!p) {
        embed_fault(k->c, RESOURCE);
        static uint8_t sink[256];
        return n <= sizeof sink ? memset(sink, 0, sizeof sink) : NULL;
    }
    k->blocks[k->nblocks++] = p;
    return p;
}

static void *vkf_in(vkf_call *k, uint64_t g, size_t n)
{
    return embed_access(k->c, g, n, 0, 1) ? k->mem + g : vkf_alloc(k, n);
}
static void *vkf_out(vkf_call *k, uint64_t g, size_t n)
{
    return embed_access(k->c, g, n, 1, 1) ? k->mem + g : vkf_alloc(k, n);
}
static void *vkf_ptr(vkf_call *k, uint64_t g) { return g && embed_access(k->c, g, 1, 0, 1) ? k->mem + g : NULL; }
static uint32_t vkf_g32(vkf_call *k, uint64_t g) { return embed_access(k->c, g, 4, 0, 1) ? rl_ld32(k->mem, g) : 0; }
static uint64_t vkf_g64(vkf_call *k, uint64_t g) { return embed_access(k->c, g, 8, 0, 1) ? rl_ld64(k->mem, g) : 0; }
static void vkf_s64(vkf_call *k, uint64_t g, uint64_t v)
{
    if (embed_access(k->c, g, 8, 1, 1))
        rl_st64(k->mem, g, v);
}

static uint64_t vkf_arg(vkf_call *k, unsigned i)
{
    static const unsigned regs[] = {1, 2, 8, 9};
    return i < 4 ? k->c->r[regs[i]] : vkf_g64(k, k->c->r[4] + 8 + 8 * i);
}
static float vkf_farg(vkf_call *k, unsigned i)
{
    uint32_t u = i < 4 ? (uint32_t)k->c->xmm[i] : (uint32_t)vkf_arg(k, i);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static uint64_t vk_host_handle(const embed_vk *vk, uint32_t kind, uint64_t g)
{
    return kind == VKG_KIND_VkDevice && g && g == vk->device_token ? vk->device : g;
}

/* The function table of a bound handle (its instance's or device's), NULL
 * when the handle is not bound. */
static vkf_fns *vk_find(embed_vk *vk, uint32_t kind, uint64_t g)
{
    g = vk_host_handle(vk, kind, g);
    pthread_mutex_lock(&vk->lock);
    unsigned i = 0;
    while (i < vk->count && !(vk->bound[i].handle == g && vk->bound[i].kind == kind))
        ++i;
    vkf_fns *fns = g && i < vk->count ? vk->bound[i].fns : NULL;
    pthread_mutex_unlock(&vk->lock);
    return fns;
}

static void vk_load(vkf_fns *fns, PFN_vkVoidFunction (*get)(void *, const char *), void *object, unsigned level);

/* Binds a handle with its table: an instance or device gets its own,
 * loaded through the host loader; its children share their parent's. A
 * handle the driver hands out again is rebound to its new owner. */
static int vk_add(embed_vk *vk, uint32_t kind, uint64_t handle, vkf_fns *parent)
{
    vkf_fns *fns = parent;
    int owner = kind == VKG_KIND_VkInstance || kind == VKG_KIND_VkDevice;
    if (owner) {
        fns = calloc(1, sizeof *fns);
        if (!fns)
            return RESOURCE;
        if (kind == VKG_KIND_VkInstance)
            for (unsigned level = 1; level <= 2; ++level)
                vk_load(fns, (PFN_vkVoidFunction (*)(void *, const char *))vk->gipa, (void *)(uintptr_t)handle, level);
        else
            vk_load(fns, (PFN_vkVoidFunction (*)(void *, const char *))vk->gdpa, (void *)(uintptr_t)handle, 2);
    } else if (!fns)
        return ARGUMENT;
    pthread_mutex_lock(&vk->lock);
    unsigned i = 0;
    while (i < vk->count && !(vk->bound[i].handle == handle && vk->bound[i].kind == kind))
        ++i;
    int rc = i < VK_BOUND ? SUCCESS : RESOURCE;
    if (!rc) {
        vkf_fns *old = i < vk->count ? vk->bound[i].fns : NULL;
        vk->bound[i].handle = handle;
        vk->bound[i].kind = kind;
        vk->bound[i].fns = fns;
        vk->count += i == vk->count;
        if (owner)
            free(old);
    } else if (owner)
        free(fns);
    pthread_mutex_unlock(&vk->lock);
    return rc;
}

static void *vkf_unwrap(vkf_call *k, uint32_t kind, uint64_t g)
{
    if (!g)
        return NULL;
    if (!vk_find(k->vk, kind, g))
        embed_fault(k->c, ARGUMENT);
    return (void *)(uintptr_t)vk_host_handle(k->vk, kind, g);
}

static void *vkf_first(vkf_call *k, uint32_t kind, uint64_t g)
{
    vkf_fns *fns = vk_find(k->vk, kind, g);
    if (!fns)
        return NULL;
    k->fns = fns;
    return (void *)(uintptr_t)vk_host_handle(k->vk, kind, g);
}

static void **vkf_unwrap_n(vkf_call *k, uint32_t kind, uint64_t g, uint64_t n)
{
    if (!g)
        return NULL;
    void **h = n <= SPACE ? vkf_alloc(k, n * sizeof *h) : NULL;
    if (!h) {
        embed_fault(k->c, ARGUMENT);
        return NULL;
    }
    for (uint64_t i = 0; i < n; ++i)
        h[i] = vkf_unwrap(k, kind, vkf_g64(k, g + 8 * i));
    return h;
}

static uint64_t vkf_wrap(vkf_call *k, uint32_t kind, void *host)
{
    if (host && vk_add(k->vk, kind, (uint64_t)(uintptr_t)host, (vkf_fns *)k->fns))
        embed_fault(k->c, RESOURCE);
    return (uint64_t)(uintptr_t)host;
}

static size_t vk_strlen(vkf_call *k, uint64_t g, size_t max)
{
    size_t n = 0;
    while (n < max && embed_access(k->c, g + n, 1, 0, 1) && k->mem[g + n])
        ++n;
    if (n == max)
        embed_fault(k->c, ARGUMENT);
    return n;
}

static const char *const *vkf_strv(vkf_call *k, uint64_t g, uint64_t n)
{
    if (!g)
        return NULL;
    const char **h = n <= 4096 ? vkf_alloc(k, n * sizeof *h) : NULL;
    if (!h) {
        embed_fault(k->c, ARGUMENT);
        return NULL;
    }
    for (uint64_t i = 0; i < n && !vkf_failed(k); ++i) {
        uint64_t s = vkf_g64(k, g + 8 * i);
        vk_strlen(k, s, 4096);
        h[i] = (const char *)k->mem + s;
    }
    return h;
}

static void vkf_unknown_stype(vkf_call *k, uint32_t stype)
{
    (void)stype;
    embed_fault(k->c, ARGUMENT);
}

static int vkf_chain_enter(vkf_call *k, uint64_t g)
{
    if (vkf_failed(k) || !embed_access(k->c, g, 16, 0, 1))
        return 0;
    unsigned i = 0;
    while (i < k->depth && k->chain[i] != g)
        ++i;
    if (i != k->depth || i == sizeof k->chain / sizeof k->chain[0]) {
        embed_fault(k->c, ARGUMENT);
        return 0;
    }
    k->chain[k->depth++] = g;
    return 1;
}

static void vkf_chain_leave(vkf_call *k) { --k->depth; }
static uint64_t vkf_bad_handle(vkf_call *k, int cmd, uint64_t g)
{
    embed_fault(k->c, ARGUMENT);
    return vkf_end(k);
}
static uint64_t vkf_no_fn(vkf_call *k, int cmd)
{
    embed_fault(k->c, IMPORT);
    return vkf_end(k);
}
/* RELIFT_EMBED_VK_TRACE=1 names every command the driver fails, on stderr. */
static VkResult vkf_result(vkf_call *k, int cmd, VkResult r)
{
    static int trace = -1;
    if (trace < 0) {
        const char *e = getenv("RELIFT_EMBED_VK_TRACE");
        trace = e && *e && *e != '0';
    }
    if (trace && r < 0)
        fprintf(stderr, "relift embed vk: %s = %d\n", vkg_cmds[cmd].name, (int)r);
    return r;
}
static void vkf_global(vkf_call *k) { k->fns = &k->vk->global; }

static int vk_command(vkf_call *k, uint64_t name)
{
    size_t n = vk_strlen(k, name, 256);
    if (vkf_failed(k))
        return -1;
    for (uint32_t i = 0; i < vkg_name_count; ++i)
        if (strlen(vkg_names[i].name) == n && !memcmp(vkg_names[i].name, k->mem + name, n))
            return vkg_cmds[vkg_names[i].cmd].guest && vkg_thunks[vkg_names[i].cmd] ? vkg_names[i].cmd : -1;
    return -1;
}

static uint64_t vk_lookup(rl_ctx *c, uint8_t *mem, int device)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    uint64_t h = vkf_arg(&k, 0);
    uint64_t found = 0;
    const vkf_fns *own = !h && !device ? &k.vk->global
                         : vk_find(k.vk, device ? VKG_KIND_VkDevice : VKG_KIND_VkInstance, h);
    if (own) {
        int cmd = vk_command(&k, vkf_arg(&k, 1));
        if (cmd >= 0) {
            unsigned level = vkg_cmds[cmd].level;
            const vkf_fns *fns = own;
            if ((device ? level == 2 : level <= 1 + !!h) && fns->f[cmd])
                found = VK_BASE + 4 * (uint64_t)cmd;
        }
    } else
        embed_fault(c, ARGUMENT);
    c->r[0] = found;
    return vkf_end(&k);
}

/* GetProcAddress on the loader module: every command with a thunk. */
static uint64_t vk_module_proc(rl_ctx *c, uint8_t *mem, uint64_t name)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    int cmd = vk_command(&k, name);
    free(k.blocks);
    return cmd >= 0 ? VK_BASE + 4 * (uint64_t)cmd : 0;
}

uint64_t vkh_vkGetDeviceProcAddr(rl_ctx *restrict c, uint8_t *mem) { return vk_lookup(c, mem, 1); }
uint64_t vkh_vkGetInstanceProcAddr(rl_ctx *restrict c, uint8_t *mem) { return vk_lookup(c, mem, 0); }
static void vk_touch(embed_vk *vk, uint8_t *mem, uint64_t addr, size_t size)
{
    for (unsigned i = 0; i < vk->nmaps; ++i) {
        vk_shadow *m = &vk->maps[i];
        if (addr >= m->g + m->size || addr + size <= m->g)
            continue;
        uint64_t end = addr + size - m->g;
        uint32_t j = addr > m->g ? (addr - m->g) / VK_CHUNK : 0;
        for (uint64_t at = (uint64_t)j * VK_CHUNK; at < end && at < m->size; ++j, at += VK_CHUNK) {
            if (m->next[j])
                continue;
            size_t n = m->size - at < VK_CHUNK ? m->size - at : VK_CHUNK;
            memcpy(mem + m->g + at, m->host + at, n);
            memcpy(m->seen + at, mem + m->g + at, n);
            m->next[j] = m->head;
            m->head = j + 1;
            vk->touched = 1;
        }
    }
}

static void vk_publish(embed_vk *vk, uint8_t *mem)
{
    if (!vk->touched)
        return;
    for (unsigned i = 0; i < vk->nmaps; ++i) {
        vk_shadow *m = &vk->maps[i];
        while (m->head != UINT32_MAX) {
            uint32_t j = m->head - 1;
            m->head = m->next[j];
            m->next[j] = 0;
            uint64_t at = (uint64_t)j * VK_CHUNK;
            size_t n = m->size - at < VK_CHUNK ? m->size - at : VK_CHUNK;
            uint8_t *g = mem + m->g + at;
            if (memcmp(g, m->seen + at, n))
                for (size_t b = 0; b < n; ++b)
                    if (g[b] != m->seen[at + b])
                        m->host[at + b] = g[b];
        }
    }
    vk->touched = 0;
}

static void *vk_host_ptr(embed_image *im, uint64_t addr, size_t size)
{
    embed_vk *vk = im->vk;
    vk_publish(vk, im->mem);
    for (unsigned i = 0; i < vk->nmaps; ++i) {
        vk_shadow *m = &vk->maps[i];
        if (contains(m->g, m->g + m->size, addr, size))
            return m->host + (addr - m->g);
        if (addr < m->g + m->size && addr + size > m->g)
            return NULL;
    }
    return im->mem + addr;
}

static void vk_bounds(embed_image *im)
{
    im->mapped_lo = UINT64_MAX;
    im->mapped_hi = 0;
    for (unsigned i = 0; i < im->vk->nmaps; ++i) {
        vk_shadow *m = &im->vk->maps[i];
        if (m->g < im->mapped_lo)
            im->mapped_lo = m->g;
        if (m->g + m->size > im->mapped_hi)
            im->mapped_hi = m->g + m->size;
    }
}

static uint64_t vk_unmap(embed_image *im, uint64_t memory)
{
    embed_vk *vk = im->vk;
    for (unsigned i = 0; i < vk->nmaps; ++i)
        if (vk->maps[i].memory == memory) {
            uint64_t block = vk->maps[i].block;
            free(vk->maps[i].seen);
            free(vk->maps[i].next);
            vk->maps[i] = vk->maps[--vk->nmaps];
            vk_bounds(im);
            return block;
        }
    return 0;
}

uint64_t vkh_vkAllocateMemory(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    VkDevice d = vkf_first(&k, VKG_KIND_VkDevice, vkf_arg(&k, 0));
    if (!d)
        return vkf_bad_handle(&k, VKG_vkAllocateMemory, vkf_arg(&k, 0));
    const VkMemoryAllocateInfo *info = vkg_ain_VkMemoryAllocateInfo(&k, vkf_arg(&k, 1), 1);
    uint64_t out = vkf_arg(&k, 3);
    vkf_out(&k, out, 8);
    PFN_vkAllocateMemory fn = (PFN_vkAllocateMemory)k.fns->f[VKG_vkAllocateMemory];
    if (vkf_failed(&k) || !info)
        return vkf_end(&k);
    if (!fn)
        return vkf_no_fn(&k, VKG_vkAllocateMemory);
    VkDeviceMemory h = 0;
    VkResult r = fn(d, info, NULL, &h);
    if (r >= 0) {
        embed_vk *vk = k.vk;
        pthread_mutex_lock(&vk->lock);
        unsigned i = 0;
        while (i < vk->nallocs && vk->allocs[i].memory)
            ++i;
        if (i < VK_MAPS) {
            vk->allocs[i].memory = (uint64_t)h;
            vk->allocs[i].size = info->allocationSize;
            vk->nallocs += i == vk->nallocs;
        }
        pthread_mutex_unlock(&vk->lock);
        vkf_s64(&k, out, (uint64_t)h);
    }
    c->r[0] = (uint32_t)r;
    return vkf_end(&k);
}

uint64_t vkh_vkMapMemory(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    VkDevice d = vkf_first(&k, VKG_KIND_VkDevice, vkf_arg(&k, 0));
    if (!d)
        return vkf_bad_handle(&k, VKG_vkMapMemory, vkf_arg(&k, 0));
    uint64_t memory = vkf_arg(&k, 1), offset = vkf_arg(&k, 2), size = vkf_arg(&k, 3), out = vkf_arg(&k, 5);
    uint32_t flags = (uint32_t)vkf_arg(&k, 4);
    vkf_out(&k, out, 8);
    PFN_vkMapMemory fn = (PFN_vkMapMemory)k.fns->f[VKG_vkMapMemory];
    if (vkf_failed(&k))
        return vkf_end(&k);
    if (!fn)
        return vkf_no_fn(&k, VKG_vkMapMemory);
    embed_vk *vk = k.vk;
    VkResult r = VK_ERROR_MEMORY_MAP_FAILED;
    uint64_t total = 0;
    for (unsigned i = 0; i < vk->nallocs; ++i)
        if (vk->allocs[i].memory == memory)
            total = vk->allocs[i].size;
    if (size == VK_WHOLE_SIZE && offset < total)
        size = total - offset;
    uint8_t *seen = size && size <= EMBED_HEAP / 4 && vk->nmaps + vk->mapping < VK_MAPS ? malloc(size) : NULL;
    uint32_t *next = seen ? calloc((size + VK_CHUNK - 1) / VK_CHUNK, sizeof *next) : NULL;
    uint64_t block = next ? heap_alloc(c->thread->image, size + VK_ALIGN) : 0;
    void *host = NULL;
    if (block) {
        ++vk->mapping;
        r = fn(d, (VkDeviceMemory)memory, offset, size, flags, &host);
        --vk->mapping;
    }
    if (r >= 0) {
        uint64_t g = (block + VK_ALIGN - 1) & ~(uint64_t)(VK_ALIGN - 1);
        vk->maps[vk->nmaps++] = (vk_shadow){memory, block, g, size, host, seen, next, UINT32_MAX};
        vk_bounds(c->thread->image);
        vkf_s64(&k, out, g);
    } else {
        free(next);
        free(seen);
        if (block) {
            heap_free(c, block);
        }
        vkf_s64(&k, out, 0);
    }
    c->r[0] = (uint32_t)r;
    return vkf_end(&k);
}

static void vk_release(vkf_call *k, int cmd, int free_memory)
{
    rl_ctx *c = k->c;
    VkDevice d = vkf_first(k, VKG_KIND_VkDevice, vkf_arg(k, 0));
    uint64_t memory = vkf_arg(k, 1);
    if (!d) {
        embed_fault(c, ARGUMENT);
        return;
    }
    embed_vk *vk = k->vk;
    uint64_t block = vk_unmap(c->thread->image, memory);
    if (free_memory)
        for (unsigned i = 0; i < vk->nallocs; ++i)
            if (vk->allocs[i].memory == memory)
                vk->allocs[i].memory = 0;
    if (block)
        heap_free(c, block);
    if (free_memory) {
        PFN_vkFreeMemory fn = (PFN_vkFreeMemory)k->fns->f[cmd];
        if (fn)
            fn(d, (VkDeviceMemory)memory, NULL);
    } else if (block) {
        PFN_vkUnmapMemory fn = (PFN_vkUnmapMemory)k->fns->f[cmd];
        if (fn)
            fn(d, (VkDeviceMemory)memory);
    }
}

uint64_t vkh_vkUnmapMemory(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    vk_release(&k, VKG_vkUnmapMemory, 0);
    return vkf_end(&k);
}

uint64_t vkh_vkFreeMemory(rl_ctx *restrict c, uint8_t *mem)
{
    vkf_call k;
    vkf_begin(&k, c, mem);
    vk_release(&k, VKG_vkFreeMemory, 1);
    return vkf_end(&k);
}

/* NVX uses the 64-bit CUDA packed launch ABI. Raw guest pointer arrays
 * have no per-argument extents, so only a sized argument buffer is safe. */
void vkh_in_VkCuLaunchInfoNVX(vkf_call *k, VkCuLaunchInfoNVX *h, uint64_t g)
{
    memcpy(h, vkf_in(k, g, sizeof *h), sizeof *h);
    if (h->sType != VK_STRUCTURE_TYPE_CU_LAUNCH_INFO_NVX || h->pNext || h->paramCount || h->extraCount > 1) {
        embed_fault(k->c, ARGUMENT);
        return;
    }
    h->pParams = NULL;
    uint64_t base = (uintptr_t)h->pExtras;
    h->pExtras = NULL;
    if (!h->extraCount)
        return;
    uint64_t tags[5];
    memcpy(tags, vkf_in(k, base, sizeof tags), sizeof tags);
    if (tags[0] != 1 || tags[2] != 2 || tags[4]) {
        embed_fault(k->c, ARGUMENT);
        return;
    }
    size_t bytes = vkf_g64(k, tags[3]);
    if (vkf_failed(k) || (bytes && !embed_access(k->c, tags[1], bytes, 0, 1)))
        return;
    const void **extra = vkf_alloc(k, sizeof tags);
    size_t *size = vkf_alloc(k, sizeof *size);
    if (vkf_failed(k))
        return;
    *size = bytes;
    extra[0] = (void *)1;
    extra[1] = bytes ? k->mem + tags[1] : NULL;
    extra[2] = (void *)2;
    extra[3] = size;
    extra[4] = NULL;
    h->pExtras = extra;
}

void vkh_in_VkCuModuleCreateInfoNVX(vkf_call *k, VkCuModuleCreateInfoNVX *h, uint64_t g)
{
    memcpy(h, vkf_in(k, g, sizeof *h), sizeof *h);
    uint64_t data = (uintptr_t)h->pData;
    if (!h->dataSize || h->sType != VK_STRUCTURE_TYPE_CU_MODULE_CREATE_INFO_NVX) {
        embed_fault(k->c, ARGUMENT);
        return;
    }
    h->pNext = vkg_chain_in(k, (uintptr_t)h->pNext);
    if (!vkf_failed(k) && embed_access(k->c, data, h->dataSize, 0, 1))
        h->pData = k->mem + data;
}

void vkh_in_VkCuFunctionCreateInfoNVX(vkf_call *k, VkCuFunctionCreateInfoNVX *h, uint64_t g)
{
    memcpy(h, vkf_in(k, g, sizeof *h), sizeof *h);
    uint64_t name = (uintptr_t)h->pName;
    if (h->pNext || h->sType != VK_STRUCTURE_TYPE_CU_FUNCTION_CREATE_INFO_NVX || !vk_strlen(k, name, 4096)) {
        embed_fault(k->c, ARGUMENT);
        return;
    }
    if (!vkf_failed(k))
        h->pName = (const char *)k->mem + name;
}

/* These structures are input-only. Never copy host pointers out through a chain. */
void vkh_out_VkCuLaunchInfoNVX(vkf_call *k, uint64_t g, const VkCuLaunchInfoNVX *h) { embed_fault(k->c, ARGUMENT); }
void vkh_out_VkCuModuleCreateInfoNVX(vkf_call *k, uint64_t g, const VkCuModuleCreateInfoNVX *h) { embed_fault(k->c, ARGUMENT); }
void vkh_out_VkCuFunctionCreateInfoNVX(vkf_call *k, uint64_t g, const VkCuFunctionCreateInfoNVX *h) { embed_fault(k->c, ARGUMENT); }

#include "vkg_convert.c"
#include "vkg_thunks.c"

static void vk_load(vkf_fns *fns, PFN_vkVoidFunction (*get)(void *, const char *), void *object, unsigned level)
{
    for (uint32_t i = 0; i < vkg_name_count; ++i) {
        unsigned cmd = vkg_names[i].cmd;
        if (vkg_cmds[cmd].level == level && !fns->f[cmd])
            fns->f[cmd] = get(object, vkg_names[i].name);
    }
}

static int vk_open(embed_image *im, void (*gipa)(void), void (*gdpa)(void))
{
    embed_vk *vk = calloc(1, sizeof *vk);
    if (!vk)
        return RESOURCE;
    vk->gipa = (PFN_vkGetInstanceProcAddr)gipa;
    vk->gdpa = (PFN_vkGetDeviceProcAddr)gdpa;
    pthread_mutex_init(&vk->lock, NULL);
    vk_load(&vk->global, (PFN_vkVoidFunction (*)(void *, const char *))vk->gipa, NULL, 0);
    im->vk = vk;
    im->touch_heap = vk_touch;
    for (unsigned i = 0; i < VKG_COUNT; ++i)
        if (vkg_thunks[i])
            im->table[VK_BASE + 4 * i] = vkg_thunks[i];
    return SUCCESS;
}

static void vk_close(embed_image *im)
{
    embed_vk *vk = im->vk;
    if (vk) {
        for (unsigned i = 0; i < vk->nmaps; ++i) {
            free(vk->maps[i].seen);
            free(vk->maps[i].next);
        }
        for (unsigned i = 0; i < vk->count; ++i)
            if (vk->bound[i].kind == VKG_KIND_VkInstance || vk->bound[i].kind == VKG_KIND_VkDevice)
                free(vk->bound[i].fns);
        pthread_mutex_destroy(&vk->lock);
        free(vk);
    }
}

/* Under registry, with no active call. */
static int vk_busy(const embed_image *im)
{
    return im->vk->report_token || im->vk->nfences;
}

/* Called with a live activation, never with the registry mutex held. */
static int vk_retire(embed_image *im, uint64_t fence)
{
    embed_vk *vk = im->vk;
    unsigned i = 0;
    while (i < vk->nfences && (uint64_t)vk->fences[i] != fence)
        ++i;
    if (i == vk->nfences)
        return ARGUMENT;
    vkf_fns *device = vk_find(vk, VKG_KIND_VkDevice, vk->device);
    PFN_vkGetFenceStatus get = (PFN_vkGetFenceStatus)device->f[VKG_vkGetFenceStatus];
    VkResult status = get((VkDevice)(uintptr_t)vk->device, vk->fences[i]);
    if (status == VK_SUCCESS || status == VK_ERROR_DEVICE_LOST) {
        --vk->nfences;
        vk->fences[i] = vk->fences[vk->nfences];
    }
    if (status == VK_NOT_READY)
        return BUSY;
    return status == VK_SUCCESS ? SUCCESS : GUEST;
}

/* VkObjectType: instance 1, physical device 2, device 3, queue 4, command
 * buffer 6, fence 7. One host instance and device; children follow them. */
static int vk_bind(embed_image *im, uint32_t type, uint64_t handle)
{
    static const uint32_t kinds[] = {0, VKG_KIND_VkInstance, VKG_KIND_VkPhysicalDevice, VKG_KIND_VkDevice,
                                     VKG_KIND_VkQueue, 0, VKG_KIND_VkCommandBuffer};
    embed_vk *vk = im->vk;
    if (type == VK_OBJECT_TYPE_FENCE && handle) {
        for (unsigned i = 0; i < vk->nfences; ++i)
            if ((uint64_t)vk->fences[i] == handle)
                return BUSY;
        if (vk->nfences == COUNT(vk->fences))
            return BUSY;
        vkf_fns *device = vk_find(vk, VKG_KIND_VkDevice, vk->device);
        if (!device || !device->f[VKG_vkGetFenceStatus])
            return IMPORT;
        vk->fences[vk->nfences++] = (VkFence)handle;
        return SUCCESS;
    }
    uint32_t kind = type < COUNT(kinds) ? kinds[type] : 0;
    if (!kind || !handle)
        return ARGUMENT;
    if (kind == VKG_KIND_VkInstance) {
        if (vk->instance && vk->instance != handle)
            return BUSY;
        vk->instance = handle;
    } else if (kind == VKG_KIND_VkDevice) {
        if (vk->device && vk->device != handle)
            return BUSY;
        vk->device = handle;
    }
    if (vk_find(vk, kind, handle))
        return SUCCESS;
    vkf_fns *parent = kind == VKG_KIND_VkPhysicalDevice ? vk_find(vk, VKG_KIND_VkInstance, vk->instance)
                      : kind == VKG_KIND_VkQueue || kind == VKG_KIND_VkCommandBuffer
                          ? vk_find(vk, VKG_KIND_VkDevice, vk->device)
                          : NULL;
    return vk_add(vk, kind, handle, parent);
}
