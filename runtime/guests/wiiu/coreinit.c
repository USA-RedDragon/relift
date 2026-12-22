/**
 * @file coreinit.c
 * @brief coreinit as host functions: the functions of Cafe OS's base library
 * a program imports, each bound to its import's stub address. Arguments come
 * in r3 to r10 (floating point in f1 to f8), a result goes to r3 (r3:r4 for
 * 64 bits), and a function returns the guest address its `blr` would go to,
 * LR. A name this layer does not implement stops the program with the name.
 *
 * Only what lifted programs have called is here; the rest of the library
 * (docs/wiiu-coreinit.md has the table) stops with its own name until it is
 * written, never answering with a made-up value.
 */
#include "wiiu.h"
#include <relift/finish.h>

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <string.h>

/** @brief The system page: heap headers and the main thread's OSThread. */
#define SYS_BASE 0x01F00000u
#define SYS_SIZE 0x00010000u
#define THREAD_AT 0x01F08000u
#define THREAD_SIZE 0x720u
#define SYSINFO_AT 0x01F09000u

#define MAX_HEAPS 64u
#define DYNLOAD_NOT_FOUND 0xFFFCFFE9u

#define MAX_FRM_STATES 16u

typedef struct heap {
    uint32_t base, end, bump;
    struct blk {
        uint32_t at, size;
        int live;
    } *blk;
    uint32_t nblk, cap;
    /** @brief As a frame heap: the low end of the tail allocations (end when there are none) and the recorded states. */
    uint32_t tail;
    struct frm_state {
        uint32_t tag, bump, tail;
    } st[MAX_FRM_STATES];
    uint32_t nst;
} heap;

static pthread_mutex_t g_heap_lock = PTHREAD_MUTEX_INITIALIZER;
static heap g_heaps[MAX_HEAPS];
static uint32_t g_nheaps;
static uint32_t g_default_heap;
/** @brief The base heaps MEMGetBaseHeapHandle names: MEM1, MEM2 and the foreground bucket. */
static uint32_t g_mem1_heap, g_mem2_heap, g_fg_heap;

/** @brief The handle (header address) of a heap over [base, base + size). */
static uint32_t heap_new(uint32_t base, uint32_t size)
{
    if (g_nheaps >= MAX_HEAPS)
        return 0;
    heap *h = &g_heaps[g_nheaps];
    memset(h, 0, sizeof *h);
    h->base = h->bump = base;
    h->end = h->tail = base + size;
    return SYS_BASE + 0x100u * ++g_nheaps;
}

static heap *heap_of(uint32_t handle)
{
    if (handle < SYS_BASE + 0x100u || (handle - SYS_BASE) % 0x100u)
        return NULL;
    uint32_t k = (handle - SYS_BASE) / 0x100u;
    return k >= 1 && k <= g_nheaps ? &g_heaps[k - 1] : NULL;
}

static uint32_t heap_alloc_locked(heap *h, uint32_t size, uint32_t align)
{
    if (align < 4 || (align & (align - 1)))
        align = align < 4 ? 4 : align;
    for (uint32_t i = 0; i < h->nblk; i++) {
        struct blk *b = &h->blk[i];
        if (!b->live && b->size >= size && b->at % align == 0) {
            b->live = 1;
            return b->at;
        }
    }
    uint64_t at = ((uint64_t)h->bump + align - 1) & ~(uint64_t)(align - 1);
    if (at + size > h->tail || at + size < at)
        return 0;
    if (h->nblk == h->cap) {
        h->cap = h->cap ? 2 * h->cap : 64;
        h->blk = realloc(h->blk, h->cap * sizeof *h->blk);
        if (!h->blk)
            rl_stop("wiiu", "cannot grow heap block table");
    }
    h->blk[h->nblk++] = (struct blk){(uint32_t)at, size, 1};
    h->bump = (uint32_t)at + size;
    return (uint32_t)at;
}

static void heap_free_locked(heap *h, uint32_t at)
{
    for (uint32_t i = 0; i < h->nblk; i++)
        if (h->blk[i].at == at)
            h->blk[i].live = 0;
}

