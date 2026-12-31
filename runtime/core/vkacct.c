/**
 * @file vkacct.c
 * @brief Vulkan object accounting by call site and the steady-state churn alarm (vkacct.h).
 */
#include "vkacct.h"

#if !defined(RL_NO_DEBUG_STUB)

#include "core.h"
#include "hostlib.h"
#include "number.h"
#include "vkgfx.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#if defined(__linux__) || defined(__ANDROID__)
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#define VKACCT_ELF 1
#endif

#define SITES 1024u
#define MAX_DEVICES 8u
#define DEFAULT_WINDOW 300u
/** @brief A site whose create and destroy calls take this many ns per present in a window is an alarm line. */
#define ALARM_NS_PER_PRESENT 100000.0

static const char *const kind_name[RL_VKACCT_KIND_N] = { "device memory", "image",       "buffer",
                                                         "image view",    "sampler",     "descriptor pool",
                                                         "descriptor set", "pipeline",   "command pool" };
static const char *const kind_call[RL_VKACCT_KIND_N] = {
    "vkAllocateMemory",       "vkCreateImage",          "vkCreateBuffer",
    "vkCreateImageView",      "vkCreateSampler",        "vkCreateDescriptorPool",
    "vkAllocateDescriptorSets", "vkCreate*Pipelines",   "vkCreateCommandPool"
};

/** @brief Kinds the alarm watches: steady state should never make these. */
static bool heavy(int k)
{
    return k == RL_VKACCT_MEMORY || k == RL_VKACCT_IMAGE || k == RL_VKACCT_BUFFER || k == RL_VKACCT_PIPELINE;
}

typedef struct site {
    uint64_t device;
    uintptr_t at;
    int kind;
    uint64_t made, gone, bytes, steady_made;
    /** @brief Window: made, destroyed, bytes made, presents with a make, ns in the real calls. */
    uint64_t w_made, w_gone, w_bytes, w_presents, w_ns;
    uint64_t last_present;
    bool alarmed, named;
    char name[160];
} site;

typedef struct live {
    uint64_t handle;
    uint64_t device; /* Non-dispatchable handles can repeat across devices. */
    uint32_t site; /* index + 1; 0 empty, UINT32_MAX tombstone */
    uint8_t kind;
} live;

/** @brief Wrapped commands. */
enum {
    C_ALLOC, C_FREE, C_CIMAGE, C_DIMAGE, C_CBUF, C_DBUF, C_CVIEW, C_DVIEW, C_CSAMP, C_DSAMP, C_CDPOOL, C_DDPOOL,
    C_ADSET, C_FDSET, C_CGPIPE, C_CCPIPE, C_DPIPE, C_CCPOOL, C_DCPOOL, C_N
};
static const char *const cmd_name[C_N] = {
    "vkAllocateMemory",   "vkFreeMemory",          "vkCreateImage",        "vkDestroyImage",
    "vkCreateBuffer",     "vkDestroyBuffer",       "vkCreateImageView",    "vkDestroyImageView",
    "vkCreateSampler",    "vkDestroySampler",      "vkCreateDescriptorPool", "vkDestroyDescriptorPool",
    "vkAllocateDescriptorSets", "vkFreeDescriptorSets", "vkCreateGraphicsPipelines", "vkCreateComputePipelines",
    "vkDestroyPipeline",  "vkCreateCommandPool",   "vkDestroyCommandPool"
};

typedef rlvk_proc void_fn;

static struct {
    pthread_mutex_t mu;
    int on; /* 0 unread, 1 on, -1 off */
    bool verbose;
    uint32_t window;
    rlvk_gipa_fn real_gipa;
    _Atomic(rlvk_gipa_fn) real_gdpa;
    _Atomic(void_fn) fallback[C_N];
    _Atomic uint64_t dev[MAX_DEVICES];
    _Atomic(void_fn) dev_fn[MAX_DEVICES][C_N];
    site sites[SITES];
    uint32_t nsites;
    live *live;
    uint32_t cap, used; /* used counts tombstones too */
    _Atomic uint64_t presents;
    uint64_t window_start;
    _Atomic uint64_t cost_ns, calls;
    uint64_t w_cost_ns, w_calls;
    double clock_ns; /* one clock read, measured */
    uintptr_t base;
} A = { .mu = PTHREAD_MUTEX_INITIALIZER };

#if defined(RL_VKACCT_TESTING)
static uint64_t (*test_clock)(void);
void rl_vkacct_test_clock(uint64_t (*clock)(void)) { test_clock = clock; }
static uint64_t acct_clock(void) { return test_clock ? test_clock() : rl_clock_ns(); }
#else
#define acct_clock rl_clock_ns
#endif