static uint32_t heap_alloc(heap *h, uint32_t size, uint32_t align)
{
    pthread_mutex_lock(&g_heap_lock);
    uint32_t r = heap_alloc_locked(h, size, align);
    pthread_mutex_unlock(&g_heap_lock);
    return r;
}

static void heap_free(heap *h, uint32_t at)
{
    pthread_mutex_lock(&g_heap_lock);
    heap_free_locked(h, at);
    pthread_mutex_unlock(&g_heap_lock);
}

static uint32_t arg(const rl_ctx *c, unsigned n) { return (uint32_t)c->r[3 + n]; }
static void ret(rl_ctx *c, uint32_t v) { c->r[3] = v; }

/** @brief The values of the arguments of a variadic call, taken the PowerPC EABI way. */
typedef struct va {
    rl_ctx *c;
    uint8_t *mem;
    unsigned gp;     /* next integer register, 3..10 */
    unsigned fp;     /* next floating register, 1..8 */
    uint32_t stack;  /* next stack word, from r1 + 8 */
} va;

static uint32_t va_int(va *a)
{
    if (a->gp <= 10)
        return (uint32_t)a->c->r[a->gp++];
    uint32_t v = rl_wiiu_ld32(a->mem, a->stack);
    a->stack += 4;
    return v;
}

static uint64_t va_int64(va *a)
{
    if (a->gp <= 10) {
        if ((a->gp & 1u) == 0)
            a->gp++;
        if (a->gp <= 9) {
            uint64_t hi = (uint32_t)a->c->r[a->gp], lo = (uint32_t)a->c->r[a->gp + 1];
            a->gp += 2;
            return hi << 32 | lo;
        }
        a->gp = 11;
    }
    a->stack = (a->stack + 7u) & ~7u;
    uint64_t hi = rl_wiiu_ld32(a->mem, a->stack), lo = rl_wiiu_ld32(a->mem, a->stack + 4);
    a->stack += 8;
    return hi << 32 | lo;
}

static double va_double(va *a)
{
    uint64_t bits;
    if (a->fp <= 8) {
        bits = a->c->f[a->fp++];
    } else {
        a->stack = (a->stack + 7u) & ~7u;
        bits = (uint64_t)rl_wiiu_ld32(a->mem, a->stack) << 32 | rl_wiiu_ld32(a->mem, a->stack + 4);
        a->stack += 8;
    }
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

/** @brief Appends to a growing host buffer. */
typedef struct out {
    char *p;
    size_t n, cap;
} out;

static void put(out *o, const char *s, size_t n)
{
    if (o->n + n + 1 > o->cap) {
        o->cap = (o->n + n + 1) * 2;
        o->p = realloc(o->p, o->cap);
        if (!o->p)
            rl_stop("wiiu", "cannot grow formatted output buffer");
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = 0;
}

/**
 * @brief Formats guest format string fmt with the arguments of `a` into o,
 * one conversion at a time through the host's snprintf, so flags, widths and
 * precisions mean what C says.
 */
static void format(out *o, va *a, uint32_t fmt)
{
    const uint8_t *mem = a->mem;
    for (uint32_t i = fmt; mem[i];) {
        if (mem[i] != '%') {
            put(o, (const char *)mem + i, 1);
            i++;
            continue;
        }
        char spec[64];
        size_t k = 0;
        spec[k++] = '%';
        i++;
        while (mem[i] && strchr("-+ #0", mem[i]) && k < 16)
            spec[k++] = (char)mem[i++];
        while (mem[i] && ((mem[i] >= '0' && mem[i] <= '9') || mem[i] == '.') && k < 32)
            spec[k++] = (char)mem[i++];
        int longs = 0, half = 0;
        for (;; i++) {
            if (mem[i] == 'l')
                longs++;
            else if (mem[i] == 'h')
                half++;
            else if (mem[i] == 'z' || mem[i] == 't')
                ;
            else
                break;
        }
        char conv = (char)mem[i];
        if (!conv)
            break;
        i++;
        char buf[512];
        int n = 0;
        switch (conv) {
        case '%': put(o, "%", 1); continue;
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            spec[k++] = 'l';
            spec[k++] = 'l';
            spec[k++] = conv;
            spec[k] = 0;
            long long v;
            if (longs >= 2) {
                v = (long long)va_int64(a);
            } else {
                uint32_t w = va_int(a);
                if (conv == 'd' || conv == 'i')
                    v = half == 1 ? (int16_t)w : half >= 2 ? (int8_t)w : (int32_t)w;
                else
                    v = half == 1 ? (uint16_t)w : half >= 2 ? (uint8_t)w : (long long)(uint32_t)w;
            }
            n = snprintf(buf, sizeof buf, spec, v);
            break;
        }
        case 'c':
            spec[k++] = 'c';
            spec[k] = 0;
            n = snprintf(buf, sizeof buf, spec, (int)va_int(a));
            break;
        case 'p':
            n = snprintf(buf, sizeof buf, "0x%x", va_int(a));
            break;
        case 's': {
            uint32_t s = va_int(a);
            char tmp[512];
            size_t m = 0;
            while (m + 1 < sizeof tmp && mem[s + m])
                tmp[m] = (char)mem[s + m], m++;
            tmp[m] = 0;
            spec[k++] = 's';
            spec[k] = 0;
            n = snprintf(buf, sizeof buf, spec, tmp);
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
            spec[k++] = conv;
            spec[k] = 0;
            n = snprintf(buf, sizeof buf, spec, va_double(a));
            break;
        default:
            put(o, "%", 1);
            put(o, &conv, 1);
            continue;
        }
        if (n > 0)
            put(o, buf, (size_t)(n < (int)sizeof buf ? n : (int)sizeof buf - 1));
    }
}

static va va_start_at(rl_ctx *c, uint8_t *mem, unsigned gp)
{
    return (va){c, mem, gp, 1, (uint32_t)c->r[1] + 8u};
}

/* ---- logging and process ---- */

static uint64_t os_report(rl_ctx *c, uint8_t *mem)
{
    out o = {0};
    va a = va_start_at(c, mem, 4);
    format(&o, &a, arg(c, 0));
    if (o.n)
        fwrite(o.p, 1, o.n, stdout);
    fflush(stdout);
    free(o.p);
    return c->lr;
}

static uint64_t os_snprintf(rl_ctx *c, uint8_t *mem)
{
    out o = {0};
    va a = va_start_at(c, mem, 6);
    format(&o, &a, arg(c, 2));
    uint32_t dst = arg(c, 0), cap = arg(c, 1);
    if (cap) {
        size_t n = o.n < cap - 1u ? o.n : cap - 1u;
        memcpy(mem + dst, o.p ? o.p : "", n);
        mem[dst + n] = 0;
    }
    ret(c, (uint32_t)o.n);
    free(o.p);
    return c->lr;
}

static uint64_t os_fatal(rl_ctx *c, uint8_t *mem)
{
    fprintf(stderr, "OSFatal: %s\n", (const char *)mem + arg(c, 0));
    fflush(stdout);
    rl_process_exit(1);
    return c->lr;
}

static uint64_t os_exit(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    fflush(stdout);
    rl_process_exit(arg(c, 0));
    return c->lr;
}

/* ---- placeholders that answer a fixed value ---- */

static uint64_t returns_zero(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 0);
    return c->lr;
}

static uint64_t returns_one(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 1);
    return c->lr;
}

static uint64_t returns_void(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->lr;
}

/* ---- memory heaps ---- */

static uint64_t mem_alloc_exp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    int32_t al = (int32_t)arg(c, 2);
    ret(c, h ? heap_alloc(h, arg(c, 1), (uint32_t)(al < 0 ? -al : al)) : 0);
    return c->lr;
}

static uint64_t mem_free_exp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    if (h)
        heap_free(h, arg(c, 1));
    return c->lr;
}

static uint64_t mem_allocatable_exp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    ret(c, h ? h->end - h->bump : 0);
    return c->lr;
}

static uint64_t mem_alloc_default_ex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(g_default_heap);
    ret(c, h ? heap_alloc(h, arg(c, 0), arg(c, 1)) : 0);
    return c->lr;
}

static uint64_t mem_alloc_default(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(g_default_heap);
    ret(c, h ? heap_alloc(h, arg(c, 0), 4) : 0);
    return c->lr;
}

static uint64_t mem_free_default(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(g_default_heap);
    if (h)
        heap_free(h, arg(c, 0));
    return c->lr;
}