static uint32_t env_u32(const char *name, uint32_t def)
{
    const char *e = getenv(name);
    if (!e)
        return def;
    uint64_t value;
    char error[160];
    if (!rl_number_u64(name, e, 10, 1, UINT32_MAX, &value, error, sizeof error)) {
        fprintf(stderr, "relift: %s\n", error);
        exit(2);
    }
    return (uint32_t)value;
}

static void read_env(void)
{
    const char *e = getenv("RELIFT_VK_CHURN");
    A.on = e && !strcmp(e, "0") ? -1 : 1;
    const char *v = getenv("RELIFT_VK_ACCT");
    A.verbose = v && *v && strcmp(v, "0");
    if (!A.window)
        A.window = env_u32("RELIFT_VK_CHURN_WINDOW", DEFAULT_WINDOW);
    uint64_t t0 = acct_clock(), t1 = t0;
    for (int i = 0; i < 256; i++)
        t1 = acct_clock();
    A.clock_ns = (double)(t1 - t0) / 256.0;
#if defined(_WIN32)
    HMODULE m;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(void *)&read_env, &m))
        A.base = (uintptr_t)m;
#else
    Dl_info di;
    if (dladdr((void *)&read_env, &di))
        A.base = (uintptr_t)di.dli_fbase;
#endif
}

bool rl_vkacct_on(void)
{
    if (!A.on) {
        pthread_mutex_lock(&A.mu);
        if (!A.on)
            read_env();
        pthread_mutex_unlock(&A.mu);
    }
    return A.on > 0;
}

/* ---- per-device real functions ---- */

static void remember(uint64_t dev, int c, void_fn f)
{
    for (uint32_t i = 0; i < MAX_DEVICES; i++) {
        uint64_t d = atomic_load_explicit(&A.dev[i], memory_order_acquire);
        if (d == dev || d == 0) {
            if (d == 0) {
                uint64_t z = 0;
                if (!atomic_compare_exchange_strong(&A.dev[i], &z, dev) && z != dev)
                    continue;
            }
            atomic_store_explicit(&A.dev_fn[i][c], f, memory_order_release);
            return;
        }
    }
    atomic_store_explicit(&A.fallback[c], f, memory_order_release);
}

static void_fn real_of(uint64_t dev, int c)
{
    for (uint32_t i = 0; i < MAX_DEVICES; i++) {
        uint64_t d = atomic_load_explicit(&A.dev[i], memory_order_acquire);
        if (!d)
            break;
        if (d == dev) {
            void_fn f = atomic_load_explicit(&A.dev_fn[i][c], memory_order_acquire);
            if (f)
                return f;
            break;
        }
    }
    return atomic_load_explicit(&A.fallback[c], memory_order_acquire);
}

/* ---- sites and live handles (under A.mu) ---- */

static uint32_t site_of(uint64_t device, int kind, uintptr_t at)
{
    for (uint32_t i = 0; i < A.nsites; i++)
        if (A.sites[i].device == device && A.sites[i].at == at && A.sites[i].kind == kind)
            return i;
    if (A.nsites == SITES)
        return SITES - 1; /* the last site takes the overflow */
    site *s = &A.sites[A.nsites];
    memset(s, 0, sizeof *s);
    s->device = device;
    s->at = at;
    s->kind = kind;
    s->last_present = UINT64_MAX;
    return A.nsites++;
}

static uint64_t hash64(uint64_t h)
{
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return h;
}

static void live_grow(void)
{
    uint32_t cap = A.cap ? A.cap * 2 : 4096;
    live *n = calloc(cap, sizeof *n);
    if (!n)
        return;
    for (uint32_t i = 0; i < A.cap; i++) {
        live *e = &A.live[i];
        if (!e->site || e->site == UINT32_MAX)
            continue;
        uint32_t j = (uint32_t)hash64(e->handle) & (cap - 1);
        while (n[j].site)
            j = (j + 1) & (cap - 1);
        n[j] = *e;
    }
    uint32_t used = 0;
    for (uint32_t i = 0; i < cap; i++)
        used += n[i].site != 0;
    free(A.live);
    A.live = n;
    A.cap = cap;
    A.used = used;
}

static void live_add(uint64_t device, int kind, uint64_t handle, uint32_t s)
{
    if ((A.used + 1) * 2 > A.cap)
        live_grow();
    if (!A.cap)
        return;
    uint32_t j = (uint32_t)hash64(handle) & (A.cap - 1);
    while (A.live[j].site && A.live[j].site != UINT32_MAX)
        j = (j + 1) & (A.cap - 1);
    if (!A.live[j].site)
        A.used++;
    A.live[j] = (live){ handle, device, s + 1, (uint8_t)kind };
}