/* ---- frame heaps and expanded heaps over a block ---- */

static uint32_t align_up32(uint32_t v, uint32_t a) { return (uint32_t)(((uint64_t)v + a - 1) & ~(uint64_t)(a - 1)); }

/** @brief MEMGetBaseHeapHandle(type): MEM1 (0), MEM2 (1) or the foreground bucket (8), wut's MEMBaseHeapType. */
static uint64_t mem_base_heap(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t t = arg(c, 0);
    ret(c, t == 0 ? g_mem1_heap : t == 1 ? g_mem2_heap : t == 8 ? g_fg_heap : 0);
    return c->lr;
}

/** @brief MEMGetAllocatableSizeForFrmHeapEx(heap, align): the largest block that fits between the head and the tail. */
static uint64_t frm_allocatable(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    int32_t al = (int32_t)arg(c, 1);
    uint32_t a = (uint32_t)(al < 0 ? -al : al);
    if (a < 4)
        a = 4;
    pthread_mutex_lock(&g_heap_lock);
    uint32_t at = h ? align_up32(h->bump, a) : 0;
    ret(c, h && at <= h->tail ? h->tail - at : 0);
    pthread_mutex_unlock(&g_heap_lock);
    return c->lr;
}

/** @brief MEMAllocFromFrmHeapEx(heap, size, align): from the head for a positive alignment, the tail for a negative one. */
static uint64_t frm_alloc(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    uint32_t size = arg(c, 1), r = 0;
    int32_t al = (int32_t)arg(c, 2);
    uint32_t a = (uint32_t)(al < 0 ? -al : al);
    if (a < 4)
        a = 4;
    pthread_mutex_lock(&g_heap_lock);
    if (h && al >= 0) {
        uint64_t at = align_up32(h->bump, a);
        if (at + size <= h->tail) {
            h->bump = (uint32_t)(at + size);
            r = (uint32_t)at;
        }
    } else if (h && h->tail >= size) {
        uint32_t at = (h->tail - size) & ~(a - 1);
        if (at >= h->bump) {
            h->tail = at;
            r = at;
        }
    }
    pthread_mutex_unlock(&g_heap_lock);
    ret(c, r);
    return c->lr;
}

/** @brief MEMFreeToFrmHeap(heap, mode): mode bit 0 frees the head allocations, bit 1 the tail ones. */
static uint64_t frm_free(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    uint32_t mode = arg(c, 1);
    pthread_mutex_lock(&g_heap_lock);
    if (h && (mode & 1)) {
        h->bump = h->base;
        h->nblk = 0;
        h->nst = 0;
    }
    if (h && (mode & 2))
        h->tail = h->end;
    pthread_mutex_unlock(&g_heap_lock);
    return c->lr;
}

/** @brief MEMRecordStateForFrmHeap(heap, tag): TRUE, or FALSE when the heap is unknown or keeps too many states. */
static uint64_t frm_record(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    uint32_t ok = 0;
    pthread_mutex_lock(&g_heap_lock);
    if (h && h->nst < MAX_FRM_STATES) {
        h->st[h->nst++] = (struct frm_state){arg(c, 1), h->bump, h->tail};
        ok = 1;
    }
    pthread_mutex_unlock(&g_heap_lock);
    ret(c, ok);
    return c->lr;
}

/** @brief MEMFreeByStateToFrmHeap(heap, tag): back to the newest state with tag (tag 0: the newest state). */
static uint64_t frm_free_by_state(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    uint32_t tag = arg(c, 1), ok = 0;
    pthread_mutex_lock(&g_heap_lock);
    for (uint32_t i = h ? h->nst : 0; i-- > 0;)
        if (!tag || h->st[i].tag == tag) {
            h->bump = h->st[i].bump;
            h->tail = h->st[i].tail;
            h->nst = i;
            ok = 1;
            break;
        }
    pthread_mutex_unlock(&g_heap_lock);
    ret(c, ok);
    return c->lr;
}

/** @brief MEMCreateExpHeapEx(base, size, flags): a heap over the block, or 0. */
static uint64_t mem_create_exp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_heap_lock);
    uint32_t h = arg(c, 0) && arg(c, 1) ? heap_new(arg(c, 0), arg(c, 1)) : 0;
    pthread_mutex_unlock(&g_heap_lock);
    ret(c, h);
    return c->lr;
}