/** @brief Removes a handle; returns its site index + 1, 0 when unknown. */
static uint32_t live_take(uint64_t device, int kind, uint64_t handle)
{
    if (!A.cap)
        return 0;
    uint32_t j = (uint32_t)hash64(handle) & (A.cap - 1);
    for (uint32_t n = 0; n < A.cap && A.live[j].site; n++, j = (j + 1) & (A.cap - 1))
        if (A.live[j].site != UINT32_MAX && A.live[j].handle == handle && A.live[j].device == device &&
            A.live[j].kind == kind) {
            uint32_t s = A.live[j].site;
            A.live[j].site = UINT32_MAX;
            return s;
        }
    return 0;
}

static void note_made(uint64_t device, int kind, uintptr_t at, const uint64_t *handles, uint32_t n, uint64_t bytes,
                      uint64_t ns)
{
    uint64_t p = atomic_load_explicit(&A.presents, memory_order_relaxed);
    pthread_mutex_lock(&A.mu);
    uint32_t i = site_of(device, kind, at);
    site *s = &A.sites[i];
    uint32_t got = 0;
    for (uint32_t k = 0; k < n; k++)
        if (handles[k]) {
            got++;
            if (kind != RL_VKACCT_DESCRIPTOR_SET)
                live_add(device, kind, handles[k], i);
        }
    s->made += got;
    s->bytes += bytes;
    s->w_made += got;
    s->w_bytes += bytes;
    s->w_ns += ns;
    if (p >= A.window) /* after the first window */
        s->steady_made += got;
    if (got && s->last_present != p) {
        s->last_present = p;
        s->w_presents++;
    }
    pthread_mutex_unlock(&A.mu);
}

static void note_gone(uint64_t device, int kind, uint64_t handle, uint64_t ns)
{
    if (!handle)
        return;
    pthread_mutex_lock(&A.mu);
    uint32_t i = live_take(device, kind, handle);
    if (i) {
        site *s = &A.sites[i - 1];
        s->gone++;
        s->w_gone++;
        s->w_ns += ns;
    }
    pthread_mutex_unlock(&A.mu);
}

static void cost(uint64_t t1)
{
    uint64_t t2 = acct_clock();
    atomic_fetch_add_explicit(&A.cost_ns, (t2 - t1) + (uint64_t)(3.0 * A.clock_ns), memory_order_relaxed);
    atomic_fetch_add_explicit(&A.calls, 1, memory_order_relaxed);
}

/* ---- wrappers ---- */

static _Thread_local uintptr_t from_at;

void rl_vkacct_from(uintptr_t at) { from_at = at; }

/** @brief The call site: the one a wrapper above named (rl_vkacct_from), else the caller's return address. */
static inline uintptr_t take_at(uintptr_t ra)
{
    uintptr_t at = from_at;
    from_at = 0;
    return at ? at : ra;
}
#define RA() take_at((uintptr_t)__builtin_return_address(0))

typedef rlvk_result(RLVK_CALL *create_fn)(rlvk_handle, const void *, const void *, rlvk_handle *);
typedef void(RLVK_CALL *destroy_fn)(rlvk_handle, rlvk_handle, const void *);

static rlvk_result create_common(int c, int kind, uintptr_t at, rlvk_handle d, const void *ci, const void *cb,
                                 rlvk_handle *out, uint64_t bytes)
{
    create_fn f = (create_fn)real_of(d, c);
    uint64_t t0 = acct_clock();
    rlvk_result r = f(d, ci, cb, out);
    uint64_t t1 = acct_clock();
    if (r == RLVK_SUCCESS && out)
        note_made(d, kind, at, out, 1, bytes, t1 - t0);
    cost(t1);
    return r;
}

static void destroy_common(int c, int kind, rlvk_handle d, rlvk_handle h, const void *cb)
{
    destroy_fn f = (destroy_fn)real_of(d, c);
    uint64_t t0 = acct_clock();
    f(d, h, cb);
    uint64_t t1 = acct_clock();
    note_gone(d, kind, h, t1 - t0);
    cost(t1);
}

static rlvk_result RLVK_CALL w_alloc(rlvk_handle d, const rlvk_memory_allocate_info *ai, const void *cb, rlvk_handle *m)
{
    return create_common(C_ALLOC, RL_VKACCT_MEMORY, RA(), d, ai, cb, m, ai ? ai->allocationSize : 0);
}
static void RLVK_CALL w_free(rlvk_handle d, rlvk_handle m, const void *cb) { destroy_common(C_FREE, RL_VKACCT_MEMORY, d, m, cb); }