/** @brief MEMDestroyExpHeap(heap): the heap's base address; its blocks are forgotten. */
static uint64_t mem_destroy_exp(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    heap *h = heap_of(arg(c, 0));
    pthread_mutex_lock(&g_heap_lock);
    uint32_t base = 0;
    if (h) {
        base = h->base;
        h->nblk = 0;
        h->bump = h->base;
        h->tail = h->bump;
    }
    pthread_mutex_unlock(&g_heap_lock);
    ret(c, base);
    return c->lr;
}

/* ---- the title ---- */

/** @brief OSGetTitleID: a title id that is not the Homebrew Launcher's or Mii Maker's, so wut runs the ProcUI loop. */
static uint64_t os_get_title_id(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint64_t id = rl_wiiu_title_id();
    c->r[3] = id >> 32;
    c->r[4] = (uint32_t)id;
    return c->lr;
}

/** @brief OSEnableHomeButtonMenu(enable): TRUE; there is no HOME menu to overlay. */
static uint64_t os_enable_home(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 1);
    return c->lr;
}

/**
 * @brief FSAMount with no SD card in the console: FS_ERROR_MEDIA_NOT_READY
 * (wut's coreinit/filesystem.h value), which is what the console answers
 * for a device that is not there. The SD card as a host folder is the
 * filesystem step of the Wii U plan.
 */
static uint64_t fsa_mount_no_media(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, (uint32_t)-0x30040);
    return c->lr;
}


/* ---- OSDynLoad: the system modules this layer replaces ---- */

#define DYN_STUB_BASE 0x01FFC000u
#define DYN_POOL 512u
#define DYN_MODULE_BASE 0x01F0A000u
#define OS_DYNLOAD_OK 0u

/** @brief The system modules a program may acquire; each is this layer, not a lifted RPL. */
static const char *const g_modules[] = {"coreinit", "gx2", "sysapp", "proc_ui", "vpad", "padscore", "nsysnet", "nn_ac", "nn_act", "nn_save", "nn_acp", "nn_boss", "nn_fp", "nn_ndm", "nn_nfp", "nlibcurl", "zlib125", "avm", "mic", "camera", "nsyskbd", "nsysccr", "nsyshid", "swkbd", "erreula", "ntag", "snd_core", "snd_user", "sndcore2", "h264", "lzma920", "mtx", "tcl", "tve", "uvd", "uac", "uac_rpl", "usb_mic", "dc", "dmae", "drmapp", "erreula", "fgbl", "lzma920", "nsysuhs", "nsysuvd", "parse_lib", "pcm_rpl", "snduser2", "vpadbase", "zlib125"};
static uint32_t g_acquired[sizeof g_modules / sizeof *g_modules];

static struct dyn_stub {
    uint32_t at;
    char name[64];
} g_dyn[DYN_POOL];
static uint32_t g_ndyn;

/** @brief The name of the dynamic stub at pc, or NULL. */
const char *rl_wiiu_dyn_name(uint32_t pc)
{
    for (uint32_t i = 0; i < g_ndyn; i++)
        if (g_dyn[i].at == pc)
            return g_dyn[i].name;
    return NULL;
}

/**
 * @brief The host function of every dynamic stub: finds the name behind the
 * stub address the call came to and runs this layer's function of that name,
 * or stops naming it.
 */
static uint64_t rl_wiiu_dyn_dispatch(rl_ctx *c, uint8_t *mem)
{
    const char *n = rl_wiiu_dyn_name((uint32_t)c->pc);
    rl_fn fn = n ? rl_wiiu_coreinit_find(n) : NULL;
    if (fn)
        return fn(c, mem);
    return (uint64_t)rl_guest_fatal(c, "wiiu", "%s is not implemented (reached through OSDynLoad_FindExport, called from lr 0x%08x)", n ? n : "an unknown export", (uint32_t)c->lr);
}

/** @brief Binds the pool of dynamic stubs to rl_wiiu_dyn_dispatch; before any guest thread runs. */
int rl_wiiu_dyn_init(rl_startup *tx)
{
    g_ndyn = 0;
    for (uint32_t i = 0; i < DYN_POOL; i++)
        if (rl_startup_set(tx, DYN_STUB_BASE + 4 * i, rl_wiiu_dyn_dispatch) != 0)
            return -1;
    return 0;
}