static rlvk_result RLVK_CALL w_cimage(rlvk_handle d, const rlvk_image_create_info *ci, const void *cb, rlvk_handle *o)
{
    uint64_t texels = ci ? (uint64_t)ci->extent.width * ci->extent.height * ci->extent.depth * ci->arrayLayers : 0;
    return create_common(C_CIMAGE, RL_VKACCT_IMAGE, RA(), d, ci, cb, o, texels);
}
static void RLVK_CALL w_dimage(rlvk_handle d, rlvk_handle h, const void *cb) { destroy_common(C_DIMAGE, RL_VKACCT_IMAGE, d, h, cb); }

static rlvk_result RLVK_CALL w_cbuf(rlvk_handle d, const rlvk_buffer_create_info *ci, const void *cb, rlvk_handle *o)
{
    return create_common(C_CBUF, RL_VKACCT_BUFFER, RA(), d, ci, cb, o, ci ? ci->size : 0);
}
static void RLVK_CALL w_dbuf(rlvk_handle d, rlvk_handle h, const void *cb) { destroy_common(C_DBUF, RL_VKACCT_BUFFER, d, h, cb); }

static rlvk_result RLVK_CALL w_cview(rlvk_handle d, const rlvk_image_view_create_info *ci,
                                     const void *cb, rlvk_handle *o)
{
    return create_common(C_CVIEW, RL_VKACCT_IMAGE_VIEW, RA(), d, ci, cb, o, 0);
}
static void RLVK_CALL w_dview(rlvk_handle d, rlvk_handle h, const void *cb) { destroy_common(C_DVIEW, RL_VKACCT_IMAGE_VIEW, d, h, cb); }

static rlvk_result RLVK_CALL w_csamp(rlvk_handle d, const rlvk_sampler_create_info *ci,
                                     const void *cb, rlvk_handle *o)
{
    return create_common(C_CSAMP, RL_VKACCT_SAMPLER, RA(), d, ci, cb, o, 0);
}
static void RLVK_CALL w_dsamp(rlvk_handle d, rlvk_handle h, const void *cb) { destroy_common(C_DSAMP, RL_VKACCT_SAMPLER, d, h, cb); }

static rlvk_result RLVK_CALL w_cdpool(rlvk_handle d, const rlvk_descriptor_pool_create_info *ci,
                                      const void *cb, rlvk_handle *o)
{
    return create_common(C_CDPOOL, RL_VKACCT_DESCRIPTOR_POOL, RA(), d, ci, cb, o, 0);
}
static void RLVK_CALL w_ddpool(rlvk_handle d, rlvk_handle h, const void *cb)
{
    destroy_common(C_DDPOOL, RL_VKACCT_DESCRIPTOR_POOL, d, h, cb);
}

static rlvk_result RLVK_CALL w_cdcpool(rlvk_handle d, const rlvk_command_pool_create_info *ci,
                                       const void *cb, rlvk_handle *o)
{
    return create_common(C_CCPOOL, RL_VKACCT_COMMAND_POOL, RA(), d, ci, cb, o, 0);
}
static void RLVK_CALL w_ddcpool(rlvk_handle d, rlvk_handle h, const void *cb)
{
    destroy_common(C_DCPOOL, RL_VKACCT_COMMAND_POOL, d, h, cb);
}

typedef rlvk_result(RLVK_CALL *adset_fn)(rlvk_handle, const rlvk_descriptor_set_allocate_info *, rlvk_handle *);
static rlvk_result RLVK_CALL w_adset(rlvk_handle d, const rlvk_descriptor_set_allocate_info *ai, rlvk_handle *sets)
{
    uintptr_t at = RA();
    adset_fn f = (adset_fn)real_of(d, C_ADSET);
    uint64_t t0 = acct_clock();
    rlvk_result r = f(d, ai, sets);
    uint64_t t1 = acct_clock();
    if (r == RLVK_SUCCESS && ai && sets)
        note_made(d, RL_VKACCT_DESCRIPTOR_SET, at, sets, ai->descriptorSetCount, 0, t1 - t0);
    cost(t1);
    return r;
}

typedef rlvk_result(RLVK_CALL *fdset_fn)(rlvk_handle, rlvk_handle, uint32_t, const rlvk_handle *);
/** @brief Descriptor sets are counted made per site and not kept live (pools free them in bulk); frees pass through. */
static rlvk_result RLVK_CALL w_fdset(rlvk_handle d, rlvk_handle pool, uint32_t n, const rlvk_handle *sets)
{
    fdset_fn f = (fdset_fn)real_of(d, C_FDSET);
    return f(d, pool, n, sets);
}

typedef rlvk_result(RLVK_CALL *cpipe_fn)(rlvk_handle, rlvk_handle, uint32_t, const void *, const void *, rlvk_handle *);
static rlvk_result pipes(int c, uintptr_t at, rlvk_handle d, rlvk_handle cache, uint32_t n, const void *ci,
                         const void *cb, rlvk_handle *out)
{
    cpipe_fn f = (cpipe_fn)real_of(d, c);
    uint64_t t0 = acct_clock();
    rlvk_result r = f(d, cache, n, ci, cb, out);
    uint64_t t1 = acct_clock();
    if (r >= 0 && out)
        note_made(d, RL_VKACCT_PIPELINE, at, out, n, 0, t1 - t0);
    cost(t1);
    return r;
}
static rlvk_result RLVK_CALL w_cgpipe(rlvk_handle d, rlvk_handle cache, uint32_t n,
                                      const gxv_graphics_pipeline_create_info *ci, const void *cb, rlvk_handle *o)
{
    return pipes(C_CGPIPE, RA(), d, cache, n, ci, cb, o);
}
static rlvk_result RLVK_CALL w_ccpipe(rlvk_handle d, rlvk_handle cache, uint32_t n,
                                      const rlvk_compute_pipeline_create_info *ci, const void *cb, rlvk_handle *o)
{
    return pipes(C_CCPIPE, RA(), d, cache, n, ci, cb, o);
}
static void RLVK_CALL w_dpipe(rlvk_handle d, rlvk_handle h, const void *cb) { destroy_common(C_DPIPE, RL_VKACCT_PIPELINE, d, h, cb); }

static void_fn wrapper(int c)
{
    switch (c) {
    case C_ALLOC: return (void_fn)w_alloc;
    case C_FREE: return (void_fn)w_free;
    case C_CIMAGE: return (void_fn)w_cimage;
    case C_DIMAGE: return (void_fn)w_dimage;
    case C_CBUF: return (void_fn)w_cbuf;
    case C_DBUF: return (void_fn)w_dbuf;
    case C_CVIEW: return (void_fn)w_cview;
    case C_DVIEW: return (void_fn)w_dview;
    case C_CSAMP: return (void_fn)w_csamp;
    case C_DSAMP: return (void_fn)w_dsamp;
    case C_CDPOOL: return (void_fn)w_cdpool;
    case C_DDPOOL: return (void_fn)w_ddpool;
    case C_ADSET: return (void_fn)w_adset;
    case C_FDSET: return (void_fn)w_fdset;
    case C_CGPIPE: return (void_fn)w_cgpipe;
    case C_CCPIPE: return (void_fn)w_ccpipe;
    case C_DPIPE: return (void_fn)w_dpipe;
    case C_CCPOOL: return (void_fn)w_cdcpool;
    case C_DCPOOL: return (void_fn)w_ddcpool;
    default: return NULL;
    }
}

static int cmd_of(const char *name)
{
    if (!name || name[0] != 'v' || name[1] != 'k')
        return -1;
    for (int c = 0; c < C_N; c++)
        if (!strcmp(name, cmd_name[c]))
            return c;
    return -1;
}

static void_fn RLVK_CALL acct_gipa(rlvk_handle inst, const char *name);

static void_fn RLVK_CALL acct_gdpa(rlvk_handle dev, const char *name)
{
    rlvk_gipa_fn real = atomic_load_explicit(&A.real_gdpa, memory_order_acquire);
    if (!real)
        return NULL;
    void_fn f = real(dev, name);
    if (!f || !name)
        return f;
    if (!strcmp(name, "vkGetDeviceProcAddr"))
        return (void_fn)acct_gdpa;
    int c = cmd_of(name);
    if (c < 0)
        return f;
    remember(dev, c, f);
    return wrapper(c);
}

static void_fn RLVK_CALL acct_gipa(rlvk_handle inst, const char *name)
{
    void_fn f = A.real_gipa(inst, name);
    if (!f || !name)
        return f;
    if (!strcmp(name, "vkGetInstanceProcAddr"))
        return (void_fn)acct_gipa;
    if (!strcmp(name, "vkGetDeviceProcAddr")) {
        atomic_store_explicit(&A.real_gdpa, (rlvk_gipa_fn)f, memory_order_release);
        return (void_fn)acct_gdpa;
    }
    int c = cmd_of(name);
    if (c < 0)
        return f;
    atomic_store_explicit(&A.fallback[c], f, memory_order_release);
    return wrapper(c);
}