/** @brief The guest address that runs `name`: the next stub of the pool, or the one it already has. */
static uint32_t dyn_stub(const char *name)
{
    for (uint32_t i = 0; i < g_ndyn; i++)
        if (strcmp(g_dyn[i].name, name) == 0)
            return g_dyn[i].at;
    if (g_ndyn >= DYN_POOL)
        return 0;
    snprintf(g_dyn[g_ndyn].name, sizeof g_dyn[g_ndyn].name, "%s", name);
    g_dyn[g_ndyn].at = DYN_STUB_BASE + 4 * g_ndyn;
    return g_dyn[g_ndyn++].at;
}

static int module_index(const char *name)
{
    char base[64];
    size_t n = strlen(name);
    if (n >= sizeof base)
        return -1;
    memcpy(base, name, n + 1);
    if (n > 4 && strcmp(base + n - 4, ".rpl") == 0)
        base[n - 4] = 0;
    for (size_t i = 0; i < sizeof g_modules / sizeof *g_modules; i++)
        if (strcmp(g_modules[i], base) == 0)
            return (int)i;
    return -1;
}

/** @brief OSDynLoad_Acquire(name, &module): the module handle of a system module, or the loader's not-found error. */
static uint64_t dynload_acquire(rl_ctx *c, uint8_t *mem)
{
    if (!arg(c, 0) || !arg(c, 1)) {
        ret(c, 0xBAD1000Fu);
        return c->lr;
    }
    int i = module_index((const char *)mem + arg(c, 0));
    if (i < 0) {
        rl_wiiu_st32(mem, arg(c, 1), 0);
        ret(c, DYNLOAD_NOT_FOUND);
        return c->lr;
    }
    g_acquired[i]++;
    rl_wiiu_st32(mem, arg(c, 1), DYN_MODULE_BASE + 0x10u * (uint32_t)i);
    ret(c, OS_DYNLOAD_OK);
    return c->lr;
}

static uint64_t dynload_release(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t h = arg(c, 0);
    if (h >= DYN_MODULE_BASE && (h - DYN_MODULE_BASE) % 0x10u == 0) {
        uint32_t i = (h - DYN_MODULE_BASE) / 0x10u;
        if (i < sizeof g_modules / sizeof *g_modules && g_acquired[i])
            g_acquired[i]--;
    }
    return c->lr;
}

/** @brief OSDynLoad_FindExport(module, isData, name, &address). */
static uint64_t dynload_find_export(rl_ctx *c, uint8_t *mem)
{
    uint32_t h = arg(c, 0), data = arg(c, 1), name = arg(c, 2), out = arg(c, 3);
    if (!out || !name || h < DYN_MODULE_BASE || (h - DYN_MODULE_BASE) % 0x10u ||
        (h - DYN_MODULE_BASE) / 0x10u >= sizeof g_modules / sizeof *g_modules) {
        ret(c, 0xBAD10011u);
        return c->lr;
    }
    if (data) {
        /* A data export's address is a cell holding a function's address, as the import binding builds them. */
        rl_fn fn = rl_wiiu_coreinit_find((const char *)mem + name);
        if (!fn) {
            rl_wiiu_st32(mem, out, 0);
            ret(c, 0xFFFFFFFEu);
            return c->lr;
        }
    }
    uint32_t at = dyn_stub((const char *)mem + name);
    rl_wiiu_st32(mem, out, at);
    ret(c, at ? OS_DYNLOAD_OK : 0xBAD10002u);
    return c->lr;
}

static uint64_t dynload_is_loaded(rl_ctx *c, uint8_t *mem)
{
    int i = arg(c, 0) ? module_index((const char *)mem + arg(c, 0)) : -1;
    if (arg(c, 1))
        rl_wiiu_st32(mem, arg(c, 1), i >= 0 && g_acquired[i] ? DYN_MODULE_BASE + 0x10u * (uint32_t)i : 0);
    ret(c, i >= 0 ? OS_DYNLOAD_OK : DYNLOAD_NOT_FOUND);
    return c->lr;
}