void *rl_vkacct_wrap_gipa(void *gipa)
{
    if (!gipa || !rl_vkacct_on())
        return gipa;
    if (gipa == (void *)(uintptr_t)acct_gipa)
        return gipa;
    pthread_mutex_lock(&A.mu);
    rlvk_gipa_fn g;
    memcpy(&g, &gipa, sizeof g);
    bool mine = !A.real_gipa || A.real_gipa == g;
    if (!A.real_gipa)
        A.real_gipa = g;
    pthread_mutex_unlock(&A.mu);
    if (!mine) {
        rl_log(RL_LOG_WARN, "vk", "vk accounting: a second Vulkan loader is not counted");
        return gipa;
    }
    return (void *)(uintptr_t)acct_gipa;
}

/* ---- names ---- */

#if defined(VKACCT_ELF)
static bool elf_symbol(const char *file, uintptr_t vaddr, char *out, uint32_t size, uintptr_t *off)
{
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = false;
    if (fstat(fd, &st) == 0 && (size_t)st.st_size > sizeof(Elf64_Ehdr)) {
        const uint8_t *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            const Elf64_Ehdr *eh = (const Elf64_Ehdr *)m;
            if (!memcmp(eh->e_ident, ELFMAG, SELFMAG) && eh->e_ident[EI_CLASS] == ELFCLASS64 &&
                eh->e_shoff + (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr) <= (uint64_t)st.st_size) {
                const Elf64_Shdr *sh = (const Elf64_Shdr *)(m + eh->e_shoff);
                for (uint32_t i = 0; i < eh->e_shnum && !ok; i++) {
                    if (sh[i].sh_type != SHT_SYMTAB || sh[i].sh_link >= eh->e_shnum)
                        continue;
                    const Elf64_Sym *sy = (const Elf64_Sym *)(m + sh[i].sh_offset);
                    const char *str = (const char *)(m + sh[sh[i].sh_link].sh_offset);
                    uint64_t n = sh[i].sh_size / sizeof(Elf64_Sym);
                    for (uint64_t k = 0; k < n; k++)
                        if (ELF64_ST_TYPE(sy[k].st_info) == STT_FUNC && sy[k].st_value <= vaddr &&
                            vaddr < sy[k].st_value + (sy[k].st_size ? sy[k].st_size : 1)) {
                            snprintf(out, size, "%s", str + sy[k].st_name);
                            *off = vaddr - sy[k].st_value;
                            ok = true;
                            break;
                        }
                }
            }
            munmap((void *)m, (size_t)st.st_size);
        }
    }
    close(fd);
    return ok;
}
#endif

#if defined(_WIN32)
typedef struct {
    ULONG SizeOfStruct;
    ULONG TypeIndex;
    ULONG64 Reserved[2];
    ULONG Index;
    ULONG Size;
    ULONG64 ModBase;
    ULONG Flags;
    ULONG64 Value;
    ULONG64 Address;
    ULONG Register;
    ULONG Scope;
    ULONG Tag;
    ULONG NameLen;
    ULONG MaxNameLen;
    CHAR Name[1];
} win_sym_info;

typedef BOOL(WINAPI *win_sym_init_fn)(HANDLE, PCSTR, BOOL);
typedef BOOL(WINAPI *win_sym_from_fn)(HANDLE, DWORD64, PDWORD64, win_sym_info *);
typedef DWORD(WINAPI *win_sym_options_fn)(DWORD);

static pthread_mutex_t g_sym_lock = PTHREAD_MUTEX_INITIALIZER;
static win_sym_from_fn g_sym_from;
static bool g_sym_tried;

static win_sym_from_fn win_sym_load(void)
{
    if (g_sym_tried)
        return g_sym_from;
    g_sym_tried = true;
    void *lib = rl_hostlib_system32(L"dbghelp.dll");
    if (!lib)
        return NULL;
    win_sym_init_fn init = (win_sym_init_fn)(uintptr_t)rl_hostlib_sym(lib, "SymInitialize");
    win_sym_options_fn options = (win_sym_options_fn)(uintptr_t)rl_hostlib_sym(lib, "SymSetOptions");
    win_sym_from_fn from = (win_sym_from_fn)(uintptr_t)rl_hostlib_sym(lib, "SymFromAddr");
    if (!init || !options || !from)
        return NULL;
    options(0x2 | 0x4);
    if (!init(GetCurrentProcess(), NULL, TRUE))
        return NULL;
    g_sym_from = from;
    return from;
}

static bool win_symbol(uintptr_t at, char *out, uint32_t size)
{
    pthread_mutex_lock(&g_sym_lock);
    win_sym_from_fn from = win_sym_load();
    bool ok = false;
    if (from) {
        char buf[sizeof(win_sym_info) + 255];
        win_sym_info *info = (win_sym_info *)buf;
        memset(buf, 0, sizeof buf);
        info->SizeOfStruct = sizeof(win_sym_info);
        info->MaxNameLen = 255;
        DWORD64 off = 0;
        if (from(GetCurrentProcess(), (DWORD64)at, &off, info)) {
            snprintf(out, size, "%s+0x%llx", info->Name, (unsigned long long)off);
            ok = true;
        }
    }
    pthread_mutex_unlock(&g_sym_lock);
    return ok;
}
#endif

bool rl_vkacct_symbol(uintptr_t at, char *out, uint32_t size)
{
    if (!size)
        return false;
    out[0] = 0;
#if !defined(_WIN32)
    Dl_info di;
    if (!dladdr((void *)at, &di))
        return false;
    uintptr_t off = 0;
    if (di.dli_sname && di.dli_saddr && at - (uintptr_t)di.dli_saddr < 0x100000) {
        snprintf(out, size, "%s+0x%llx", di.dli_sname, (unsigned long long)(at - (uintptr_t)di.dli_saddr));
        return true;
    }
#if defined(VKACCT_ELF)
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)di.dli_fbase;
    uintptr_t vaddr = eh && eh->e_type == ET_DYN ? at - (uintptr_t)di.dli_fbase : at;
    char name[256];
    if (di.dli_fname && elf_symbol(di.dli_fname, vaddr, name, sizeof name, &off)) {
        snprintf(out, size, "%s+0x%llx", name, (unsigned long long)off);
        return true;
    }
#endif
    (void)off;
#else
    return win_symbol(at, out, size);
#endif
    return false;
}

/* ---- reports ---- */

static void (*g_sink)(const char *line);

void rl_vkacct_test_sink(void (*fn)(const char *line)) { g_sink = fn; }