static uint64_t dynload_set_allocator(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, OS_DYNLOAD_OK);
    return c->lr;
}

/* ---- the table ---- */

static const struct {
    const char *name;
    rl_fn fn;
} g_fns[] = {
    {"OSReport", os_report},
    {"__os_snprintf", os_snprintf},
    {"OSFatal", os_fatal},
    {"exit", os_exit},
    {"OSSetThreadCleanupCallback", returns_zero},
    {"OSIsDebuggerPresent", returns_zero},
    {"OSIsDebuggerInitialized", returns_zero},
    {"MEMAllocFromExpHeapEx", mem_alloc_exp},
    {"MEMFreeToExpHeap", mem_free_exp},
    {"MEMGetAllocatableSizeForExpHeapEx", mem_allocatable_exp},
    {"MEMAllocFromDefaultHeapEx", mem_alloc_default_ex},
    {"MEMAllocFromDefaultHeap", mem_alloc_default},
    {"MEMFreeToDefaultHeap", mem_free_default},
    {"OSDynLoad_Acquire", dynload_acquire},
    {"OSDynLoad_Release", dynload_release},
    {"OSDynLoad_FindExport", dynload_find_export},
    {"OSDynLoad_IsModuleLoaded", dynload_is_loaded},
    {"OSDynLoad_SetAllocator", dynload_set_allocator},
    {"OSDynLoad_SetTLSAllocator", dynload_set_allocator},
    {"FSAInit", returns_void},
    {"FSAAddClient", returns_one},
    {"FSADelClient", returns_zero},
    {"FSAMount", fsa_mount_no_media},
    {"MEMGetBaseHeapHandle", mem_base_heap},
    {"MEMGetAllocatableSizeForFrmHeapEx", frm_allocatable},
    {"MEMAllocFromFrmHeapEx", frm_alloc},
    {"MEMFreeToFrmHeap", frm_free},
    {"MEMRecordStateForFrmHeap", frm_record},
    {"MEMFreeByStateToFrmHeap", frm_free_by_state},
    {"MEMCreateExpHeapEx", mem_create_exp},
    {"MEMDestroyExpHeap", mem_destroy_exp},
    {"OSGetTitleID", os_get_title_id},
    {"OSEnableHomeButtonMenu", os_enable_home},
    {"OSSavesDone_ReadyToRelease", returns_void},
};

rl_fn rl_wiiu_coreinit_find(const char *name)
{
    rl_fn t = rl_wiiu_threads_find(name);
    if (!t)
        t = rl_wiiu_gx2_find(name);
    if (!t)
        t = rl_wiiu_ax_find(name);
    if (!t)
        t = rl_wiiu_sys_find(name);
    if (t)
        return t;
    for (size_t i = 0; i < sizeof g_fns / sizeof *g_fns; i++)
        if (strcmp(g_fns[i].name, name) == 0)
            return g_fns[i].fn;
    return NULL;
}

/** @brief The heaps the loader hands `__preinit_user`, and the default heap. */
int rl_wiiu_coreinit_init(rl_ctx *c, uint8_t *mem)
{
    memset(g_heaps, 0, sizeof g_heaps);
    g_nheaps = 0;
    /* MEM1, the foreground bucket and MEM2, as the console lays them out. */
    uint32_t mem1 = heap_new(0xF4000000u, 0x02000000u);
    uint32_t fg = heap_new(0xE0000000u, RL_WIIU_FG_SIZE);
    uint32_t mem2 = heap_new(0x20000000u, 0x04000000u);
    if (!mem1 || !fg || !mem2)
        return -1;
    g_default_heap = mem2;
    g_mem1_heap = mem1;
    g_mem2_heap = mem2;
    g_fg_heap = fg;
    /* The three handles __preinit_user reads, at the top of the system page. */
    rl_wiiu_st32(mem, SYS_BASE + SYS_SIZE - 12, mem1);
    rl_wiiu_st32(mem, SYS_BASE + SYS_SIZE - 8, fg);
    rl_wiiu_st32(mem, SYS_BASE + SYS_SIZE - 4, mem2);
    return rl_wiiu_threads_init(c, mem, THREAD_AT, 0x30000000u, 0x100000u, SYSINFO_AT);
}