RL_PRINTF(2, 3) static void emit(int level, const char *fmt, ...)
{
    char line[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    rl_log(level, "vk", "%s", line);
    if (g_sink)
        g_sink(line);
}

static void per_present(double v, double presents, char *out, size_t n)
{
    snprintf(out, n, "%.2f", presents > 0 ? v / presents : 0.0);
}

static void site_line(int level, const char *head, site *s, double w, uint64_t from, uint64_t to, double cost_us)
{
    char made[32], gone[32];
    site *ms = s;
    if (!ms->named) {
        /* Once per site: the symbol table read can take milliseconds on a large program. */
        ms->named = true;
        if (!rl_vkacct_symbol(s->at, ms->name, sizeof ms->name))
            snprintf(ms->name, sizeof ms->name, "?");
    }
    const char *name = ms->name;
    per_present((double)s->w_made, w, made, sizeof made);
    per_present((double)s->w_gone, w, gone, sizeof gone);
    const char *unit = s->kind == RL_VKACCT_IMAGE ? "texels" : "bytes";
    emit(level,
           "%s %s (%s) at %s (rlx+0x%llx): %s/present over presents %llu-%llu, in %.0f%% of presents, destroyed "
           "%s/present, %.0f %s/present, %.3f ms/present in the calls; accounting cost %.1f us/present; device=0x%llx",
           head, kind_call[s->kind], kind_name[s->kind], name, (unsigned long long)(s->at - A.base), made,
           (unsigned long long)from, (unsigned long long)to - 1, 100.0 * (double)s->w_presents / w, gone,
           (double)s->w_bytes / w, unit, (double)s->w_ns / w / 1e6, cost_us, (unsigned long long)s->device);
}

static int by_ms(const void *a, const void *b)
{
    uint64_t x = A.sites[*(const uint32_t *)a].w_ns, y = A.sites[*(const uint32_t *)b].w_ns;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void close_window(uint64_t from, uint64_t to)
{
    pthread_mutex_lock(&A.mu);
    double w = (double)(to - from);
    uint64_t cns = atomic_load_explicit(&A.cost_ns, memory_order_relaxed);
    uint64_t calls = atomic_load_explicit(&A.calls, memory_order_relaxed);
    double cost_us = (double)(cns - A.w_cost_ns) / w / 1e3;
    uint64_t wcalls = calls - A.w_calls;
    A.w_cost_ns = cns;
    A.w_calls = calls;
    /* Every site that made memory, images, buffers or pipelines this window, ranked by the measured time of its
     * create and destroy calls: at ALARM_NS_PER_PRESENT or more it is an alarm line, below it a site line. No latch
     * and no warm-up: a load shows while it lasts, steady churn shows in every window. */
    static uint32_t order[SITES];
    uint32_t n = 0;
    for (uint32_t i = 0; i < A.nsites; i++)
        if (heavy(A.sites[i].kind) && A.sites[i].w_made)
            order[n++] = i;
    qsort(order, n, sizeof order[0], by_ms);
    for (uint32_t k = 0; k < n && k < 32; k++) {
        site *s = &A.sites[order[k]];
        bool alarm = (double)s->w_ns / w >= ALARM_NS_PER_PRESENT;
        if (alarm)
            s->alarmed = true;
        site_line(alarm ? RL_LOG_WARN : RL_LOG_INFO, alarm ? "vk churn:" : "vk churn site:", s, w, from, to, cost_us);
    }
    for (uint32_t i = 0; i < A.nsites; i++) {
        site *s = &A.sites[i];
        if (A.verbose && !heavy(s->kind) && (s->w_made || s->w_gone))
            site_line(RL_LOG_INFO, "vk acct site:", s, w, from, to, cost_us);
        s->w_made = s->w_gone = s->w_bytes = s->w_presents = s->w_ns = 0;
    }
    if (n || A.verbose)
        emit(RL_LOG_INFO,
               "vk accounting cost: %.1f us/present over presents %llu-%llu (%.1f wrapped calls/present, measured "
               "bookkeeping plus 3 clock reads of %.0f ns each)",
               cost_us, (unsigned long long)from, (unsigned long long)to - 1, (double)wcalls / w, A.clock_ns);
    pthread_mutex_unlock(&A.mu);
}

static int guest_ticks;

void rl_vkacct_tick(int source)
{
    if (A.on <= 0)
        return;
    if (source == RL_VKACCT_FROM_GUEST)
        __atomic_store_n(&guest_ticks, 1, __ATOMIC_RELAXED);
    else if (__atomic_load_n(&guest_ticks, __ATOMIC_RELAXED))
        return;
    uint64_t t0 = acct_clock();
    uint64_t p = atomic_fetch_add_explicit(&A.presents, 1, memory_order_relaxed) + 1;
    uint64_t from = A.window_start;
    if (p - from >= A.window) {
        A.window_start = p;
        close_window(from, p);
    }
    atomic_fetch_add_explicit(&A.cost_ns, acct_clock() - t0 + (uint64_t)A.clock_ns, memory_order_relaxed);
}

uint32_t rl_vkacct_sites(void)
{
    pthread_mutex_lock(&A.mu);
    uint32_t n = A.nsites;
    pthread_mutex_unlock(&A.mu);
    return n;
}

bool rl_vkacct_site_get(uint32_t i, rl_vkacct_site_stats *out)
{
    pthread_mutex_lock(&A.mu);
    bool ok = i < A.nsites;
    if (ok) {
        const site *s = &A.sites[i];
        *out = (rl_vkacct_site_stats){ (rl_vkacct_kind)s->kind, s->at, s->made, s->gone, s->bytes, s->steady_made,
                                       s->alarmed, s->device };
    }
    pthread_mutex_unlock(&A.mu);
    return ok;
}

void rl_vkacct_cost(uint64_t *ns, uint64_t *calls)
{
    *ns = atomic_load_explicit(&A.cost_ns, memory_order_relaxed);
    *calls = atomic_load_explicit(&A.calls, memory_order_relaxed);
}

void rl_vkacct_test_reset(uint32_t window)
{
    pthread_mutex_lock(&A.mu);
    free(A.live);
    A.live = NULL;
    A.cap = A.used = 0;
    memset(A.sites, 0, sizeof A.sites);
    A.nsites = 0;
    A.real_gipa = NULL;
    atomic_store(&A.real_gdpa, NULL);
    for (int c = 0; c < C_N; c++)
        atomic_store(&A.fallback[c], NULL);
    for (uint32_t i = 0; i < MAX_DEVICES; i++) {
        atomic_store(&A.dev[i], 0);
        for (int c = 0; c < C_N; c++)
            atomic_store(&A.dev_fn[i][c], NULL);
    }
    atomic_store(&A.presents, 0);
    atomic_store(&A.cost_ns, 0);
    atomic_store(&A.calls, 0);
    A.window_start = A.w_cost_ns = A.w_calls = 0;
    guest_ticks = 0;
    A.window = window;
    read_env();
    pthread_mutex_unlock(&A.mu);
}

#endif