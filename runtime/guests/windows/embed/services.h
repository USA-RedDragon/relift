/* Win32 and CRT imports the runtime provides itself, on guest memory only.
 * One host thread runs an instance at a time (the registry returns BUSY to
 * racing callers), so a lock held by another thread can never be released
 * while this one waits: that is a deadlock and faults instead of blocking.
 * The thread block's TEB keeps LastErrorValue at 0x68 and errno at 0x6c. */
#include <stdio.h>
#include <time.h>

#include "core/embed/heap.h"
enum { TEB_ERROR = 0x68, TEB_ERRNO = 0x6c };

static uint64_t svc_arg(rl_ctx *c, uint8_t *mem, unsigned i)
{
    static const unsigned regs[] = {1, 2, 8, 9};
    if (i < 4)
        return c->r[regs[i]];
    uint64_t a = c->r[4] + 8 + 8 * i;
    return embed_access(c, a, 8, 0, 8) ? rl_ld64(mem, a) : 0;
}
#define A(i) svc_arg(c, mem, i)
#define SVC(name) static void name(rl_ctx *c, uint8_t *mem)
#define RET(v) (c->r[0] = (uint64_t)(v))
#define CHECK(a, n, w) if ((n) && !embed_access(c, (a), (n), (w), 1)) return

static _Thread_local uint32_t win_thread_id;
static uint32_t reserve_thread_id(void)
{
    static uint32_t next;
    return __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED) * 4 + 4;
}
static uint32_t svc_thread_id(void)
{
    if (!win_thread_id)
        win_thread_id = reserve_thread_id();
    return win_thread_id;
}

static void set_error(rl_ctx *c, uint8_t *mem, uint32_t e) { rl_st32(mem, c->gs_base + TEB_ERROR, e); }

static uint64_t heap_zeroed(rl_ctx *c, uint64_t n)
{
    uint64_t p = heap_alloc(c->thread->image, n);
    if (p)
        memset(c->thread->image->mem + p, 0, n);
    else
        rl_st32(c->thread->image->mem, c->gs_base + TEB_ERRNO, 12);
    return p;
}

/* Runs a guest function to completion below the caller's frame. */
static uint64_t guest_call(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t a0, uint64_t a1)
{
    uint64_t sp = ((c->r[4] - 512) & ~UINT64_C(15)) - 8;
    if (!embed_access(c, sp - 4096, 4096 + 48, 1, 8))
        return 0;
    rl_ctx *n = malloc(sizeof *n);
    if (!n) {
        embed_fault(c, RESOURCE);
        return 0;
    }
    *n = *c;
    n->pend.kind = RL_PEND_NONE;
    n->r[4] = sp;
    n->r[1] = a0;
    n->r[2] = a1;
    rl_st64(mem, sp, COOKIE);
    int rc = execute(n, pc);
    uint64_t r = n->r[0];
    free(n);
    if (rc)
        embed_fault(c, rc);
    return r;
}

static size_t guest_strlen(rl_ctx *c, uint8_t *mem, uint64_t s, size_t max)
{
    size_t n = 0;
    while (n < max && embed_access(c, s + n, 1, 0, 1) && mem[s + n])
        ++n;
    return n;
}

SVC(svc_crt_malloc) { RET(heap_alloc(c->thread->image, A(0))); }
SVC(svc_crt_calloc)
{
    uint64_t n = A(0), m = A(1);
    RET(m && n > UINT64_MAX / m ? 0 : heap_zeroed(c, n * m));
}
SVC(svc_crt_free) { heap_free(c, A(0)); }
SVC(svc_crt_realloc)
{
    uint64_t p = A(0), n = A(1);
    unsigned b;
    if (!p) {
        RET(heap_alloc(c->thread->image, n));
        return;
    }
    if (!heap_block(c, p, &b))
        return;
    if (n + 16 <= (UINT64_C(1) << b)) {
        RET(p);
        return;
    }
    uint64_t q = heap_alloc(c->thread->image, n);
    if (q) {
        memcpy(mem + q, mem + p, (UINT64_C(1) << b) - 16);
        heap_free(c, p);
    }
    RET(q);
}
SVC(svc_crt__callnewh) { RET(0); }
SVC(svc_crt_memcpy)
{
    uint64_t d = A(0), s = A(1), n = A(2);
    CHECK(d, n, 1);
    CHECK(s, n, 0);
    if (n)
        memmove(mem + d, mem + s, n);
    RET(d);
}
SVC(svc_crt_memmove) { svc_crt_memcpy(c, mem); }
SVC(svc_crt_memset)
{
    uint64_t d = A(0), n = A(2);
    CHECK(d, n, 1);
    if (n)
        memset(mem + d, (int)A(1), n);
    RET(d);
}
SVC(svc_crt_memcmp)
{
    uint64_t a = A(0), b = A(1), n = A(2);
    CHECK(a, n, 0);
    CHECK(b, n, 0);
    RET((int64_t)(n ? memcmp(mem + a, mem + b, n) : 0));
}
SVC(svc_crt_memchr)
{
    uint64_t s = A(0), n = A(2);
    CHECK(s, n, 0);
    const uint8_t *p = n ? memchr(mem + s, (int)(uint8_t)A(1), n) : NULL;
    RET(p ? (uint64_t)(p - mem) : 0);
}
SVC(svc_crt_strlen) { RET(guest_strlen(c, mem, A(0), SIZE_MAX)); }
SVC(svc_crt_strchr)
{
    uint64_t s = A(0);
    uint8_t ch = (uint8_t)A(1);
    size_t n = guest_strlen(c, mem, s, SIZE_MAX);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    const uint8_t *p = memchr(mem + s, ch, n + 1);
    RET(p ? (uint64_t)(p - mem) : 0);
}
SVC(svc_crt_strncmp)
{
    uint64_t a = A(0), b = A(1), n = A(2);
    for (uint64_t i = 0; i < n; ++i) {
        CHECK(a + i, 1, 0);
        CHECK(b + i, 1, 0);
        uint8_t x = mem[a + i], y = mem[b + i];
        if (x != y) {
            RET((int64_t)(x < y ? -1 : 1));
            return;
        }
        if (!x)
            break;
    }
    RET(0);
}
SVC(svc_crt_strcmp)
{
    c->r[8] = UINT64_MAX;
    svc_crt_strncmp(c, mem);
}
SVC(svc_crt__errno) { RET(c->gs_base + TEB_ERRNO); }
SVC(svc_crt__initterm)
{
    uint64_t p = A(0), end = A(1);
    for (; p < end && c->pend.kind == RL_PEND_NONE; p += 8) {
        CHECK(p, 8, 0);
        uint64_t fn = rl_ld64(mem, p);
        if (fn)
            guest_call(c, mem, fn, 0, 0);
    }
}
SVC(svc_crt__initterm_e)
{
    uint64_t p = A(0), end = A(1), r = 0;
    for (; p < end && !r && c->pend.kind == RL_PEND_NONE; p += 8) {
        CHECK(p, 8, 0);
        uint64_t fn = rl_ld64(mem, p);
        if (fn)
            r = (uint32_t)guest_call(c, mem, fn, 0, 0);
    }
    RET(r);
}
/* _onexit_table_t: first, last, end. */
SVC(svc_crt__initialize_onexit_table)
{
    uint64_t t = A(0);
    CHECK(t, 24, 1);
    memset(mem + t, 0, 24);
    RET(0);
}
SVC(svc_crt__register_onexit_function)
{
    uint64_t t = A(0), fn = A(1);
    CHECK(t, 24, 1);
    uint64_t first = rl_ld64(mem, t), last = rl_ld64(mem, t + 8), end = rl_ld64(mem, t + 16);
    if (last == end) {
        uint64_t n = first ? (end - first) / 8 : 0, grown = heap_alloc(c->thread->image, 8 * (n * 2 + 4));
        if (!grown) {
            RET(-1);
            return;
        }
        CHECK(first, 8 * n, 0);
        memcpy(mem + grown, mem + first, 8 * n);
        heap_free(c, first);
        first = grown;
        last = grown + 8 * n;
        end = grown + 8 * (n * 2 + 4);
    }
    rl_st64(mem, last, fn);
    rl_st64(mem, t, first);
    rl_st64(mem, t + 8, last + 8);
    rl_st64(mem, t + 16, end);
    RET(0);
}
SVC(svc_crt__execute_onexit_table)
{
    uint64_t t = A(0);
    CHECK(t, 24, 1);
    uint64_t first = rl_ld64(mem, t), last = rl_ld64(mem, t + 8);
    memset(mem + t, 0, 24);
    for (uint64_t p = last; p > first && c->pend.kind == RL_PEND_NONE; p -= 8)
        guest_call(c, mem, rl_ld64(mem, p - 8), 0, 0);
    heap_free(c, first);
    RET(0);
}
SVC(svc_crt__cexit) {}
SVC(svc_crt__seh_filter_dll) { RET(0); }
SVC(svc_crt__configure_narrow_argv) { RET(0); }
SVC(svc_crt__initialize_narrow_environment) { RET(0); }
SVC(svc_crt_getenv) { RET(0); }
SVC(svc_crt_ceilf)
{
    uint32_t u = (uint32_t)c->xmm[0];
    float f;
    memcpy(&f, &u, 4);
    f = __builtin_ceilf(f);
    memcpy(&u, &f, 4);
    c->xmm[0] = u;
}
SVC(svc_crt_abort) { embed_fault(c, GUEST); }
SVC(svc_crt_terminate) { embed_fault(c, GUEST); }
SVC(svc_crt__invalid_parameter_noinfo) { embed_fault(c, GUEST); }
SVC(svc_crt__invalid_parameter_noinfo_noreturn) { embed_fault(c, GUEST); }

enum { PROCESS_HEAP = 0x7ff00000 };
SVC(svc_kernel32_GetProcessHeap) { RET(PROCESS_HEAP); }
/* Separate handle ownership even though all heaps use the image arena.
 * Keep allocation lengths outside guest memory for checked resize/copy. */
static struct win_heap *win_heap(rl_ctx *c, uint64_t handle)
{
    uint64_t id = handle - PROCESS_HEAP;
    embed_image *im = c->thread->image;
    if (id < COUNT(im->heaps) && (!id || im->heaps[id].live))
        return &im->heaps[id];
    return NULL;
}
static struct win_block **win_block(struct win_heap *h, uint64_t addr)
{
    if (!h || !addr)
        return NULL;
    struct win_block **b = &h->blocks;
    while (*b && (*b)->addr != addr)
        b = &(*b)->next;
    return *b ? b : NULL;
}
SVC(svc_kernel32_HeapCreate)
{
    embed_image *im = c->thread->image;
    uint64_t limit = A(2) ? A(2) : EMBED_HEAP;
    if (!(A(0) & ~UINT64_C(1)) && A(1) <= limit && limit <= EMBED_HEAP) {
        for (unsigned i = 1; i < COUNT(im->heaps); ++i) {
            if (!im->heaps[i].live) {
                im->heaps[i] = (struct win_heap){.live = 1, .maximum = limit};
                RET(PROCESS_HEAP + i);
                return;
            }
        }
    }
    set_error(c, mem, 8);
    RET(0);
}
static void win_remove(rl_ctx *c, struct win_heap *h, struct win_block **link)
{
    struct win_block *b = *link;
    *link = b->next;
    h->used -= b->size;
    heap_free(c, b->addr);
    free(b);
}
SVC(svc_kernel32_HeapDestroy)
{
    struct win_heap *h = win_heap(c, A(0));
    if (!h || A(0) == PROCESS_HEAP) {
        set_error(c, mem, 6);
        RET(0);
        return;
    }
    while (h->blocks)
        win_remove(c, h, &h->blocks);
    h->live = 0;
    RET(1);
}
static void win_allocate(rl_ctx *c, struct win_heap *h, uint64_t n, int zero)
{
    RET(0);
    if (!h || (h->maximum && n > h->maximum - h->used))
        return;
    struct win_block *b = malloc(sizeof *b);
    if (!b)
        return;
    uint64_t addr = zero ? heap_zeroed(c, n) : heap_alloc(c->thread->image, n);
    if (!addr) {
        free(b);
        return;
    }
    *b = (struct win_block){addr, n, h->blocks};
    h->blocks = b;
    h->used += n;
    RET(addr);
}
SVC(svc_kernel32_HeapAlloc) { win_allocate(c, win_heap(c, A(0)), A(2), A(1) & 8); }
SVC(svc_kernel32_LocalAlloc)
{
    /* Fixed allocations are process-heap pointers. Movable handles would
     * require LocalLock/LocalUnlock, so reject them rather than aliasing. */
    if ((uint32_t)A(0) & ~0x40u) {
        set_error(c, mem, 87);
        RET(0);
        return;
    }
    win_allocate(c, win_heap(c, PROCESS_HEAP), A(1), A(0) & 0x40);
    if (!c->r[0])
        set_error(c, mem, 8);
}
static void win_format_message(rl_ctx *c, uint8_t *mem, int wide)
{
    uint32_t flags = (uint32_t)A(0), id = (uint32_t)A(2), lang = (uint32_t)A(3);
    uint64_t out = A(4);
    uint32_t size = (uint32_t)A(5);
    RET(0);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    if ((flags & ~0x300u) != 0x1000u || !out) {
        set_error(c, mem, 87);
        return;
    }
    if (lang && lang != 0x409) {
        set_error(c, mem, 1815);
        return;
    }
    const char *text;
    switch (id) {
    case 2: text = "The system cannot find the file specified.\r\n"; break;
    case 3: text = "The system cannot find the path specified.\r\n"; break;
    case 5: text = "Access is denied.\r\n"; break;
    case 87: text = "The parameter is incorrect.\r\n"; break;
    case 126: text = "The specified module could not be found.\r\n"; break;
    case 127: text = "The specified procedure could not be found.\r\n"; break;
    default: set_error(c, mem, 317); return;
    }
    size_t n = strlen(text);
    unsigned unit = wide ? 2 : 1;
    uint64_t slot = 0;
    if (flags & 0x100) {
        CHECK(out, 8, 1);
        slot = out;
        uint64_t capacity = size > n ? size : n + 1;
        win_allocate(c, win_heap(c, PROCESS_HEAP), capacity * unit, 0);
        out = c->r[0];
        RET(0);
        if (!out) {
            set_error(c, mem, 8);
            return;
        }
    } else if (size <= n) {
        set_error(c, mem, 122);
        return;
    }
    CHECK(out, (n + 1) * unit, 1);
    if (wide) {
        for (size_t i = 0; i <= n; ++i)
            rl_st16(mem, out + 2 * i, (uint8_t)text[i]);
    } else {
        memcpy(mem + out, text, n + 1);
    }
    if (slot)
        rl_st64(mem, slot, out);
    RET(n);
}
SVC(svc_kernel32_FormatMessageA) { win_format_message(c, mem, 0); }
SVC(svc_kernel32_FormatMessageW) { win_format_message(c, mem, 1); }
SVC(svc_kernel32_LocalFree)
{
    struct win_heap *h = win_heap(c, PROCESS_HEAP);
    struct win_block **b = win_block(h, A(0));
    if (b)
        win_remove(c, h, b);
    else if (A(0))
        set_error(c, mem, 6);
    RET(b ? 0 : A(0));
}
SVC(svc_kernel32_HeapFree)
{
    struct win_heap *h = win_heap(c, A(0));
    struct win_block **b = win_block(h, A(2));
    if (b)
        win_remove(c, h, b);
    RET(b != NULL);
}
SVC(svc_kernel32_HeapSize)
{
    struct win_block **b = win_block(win_heap(c, A(0)), A(2));
    RET(b ? (*b)->size : UINT64_MAX);
}
SVC(svc_kernel32_HeapReAlloc)
{
    struct win_heap *h = win_heap(c, A(0));
    struct win_block **link = win_block(h, A(2));
    uint64_t n = A(3);
    RET(0);
    if (!link)
        return;
    struct win_block *b = *link;
    if (h->maximum && n > h->maximum - (h->used - b->size))
        return;
    if (n > b->size) {
        if (A(1) & 16)
            return;
        uint64_t p = heap_alloc(c->thread->image, n);
        if (!p)
            return;
        memcpy(mem + p, mem + b->addr, b->size);
        if (A(1) & 8)
            memset(mem + p + b->size, 0, n - b->size);
        heap_free(c, b->addr);
        b->addr = p;
    }
    h->used = h->used - b->size + n;
    b->size = n;
    RET(b->addr);
}
/* Win32 guarantees at least 64 dynamic slots. The instance serializes
 * activations; thread attachment clears the row when a slot is reused. */
SVC(svc_kernel32_TlsAlloc)
{
    embed_image *im = c->thread->image;
    for (unsigned i = 0; i < 64; ++i) {
        uint64_t bit = UINT64_C(1) << i;
        if (!(im->tls_used & bit)) {
            im->tls_used |= bit;
            for (unsigned j = 0; j < MAX_THREADS; ++j)
                im->tls_values[j][i] = 0;
            RET(i);
            return;
        }
    }
    set_error(c, mem, 8);
    RET(UINT32_MAX);
}

static int tls_valid(rl_ctx *c, uint8_t *mem, uint32_t key)
{
    if (key < 64 && (c->thread->image->tls_used & (UINT64_C(1) << key)))
        return 1;
    set_error(c, mem, 87);
    return 0;
}

SVC(svc_kernel32_TlsFree)
{
    uint32_t key = (uint32_t)A(0);
    int valid = tls_valid(c, mem, key);
    if (valid)
        c->thread->image->tls_used &= ~(UINT64_C(1) << key);
    RET(valid);
}

static uint64_t *tls_value(rl_ctx *c, uint8_t *mem, uint32_t key)
{
    embed_image *im = c->thread->image;
    size_t row = (c->thread->tp - im->end) / TLS_STRIDE_FOR(c->thread->tls_size);
    return tls_valid(c, mem, key) ? &im->tls_values[row][key] : NULL;
}

SVC(svc_kernel32_TlsGetValue)
{
    uint64_t *v = tls_value(c, mem, (uint32_t)A(0));
    if (v)
        set_error(c, mem, 0);
    RET(v ? *v : 0);
}

SVC(svc_kernel32_TlsSetValue)
{
    uint64_t *v = tls_value(c, mem, (uint32_t)A(0));
    if (v)
        *v = A(1);
    RET(v != NULL);
}

/* No fiber switching is exposed. Each attached thread owns one fiber. */
SVC(svc_kernel32_FlsAlloc)
{
    embed_image *im = c->thread->image;
    for (unsigned i = 1; i < COUNT(im->fls_used); ++i) {
        if (!im->fls_used[i]) {
            im->fls_used[i] = 1;
            im->fls_callbacks[i] = A(0);
            RET(i);
            return;
        }
    }
    set_error(c, mem, 8);
    RET(UINT32_MAX);
}

static uint64_t *fls_value(rl_ctx *c, uint8_t *mem, uint32_t key)
{
    embed_image *im = c->thread->image;
    if (key >= COUNT(im->fls_used) || !im->fls_used[key]) {
        set_error(c, mem, 87);
        return NULL;
    }
    size_t row = (c->thread->tp - im->end) / TLS_STRIDE_FOR(c->thread->tls_size);
    return &im->fls_values[row][key];
}

SVC(svc_kernel32_FlsGetValue)
{
    uint64_t *v = fls_value(c, mem, (uint32_t)A(0));
    if (v)
        set_error(c, mem, 0);
    RET(v ? *v : 0);
}

SVC(svc_kernel32_FlsSetValue)
{
    uint64_t *v = fls_value(c, mem, (uint32_t)A(0));
    if (v)
        *v = A(1);
    RET(v != NULL);
}

SVC(svc_kernel32_FlsFree)
{
    embed_image *im = c->thread->image;
    uint32_t key = (uint32_t)A(0);
    if (!fls_value(c, mem, key)) {
        RET(0);
        return;
    }
    uint64_t cb = im->fls_callbacks[key];
    im->fls_used[key] = 0;
    im->fls_callbacks[key] = 0;
    uint64_t values[MAX_THREADS];
    for (unsigned i = 0; i < MAX_THREADS; ++i) {
        values[i] = im->fls_values[i][key];
        im->fls_values[i][key] = 0;
    }
    for (unsigned i = 0; cb && i < MAX_THREADS && c->pend.kind == RL_PEND_NONE; ++i)
        if (values[i])
            guest_call(c, mem, cb, values[i], 0);
    RET(1);
}

SVC(svc_kernel32_GetLastError) { RET(rl_ld32(mem, c->gs_base + TEB_ERROR)); }
SVC(svc_kernel32_SetLastError) { set_error(c, mem, (uint32_t)A(0)); }
/* Loader startup workers cannot execute their first guest instruction
 * until the loading thread leaves DllMain. Other scheduling modes are
 * not supported by the synchronous embedding API. */
static void *win_loader_worker(void *opaque);
SVC(svc_kernel32_CreateThread)
{
    embed_image *im = c->thread->image;
    uint64_t pc = A(2), id = A(5);
    if (id) {
        CHECK(id, 4, 1);
    }
    if (!im->loading || A(0) || A(1) > STACK || A(4) || !pc || im->nworkers == COUNT(im->workers)) {
        set_error(c, mem, 50);
        RET(0);
        return;
    }
    struct win_worker *job = &im->workers[im->nworkers];
    job->owner = im->loading;
    job->pc = pc;
    job->arg = A(3);
    job->id = reserve_thread_id();
    if (pthread_mutex_init(&job->start, NULL)) {
        set_error(c, mem, 8);
        RET(0);
        return;
    }
    pthread_mutex_lock(&job->start);
    if (pthread_create(&job->thread, NULL, win_loader_worker, job)) {
        pthread_mutex_unlock(&job->start);
        pthread_mutex_destroy(&job->start);
        set_error(c, mem, 8);
        RET(0);
        return;
    }
    ++im->nworkers;
    if (id)
        rl_st32(mem, id, job->id);
    RET(0x7ff40000 + im->nworkers);
}
SVC(svc_kernel32_GetCurrentThreadId) { RET(svc_thread_id()); }
SVC(svc_kernel32_GetCurrentProcessId) { RET(4); }
SVC(svc_kernel32_GetCurrentProcess) { RET(UINT64_MAX); }
SVC(svc_kernel32_IsDebuggerPresent) { RET(0); }
SVC(svc_kernel32_OutputDebugStringA) {}

/* RTL_CRITICAL_SECTION: LockCount +8, RecursionCount +12, OwningThread +16, SpinCount +32. */
SVC(svc_kernel32_InitializeCriticalSectionAndSpinCount)
{
    uint64_t cs = A(0);
    CHECK(cs, 40, 1);
    memset(mem + cs, 0, 40);
    rl_st32(mem, cs + 8, UINT32_MAX);
    rl_st64(mem, cs + 32, (uint32_t)A(1));
    RET(1);
}
SVC(svc_kernel32_InitializeCriticalSection) { svc_kernel32_InitializeCriticalSectionAndSpinCount(c, mem); }
/* The cookie is private to one image, even on a shared host thread. */
SVC(svc_kernel32_EncodePointer)
{
    embed_image *im = c->thread->image;
    if (!im->pointer_cookie) {
        uint64_t key = 0;
        FILE *rng = fopen("/dev/urandom", "rb");
        int ok = rng && fread(&key, sizeof key, 1, rng) == 1;
        if (rng)
            fclose(rng);
        if (!ok || !key) {
            embed_fault(c, GUEST);
            return;
        }
        im->pointer_cookie = key;
    }
    RET(A(0) ^ im->pointer_cookie);
}
SVC(svc_kernel32_DecodePointer) { svc_kernel32_EncodePointer(c, mem); }
SVC(svc_kernel32_InitializeCriticalSectionEx)
{
    /* CRITICAL_SECTION_NO_DEBUG_INFO is the only documented option. */
    if ((uint32_t)A(2) & ~UINT32_C(0x01000000)) {
        set_error(c, mem, 87);
        RET(0);
        return;
    }
    svc_kernel32_InitializeCriticalSectionAndSpinCount(c, mem);
}
SVC(svc_kernel32_InitializeSRWLock)
{
    uint64_t p = A(0);
    CHECK(p, 8, 1);
    rl_st64(mem, p, 0);
}
SVC(svc_kernel32_InitializeConditionVariable) { svc_kernel32_InitializeSRWLock(c, mem); }
static int cs_take(rl_ctx *c, uint8_t *mem, uint64_t cs, int fault)
{
    if (!embed_access(c, cs, 40, 1, 8))
        return 0;
    uint64_t owner = rl_ld64(mem, cs + 16);
    if (owner && owner != svc_thread_id()) {
        if (fault)
            embed_fault(c, BUSY);
        return 0;
    }
    rl_st64(mem, cs + 16, svc_thread_id());
    rl_st32(mem, cs + 12, rl_ld32(mem, cs + 12) + 1);
    rl_st32(mem, cs + 8, rl_ld32(mem, cs + 8) + 1);
    return 1;
}
SVC(svc_kernel32_EnterCriticalSection) { cs_take(c, mem, A(0), 1); }
SVC(svc_kernel32_TryEnterCriticalSection) { RET(cs_take(c, mem, A(0), 0)); }
SVC(svc_kernel32_LeaveCriticalSection)
{
    uint64_t cs = A(0);
    CHECK(cs, 40, 1);
    if (rl_ld64(mem, cs + 16) != svc_thread_id() || !rl_ld32(mem, cs + 12)) {
        embed_fault(c, GUEST);
        return;
    }
    rl_st32(mem, cs + 8, rl_ld32(mem, cs + 8) - 1);
    if (!(rl_ld32(mem, cs + 12) - 1))
        rl_st64(mem, cs + 16, 0);
    rl_st32(mem, cs + 12, rl_ld32(mem, cs + 12) - 1);
}
SVC(svc_kernel32_DeleteCriticalSection)
{
    uint64_t cs = A(0);
    CHECK(cs, 40, 1);
    memset(mem + cs, 0, 40);
}

/* SRWLOCK word: bit 0 exclusive, shared holders counted in steps of 2. */
static int srw_take(rl_ctx *c, uint8_t *mem, uint64_t l, int exclusive, int fault)
{
    if (!embed_access(c, l, 8, 1, 8))
        return 0;
    uint64_t v = rl_ld64(mem, l);
    if (exclusive ? v != 0 : (v & 1)) {
        if (fault)
            embed_fault(c, BUSY);
        return 0;
    }
    rl_st64(mem, l, exclusive ? 1 : v + 2);
    return 1;
}
static void srw_drop(rl_ctx *c, uint8_t *mem, uint64_t l, int exclusive)
{
    if (!embed_access(c, l, 8, 1, 8))
        return;
    uint64_t v = rl_ld64(mem, l);
    if (exclusive ? v != 1 : (v & 1) || v < 2) {
        embed_fault(c, GUEST);
        return;
    }
    rl_st64(mem, l, exclusive ? 0 : v - 2);
}
SVC(svc_kernel32_AcquireSRWLockExclusive) { srw_take(c, mem, A(0), 1, 1); }
SVC(svc_kernel32_AcquireSRWLockShared) { srw_take(c, mem, A(0), 0, 1); }
SVC(svc_kernel32_TryAcquireSRWLockExclusive) { RET(srw_take(c, mem, A(0), 1, 0)); }
SVC(svc_kernel32_TryAcquireSRWLockShared) { RET(srw_take(c, mem, A(0), 0, 0)); }
SVC(svc_kernel32_ReleaseSRWLockExclusive) { srw_drop(c, mem, A(0), 1); }
SVC(svc_kernel32_ReleaseSRWLockShared) { srw_drop(c, mem, A(0), 0); }
SVC(svc_kernel32_InitializeSListHead)
{
    uint64_t h = A(0);
    CHECK(h, 16, 1);
    memset(mem + h, 0, 16);
}

/* The registry serializes guest access. Win64's SLIST_HEADER packs a
 * depth plus 48-bit sequence, then four reserved bits and the address. */
SVC(svc_kernel32_InterlockedFlushSList)
{
    uint64_t h = A(0);
    CHECK(h, 16, 1);
    uint64_t link = rl_ld64(mem, h + 8);
    uint64_t first = link & ~UINT64_C(15);
    if (first) {
        uint64_t seq = rl_ld64(mem, h) >> 16;
        rl_st64(mem, h, (seq + 1) << 16);
        rl_st64(mem, h + 8, link & 15);
    }
    RET(first);
}

/* INIT_ONCE word: 0 new, 1 running, context | 2 done. */
SVC(svc_kernel32_InitOnceBeginInitialize)
{
    uint64_t o = A(0), flags = A(1), pending = A(2), ctx = A(3);
    CHECK(o, 8, 1);
    CHECK(pending, 4, 1);
    uint64_t v = rl_ld64(mem, o);
    if (v == 1 || (flags & ~UINT64_C(3))) {
        embed_fault(c, v == 1 ? BUSY : GUEST);
        return;
    }
    if (v & 2) {
        rl_st32(mem, pending, 0);
        if (ctx) {
            CHECK(ctx, 8, 1);
            rl_st64(mem, ctx, v & ~UINT64_C(3));
        }
    } else if (flags & 2) {
        rl_st32(mem, pending, 1);
    } else {
        rl_st64(mem, o, 1);
        rl_st32(mem, pending, 1);
    }
    RET(1);
}
SVC(svc_kernel32_InitOnceComplete)
{
    uint64_t o = A(0), flags = A(1), ctx = A(2);
    CHECK(o, 8, 1);
    if (rl_ld64(mem, o) != 1 || (ctx & 3)) {
        embed_fault(c, GUEST);
        return;
    }
    rl_st64(mem, o, flags & 4 ? 0 : ctx | 2);
    RET(1);
}

SVC(svc_kernel32_QueryPerformanceFrequency)
{
    uint64_t p = A(0);
    CHECK(p, 8, 1);
    rl_st64(mem, p, 1000000000);
    RET(1);
}
SVC(svc_kernel32_QueryPerformanceCounter)
{
    uint64_t p = A(0);
    CHECK(p, 8, 1);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    rl_st64(mem, p, (uint64_t)ts.tv_sec * 1000000000 + (uint64_t)ts.tv_nsec);
    RET(1);
}
SVC(svc_kernel32_lstrcmpA) { svc_crt_strcmp(c, mem); }
SVC(svc_kernel32_FileTimeToSystemTime)
{
    uint64_t src = A(0), dst = A(1);
    CHECK(src, 8, 0);
    CHECK(dst, 16, 1);
    uint64_t ticks = rl_ld64(mem, src);
    time_t seconds = (int64_t)(ticks / 10000000) - INT64_C(11644473600);
    struct tm utc;
    if (ticks > INT64_MAX || !gmtime_r(&seconds, &utc)) {
        set_error(c, mem, 87);
        RET(0);
        return;
    }
    rl_st16(mem, dst, utc.tm_year + 1900);
    rl_st16(mem, dst + 2, utc.tm_mon + 1);
    rl_st16(mem, dst + 4, utc.tm_wday);
    rl_st16(mem, dst + 6, utc.tm_mday);
    rl_st16(mem, dst + 8, utc.tm_hour);
    rl_st16(mem, dst + 10, utc.tm_min);
    rl_st16(mem, dst + 12, utc.tm_sec);
    rl_st16(mem, dst + 14, ticks / 10000 % 1000);
    RET(1);
}
SVC(svc_kernel32_GetSystemTimeAsFileTime)
{
    uint64_t p = A(0);
    CHECK(p, 8, 1);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    rl_st64(mem, p, ((uint64_t)ts.tv_sec + UINT64_C(11644473600)) * 10000000 + (uint64_t)ts.tv_nsec / 100);
}
/* SSE, SSE2, SSE3 and cmpxchg16b, which every lifted x64 path assumes. */
SVC(svc_kernel32_IsProcessorFeaturePresent)
{
    uint64_t f = A(0);
    RET(f == 6 || f == 10 || f == 13 || f == 14);
}
SVC(svc_kernel32_ExitThread)
{
    c->thread->exit_code = (uint32_t)A(0);
    embed_fault(c, THREAD_EXIT);
}
SVC(svc_kernel32_DisableThreadLibraryCalls) { RET(1); }

/* The Vulkan loader, when the product forwards Vulkan (vk.h), is a module
 * whose procedures are the guest thunks; no other library loads. */
enum { VK_MODULE = 0x7ff10000 };
#ifdef EMBED_WANT_VULKAN
static uint64_t vk_module_proc(rl_ctx *c, uint8_t *mem, uint64_t name);
#endif
/* kernel32, kernelbase and the api-ms-win-core sets are one module whose
 * procedures are the kernel32 services above (service_gate, imports.h). */
enum { SYSTEM_MODULE = 0x7ff20000 };
static uint64_t service_gate(const char *key);
static int system_module(rl_ctx *c, uint8_t *mem, uint64_t name, int wide)
{
    static const char *const names[] = {"kernel32.dll", "kernelbase.dll", "api-ms-win-core-", "kernel32", "kernelbase"};
    char got[64];
    size_t n = 0, unit = wide ? 2 : 1;
    for (; n < sizeof got - 1; ++n) {
        if (!embed_access(c, name + n * unit, unit, 0, 1))
            return 0;
        uint16_t ch = wide ? rl_ld16(mem, name + 2 * n) : mem[name + n];
        if (!ch || ch > 0x7f)
            break;
        got[n] = (char)(ch | (ch >= 'A' && ch <= 'Z' ? 0x20 : 0));
    }
    got[n] = 0;
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        size_t len = strlen(names[i]);
        if (names[i][len - 1] == '-' ? !strncmp(got, names[i], len) : !strcmp(got, names[i]))
            return 1;
    }
    return 0;
}
/* Host-provided DLLs are pinned to the instance. Resolve only declared
 * imports; never pass guest strings to the dynamic linker. */
static uint64_t declared_module(const char *name);
static uint64_t declared_proc(uint64_t module, const char *name, size_t len);
/* Every lifted DLL of the process, root first, at its own fixed base. */
static const size_t pe_module_count = COUNT(pe_modules);
static uint64_t pe_root_base(void) { return pe_modules[0].base; }
static const char *pe_path(uint64_t base)
{
    for (size_t i = 0; i < COUNT(pe_modules); ++i)
        if (pe_modules[i].base == base)
            return pe_modules[i].path;
    return NULL;
}
static uint64_t pe_named(const char *part)
{
    for (size_t i = 0; i < COUNT(pe_modules); ++i) {
        const char *file = strrchr(pe_modules[i].path, '\\') + 1;
        const char *a = part, *b = file;
        while (*a && *b && (*a | 0x20) == (*b | 0x20))
            ++a, ++b;
        if (!*a && !*b)
            return pe_modules[i].base;
    }
    return 0;
}
/* Dependency handles have distinct identities; unknown exports still fail. */
enum { CRYPT_MODULE = 0x7ff40000 };
static const char *const crypto_modules[] = {"msasn1.dll", "cryptnet.dll", "cryptbase.dll", "wintrust.dll", "crypt32.dll", "shell32.dll"};
static uint64_t peer_module(rl_ctx *c, uint8_t *mem, uint64_t name, int wide)
{
    char part[128];
    size_t n = 0, unit = wide ? 2 : 1;
    for (size_t i = 0; i < 1024; ++i) {
        if (!embed_access(c, name + i * unit, unit, 0, 1))
            return 0;
        uint16_t ch = wide ? rl_ld16(mem, name + 2 * i) : mem[name + i];
        if (!ch) {
            part[n] = 0;
            for (size_t j = 0; j < COUNT(crypto_modules); ++j)
                if (!strcmp(part, crypto_modules[j]))
                    return CRYPT_MODULE + j;
            return pe_named(part) ?: declared_module(part);
        }
        if (ch == '/' || ch == '\\') {
            n = 0;
            continue;
        }
        if (n == sizeof part - 1 || ch > 127)
            return 0;
        part[n++] = (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
    }
    return 0;
}
static void load_library(rl_ctx *c, uint8_t *mem, int wide)
{
    static const char want[] = "vulkan-1.dll";
    uint64_t name = A(0);
    size_t unit = wide ? 2 : 1, n = 0;
    int match = 1;
    for (;; ++n) {
        CHECK(name + n * unit, unit, 0);
        uint16_t ch = wide ? rl_ld16(mem, name + 2 * n) : mem[name + n];
        if (!ch || n == 64)
            break;
        if (n >= sizeof want - 1 || (ch | 0x20) != (want[n] | 0x20))
            match = 0;
    }
#ifdef EMBED_WANT_VULKAN
    if (match && n == sizeof want - 1) {
        RET(VK_MODULE);
        return;
    }
#endif
    uint64_t peer = peer_module(c, mem, name, wide);
    if (!peer)
        set_error(c, mem, 126);
    RET(peer);
}
SVC(svc_kernel32_LoadLibraryA) { load_library(c, mem, 0); }
SVC(svc_kernel32_LoadLibraryW) { load_library(c, mem, 1); }
SVC(svc_kernel32_LoadLibraryExA) { load_library(c, mem, 0); }
SVC(svc_kernel32_LoadLibraryExW) { load_library(c, mem, 1); }
SVC(svc_kernel32_FreeLibrary)
{
    RET(A(0) == VK_MODULE || A(0) == SYSTEM_MODULE || A(0) - CRYPT_MODULE < COUNT(crypto_modules) ||
        pe_path(A(0)) || declared_proc(A(0), NULL, 0));
}

static void module_handle(rl_ctx *c, uint8_t *mem, int wide)
{
    uint64_t name = A(0);
    if (!name)
        RET(pe_root_base());
    else if (system_module(c, mem, name, wide))
        RET(SYSTEM_MODULE);
    else if (c->pend.kind == RL_PEND_NONE) {
        uint64_t peer = peer_module(c, mem, name, wide);
        if (!peer)
            set_error(c, mem, 126);
        RET(peer);
    }
}
SVC(svc_kernel32_GetModuleHandleW) { module_handle(c, mem, 1); }
SVC(svc_kernel32_GetModuleHandleA) { module_handle(c, mem, 0); }
/* GetModuleHandleEx: by name as GetModuleHandle, or with
 * FROM_ADDRESS (4) the module holding an address. Reference counts are not
 * kept: the instance owns the image until close. */
static uint64_t pe_image_at(uint64_t pc)
{
    for (size_t i = 0; i < COUNT(segments); ++i)
        if (pc >= segments[i].lo && pc < segments[i].hi)
            for (size_t m = 0; m < COUNT(pe_modules); ++m)
                if (pc - pe_modules[m].base < pe_modules[m].size)
                    return pe_modules[m].base;
    return 0;
}
/* The PE32+ exception directory holds sorted RUNTIME_FUNCTION triples.
 * Return the guest row itself, not a pointer into the host metadata. */
SVC(svc_kernel32_RtlLookupFunctionEntry)
{
    uint64_t pc = A(0), base = pe_image_at(pc), out = A(1);
    RET(0);
    if (!base)
        return;
    CHECK(out, 8, 1);
    rl_st64(mem, out, base);
    CHECK(base, 64, 0);
    uint64_t nt = base + rl_ld32(mem, base + 60);
    CHECK(nt, 168, 0);
    if (rl_ld32(mem, nt) != 0x4550 || rl_ld16(mem, nt + 24) != 0x20b || rl_ld32(mem, nt + 132) < 4)
        return;
    uint64_t rows = base + rl_ld32(mem, nt + 160);
    uint32_t bytes = rl_ld32(mem, nt + 164);
    if (!bytes || bytes % 12 || pe_image_at(rows) != base || pe_image_at(rows + bytes - 1) != base)
        return;
    CHECK(rows, bytes, 0);
    uint32_t lo = 0, hi = bytes / 12;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint64_t row = rows + 12 * mid;
        if (pc - base < rl_ld32(mem, row))
            hi = mid;
        else if (pc - base >= rl_ld32(mem, row + 4))
            lo = mid + 1;
        else {
            RET(row);
            return;
        }
    }
}
#include "exceptions.h"

SVC(svc_kernel32_RtlPcToFileHeader)
{
    uint64_t h = pe_image_at(A(0)), out = A(1);
    CHECK(out, 8, 1);
    rl_st64(mem, out, h);
    RET(h);
}
static void module_handle_ex(rl_ctx *c, uint8_t *mem, int wide)
{
    uint64_t flags = A(0), name = A(1), out = A(2);
    CHECK(out, 8, 1);
    uint64_t h = 0;
    if (flags & 4) {
        h = pe_image_at(name);
    } else if (!name)
        h = pe_root_base();
    else if (system_module(c, mem, name, wide))
        h = SYSTEM_MODULE;
    if (c->pend.kind != RL_PEND_NONE)
        return;
    rl_st64(mem, out, h);
    if (!h)
        set_error(c, mem, 126);
    RET(h != 0);
}
SVC(svc_kernel32_GetModuleHandleExA) { module_handle_ex(c, mem, 0); }
SVC(svc_kernel32_GetModuleHandleExW) { module_handle_ex(c, mem, 1); }

/* The DLL's own path is C:\relift\<its file name>; the system module is
 * C:\Windows\System32\kernel32.dll. A short buffer is filled, truncated
 * and terminated, with ERROR_INSUFFICIENT_BUFFER, as on Windows 10. */
/* An embedded image has no parent command line, console, or inherited
 * descriptors. Use the guest module path as argv[0], not the host's argv. */
static void command_line(rl_ctx *c, uint8_t *mem, unsigned wide)
{
    uint64_t *slot = &c->thread->image->command_line[wide];
    if (!*slot) {
        size_t len = strlen(module_file);
        uint64_t p = heap_zeroed(c, (len + 3) * (wide + 1));
        if (!p) {
            embed_fault(c, RESOURCE);
            return;
        }
        for (size_t i = 0; i < len + 2; ++i) {
            uint8_t ch = i && i <= len ? (uint8_t)module_file[i - 1] : '"';
            if (wide)
                rl_st16(mem, p + i * 2, ch);
            else
                mem[p + i] = ch;
        }
        *slot = p;
    }
    RET(*slot);
}
SVC(svc_kernel32_GetCommandLineA) { command_line(c, mem, 0); }
SVC(svc_kernel32_GetCommandLineW) { command_line(c, mem, 1); }
SVC(svc_kernel32_GetStartupInfoW)
{
    uint64_t p = A(0);
    CHECK(p, 104, 1);
    memset(mem + p, 0, 104);
    rl_st32(mem, p, 104);
}
SVC(svc_kernel32_GetStdHandle)
{
    uint32_t id = (uint32_t)A(0);
    if (id < (uint32_t)-12 || id > (uint32_t)-10) {
        set_error(c, mem, 6);
        RET(UINT64_MAX);
    } else {
        RET(0);
    }
}
/* Both default pages use the same UTF-8 conversion path as CP_ACP. */
/* Embedded products inherit no enumerable environment. In particular,
 * do not hand the caller's credentials to a DLL via its CRT startup. Each
 * query owns a distinct, double-NUL-terminated UTF-16 environment block. */
SVC(svc_kernel32_GetEnvironmentStringsW)
{
    uint64_t block = heap_zeroed(c, 4);
    if (!block)
        set_error(c, mem, 8);
    RET(block);
}
SVC(svc_kernel32_FreeEnvironmentStringsW)
{
    if (!A(0)) {
        set_error(c, mem, 87);
        RET(0);
        return;
    }
    heap_free(c, A(0));
    RET(c->pend.kind == RL_PEND_NONE);
}
SVC(svc_kernel32_GetLocaleInfoEx)
{
    uint64_t name = A(0), dst = A(2);
    uint32_t type = (uint32_t)A(1), lang = 0x409;
    int32_t capacity = (int32_t)A(3);
    RET(0);
    if (name) {
        char text[85];
        size_t i = 0;
        for (; i < sizeof text; ++i) {
            CHECK(name + 2 * i, 2, 0);
            uint16_t ch = rl_ld16(mem, name + 2 * i);
            if (ch > 127) goto invalid;
            text[i] = (char)(ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch);
            if (!ch) break;
        }
        if (i == sizeof text) goto invalid;
        if (!i) lang = 0x7f;
        else if (strcmp(text, "en-us") && strcmp(text, "!x-sys-default-locale")) goto invalid;
    }
    if (capacity < 0 || (capacity && !dst)) goto invalid;
    if ((type & ~0x80000000u) != 0x20000001u) {
        set_error(c, mem, 1004);
        return;
    }
    if (capacity == 1) {
        set_error(c, mem, 122);
        return;
    }
    if (capacity) {
        CHECK(dst, 4, 1);
        rl_st32(mem, dst, lang);
    }
    RET(2);
    return;
invalid:
    set_error(c, mem, 87);
}
SVC(svc_kernel32_GetACP) { RET(65001); }
SVC(svc_kernel32_GetOEMCP) { RET(65001); }

SVC(svc_shell32_SHGetFolderPathW)
{
    uint64_t dst = A(4);
    uint32_t folder = (uint32_t)A(1);
    const char *path = folder == 0x24 ? "C:\\Windows" : folder == 0x26 ? "C:\\Program Files" :
                       folder == 0x2a ? "C:\\Program Files (x86)" : NULL;
    RET(0x80070057u);
    if (!path || A(2) || (uint32_t)A(3) > 1 || !dst) return;
    size_t n = strlen(path) + 1;
    CHECK(dst, n * 2, 1);
    for (size_t i = 0; i < n; ++i) rl_st16(mem, dst + 2*i, path[i]);
    RET(0);
}
SVC(svc_kernel32_GetFullPathNameW)
{
    uint64_t src = A(0), dst = A(2), part = A(3);
    unsigned cap = (unsigned)A(1);
    uint16_t buf[1024];
    RET(0);
    size_t n = 0;
    for (; n < COUNT(buf); ++n) {
        CHECK(src + 2*n, 2, 0);
        buf[n] = rl_ld16(mem, src + 2*n);
        if (buf[n] == '/') buf[n] = '\\';
        if (!buf[n]) break;
    }
    if (n >= COUNT(buf) || n < 3 || (buf[0] | 32) != 'c' || buf[1] != ':' || buf[2] != '\\') {
        set_error(c, mem, 123);
        return;
    }
    size_t pos = 3;
    for (size_t at = 3; at < n;) {
        size_t start = at;
        while (at < n && buf[at] != '\\') ++at;
        size_t len = at - start;
        ++at;
        if (!len || (len == 1 && buf[start] == '.')) continue;
        if (len == 2 && buf[start] == '.' && buf[start + 1] == '.') {
            while (pos > 3 && buf[pos-1] != '\\') --pos;
            if (pos > 3) --pos;
            continue;
        }
        if (pos > 3) buf[pos++] = '\\';
        memmove(buf + pos, buf + start, len * 2);
        pos += len;
    }
    if (pos > 3 && n > pos && buf[n-1] == '\\') buf[pos++] = '\\';
    buf[pos] = 0;
    if (cap <= pos) { RET(pos + 1); return; }
    CHECK(dst, (pos + 1) * 2, 1);
    memcpy(mem + dst, buf, 2 * (pos + 1));
    if (part) {
        CHECK(part, 8, 1);
        size_t i = pos;
        while (i && buf[i-1] != '\\') --i;
        rl_st64(mem, part, i == pos ? 0 : dst + 2*i);
    }
    RET(pos);
}
SVC(svc_kernel32_GetSystemDirectoryW)
{
    static const char system[] = "C:\\Windows\\System32";
    if ((uint32_t)A(1) < sizeof system) {
        RET(sizeof system);
        return;
    }
    uint64_t dst = A(0);
    CHECK(dst, 2 * sizeof system, 1);
    for (size_t i = 0; i < sizeof system; ++i)
        rl_st16(mem, dst + i * 2, system[i]);
    RET(sizeof system - 1);
}

static void module_file_name(rl_ctx *c, uint8_t *mem, int wide)
{
    uint64_t h = A(0), buf = A(1), size = (uint32_t)A(2);
    const char *name = !h ? pe_path(pe_root_base()) : pe_path(h) ? pe_path(h)
                       : h == SYSTEM_MODULE     ? "C:\\Windows\\System32\\kernel32.dll"
                                                : NULL;
    if (!name) {
        set_error(c, mem, 126);
        RET(0);
        return;
    }
    uint64_t n = strlen(name), unit = wide ? 2 : 1;
    if (!size) {
        set_error(c, mem, 122);
        RET(0);
        return;
    }
    uint64_t copy = n < size ? n : size - 1;
    CHECK(buf, unit * (copy + 1), 1);
    for (uint64_t i = 0; i <= copy; ++i) {
        uint16_t ch = i < copy ? (uint8_t)name[i] : 0;
        if (wide)
            rl_st16(mem, buf + 2 * i, ch);
        else
            mem[buf + i] = (uint8_t)ch;
    }
    if (n >= size) {
        set_error(c, mem, 122);
        RET(size);
    } else
        RET(n);
}
SVC(svc_kernel32_GetModuleFileNameA) { module_file_name(c, mem, 0); }
SVC(svc_kernel32_GetModuleFileNameW) { module_file_name(c, mem, 1); }

SVC(svc_kernel32_GetProcAddress)
{
    uint64_t module = A(0), name = A(1);
#ifdef EMBED_WANT_VULKAN
    if (module == VK_MODULE && name >= 0x10000) {
        uint64_t pc = vk_module_proc(c, mem, name);
        if (pc || c->pend.kind != RL_PEND_NONE) {
            RET(pc);
            return;
        }
    }
#endif
    if ((module == CRYPT_MODULE + 4 || module == CRYPT_MODULE + 5) && name >= 0x10000) {
        char key[80] = "crypt32!";
        if (module == CRYPT_MODULE + 5) memcpy(key, "shell32!", 8);
        size_t n = guest_strlen(c, mem, name, sizeof key - 9);
        if (c->pend.kind != RL_PEND_NONE)
            return;
        memcpy(key + 8, mem + name, n);
        key[8 + n] = 0;
        uint64_t pc = service_gate(key);
        if (pc) {
            RET(pc);
            return;
        }
    }
    if (module == CRYPT_MODULE + 3 && name >= 0x10000) {
        size_t n = guest_strlen(c, mem, name, 64);
        if (c->pend.kind != RL_PEND_NONE)
            return;
        if (n == 14 && !memcmp(mem + name, "WinVerifyTrust", n)) {
            RET(service_gate("wintrust!WinVerifyTrust"));
            return;
        }
    }
    if (module == SYSTEM_MODULE && name >= 0x10000) {
        char key[96] = "kernel32!";
        size_t n = guest_strlen(c, mem, name, sizeof key - 10);
        if (c->pend.kind != RL_PEND_NONE)
            return;
        memcpy(key + 9, mem + name, n);
        key[9 + n] = 0;
        uint64_t pc = service_gate(key);
        if (pc) {
            RET(pc);
            return;
        }
    }
    if (pe_path(module) && name >= 0x10000) {
        size_t n = guest_strlen(c, mem, name, 256);
        if (c->pend.kind != RL_PEND_NONE)
            return;
        size_t at = 0;
        while (pe_modules[at].base != module)
            ++at;
        for (const embed_export *e = pe_exports; e->name; ++e)
            if (e->pc - module < pe_modules[at].size && strlen(e->name) == n && !memcmp(e->name, mem + name, n)) {
                RET(e->pc);
                return;
            }
    }
    if (name >= 0x10000 && declared_proc(module, NULL, 0)) {
        size_t n = guest_strlen(c, mem, name, 256);
        if (c->pend.kind != RL_PEND_NONE)
            return;
        uint64_t pc = declared_proc(module, (const char *)mem + name, n);
        if (pc) {
            RET(pc);
            return;
        }
    }
    set_error(c, mem, 127);
    RET(0);
}

/* Float math: xmm0 (and xmm1) in, xmm0 out, by the host libm. */
static float svc_f(rl_ctx *c, unsigned i) { uint32_t u = (uint32_t)c->xmm[i]; float f; memcpy(&f, &u, 4); return f; }
static double svc_d(rl_ctx *c, unsigned i) { uint64_t u = (uint64_t)c->xmm[i]; double d; memcpy(&d, &u, 8); return d; }
static void svc_rf(rl_ctx *c, float f) { uint32_t u; memcpy(&u, &f, 4); c->xmm[0] = u; }
static void svc_rd(rl_ctx *c, double d) { uint64_t u; memcpy(&u, &d, 8); c->xmm[0] = u; }
#define F1(name, fn) SVC(svc_crt_##name) { svc_rf(c, fn(svc_f(c, 0))); }
#define D1(name, fn) SVC(svc_crt_##name) { svc_rd(c, fn(svc_d(c, 0))); }
F1(sinf, __builtin_sinf)
F1(cosf, __builtin_cosf)
F1(tanf, __builtin_tanf)
F1(atanf, __builtin_atanf)
F1(exp2f, __builtin_exp2f)
F1(log2f, __builtin_log2f)
F1(floorf, __builtin_floorf)
F1(roundf, __builtin_roundf)
D1(log2, __builtin_log2)
D1(floor, __builtin_floor)
SVC(svc_crt_powf) { svc_rf(c, __builtin_powf(svc_f(c, 0), svc_f(c, 1))); }
#undef F1
#undef D1

SVC(svc_kernel32_GetTickCount64)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    RET((uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000 + 1);
}
/* One host thread runs the instance at a time: nobody can be waiting. */
SVC(svc_kernel32_WakeAllConditionVariable) {}
SVC(svc_kernel32_WakeConditionVariable) {}
SVC(svc_kernel32_SleepConditionVariableSRW) { embed_fault(c, BUSY); }
SVC(svc_kernel32_SleepConditionVariableCS) { embed_fault(c, BUSY); }

/* UTF-8 (65001) or ASCII code pages only; others fault. */
static int default_page(uint64_t page) { return page == 0 || page == 1 || page == 3; }
static int supported_page(uint64_t page) { return page == 65001 || page == 20127; }
SVC(svc_kernel32_IsValidCodePage) { RET(supported_page((uint32_t)A(0))); }
SVC(svc_kernel32_GetCPInfo)
{
    uint32_t page = (uint32_t)A(0);
    uint64_t info = A(1);
    if (!info || (!default_page(page) && !supported_page(page))) {
        set_error(c, mem, 87);
        RET(0);
        return;
    }
    CHECK(info, 20, 1);
    memset(mem + info, 0, 20);
    rl_st32(mem, info, page == 20127 ? 1 : 4);
    mem[info + 4] = '?';
    RET(1);
}

static int utf8_page(rl_ctx *c, uint64_t page)
{
    if (default_page(page) || supported_page(page))
        return 1;
    embed_fault(c, GUEST);
    return 0;
}
SVC(svc_kernel32_MultiByteToWideChar)
{
    uint64_t src = A(2), dst = A(4);
    int64_t n = (int32_t)A(3), cap = (int32_t)A(5);
    if (!utf8_page(c, A(0)))
        return;
    if (n < 0)
        n = (int64_t)guest_strlen(c, mem, src, 1 << 20) + 1;
    CHECK(src, (size_t)n, 0);
    int64_t out = 0;
    for (int64_t i = 0; i < n;) {
        uint32_t cp = mem[src + i], extra = cp < 0x80 ? 0 : cp < 0xe0 ? 1 : cp < 0xf0 ? 2 : 3;
        if (extra)
            cp &= 0x3f >> extra;
        for (uint32_t k = 1; k <= extra && i + k < n; ++k)
            cp = cp << 6 | (mem[src + i + k] & 0x3f);
        i += extra + 1;
        unsigned units = cp > 0xffff ? 2 : 1;
        if (cap) {
            if (out + units > cap) {
                set_error(c, mem, 122);
                RET(0);
                return;
            }
            CHECK(dst + 2 * out, 2 * units, 1);
            if (units == 2) {
                rl_st16(mem, dst + 2 * out, (uint16_t)(0xd800 + ((cp - 0x10000) >> 10)));
                rl_st16(mem, dst + 2 * out + 2, (uint16_t)(0xdc00 + (cp & 0x3ff)));
            } else
                rl_st16(mem, dst + 2 * out, (uint16_t)cp);
        }
        out += units;
    }
    RET(out);
}
static unsigned win_utf8(uint8_t *mem, uint64_t src, int64_t n, int64_t *index, uint8_t b[4])
{
    int64_t i = *index;
    uint32_t cp = rl_ld16(mem, src + 2 * i);
    if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < n)
        cp = 0x10000 + ((cp - 0xd800) << 10) + (rl_ld16(mem, src + 2 * ++i) - 0xdc00);
    unsigned len = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    if (len == 1)
        b[0] = (uint8_t)cp;
    else {
        for (unsigned k = len - 1; k > 0; --k, cp >>= 6)
            b[k] = 0x80 | (cp & 0x3f);
        b[0] = (uint8_t)((0xf00 >> len) | cp);
    }
    *index = i;
    return len;
}
SVC(svc_kernel32_WideCharToMultiByte)
{
    uint64_t src = A(2), dst = A(4);
    int64_t n = (int32_t)A(3), cap = (int32_t)A(5);
    if (!utf8_page(c, A(0)))
        return;
    if (n < 0) {
        n = 0;
        do {
            CHECK(src + 2 * n, 2, 0);
        } while (rl_ld16(mem, src + 2 * n++));
    }
    CHECK(src, 2 * (size_t)n, 0);
    int64_t out = 0;
    for (int64_t i = 0; i < n; ++i) {
        uint8_t b[4];
        unsigned len = win_utf8(mem, src, n, &i, b);
        if (cap) {
            if (out + len > cap) {
                set_error(c, mem, 122);
                RET(0);
                return;
            }
            CHECK(dst + out, len, 1);
            memcpy(mem + dst + out, b, len);
        }
        out += len;
    }
    RET(out);
}

/* MSVC STL _Mtx_t in its 80-byte in-situ storage: type at 0, owning thread
 * at 8, recursion count at 16. Calls are serialised, so a mutex another
 * thread holds can never be released while this one waits: that faults BUSY. */
enum { MTX_RECURSIVE = 0x100, MTX_BYTES = 80 };
/* MSVC exception_ptr holds the exception and shared ownership block.
 * No active C++ exception is representable yet; never discard a live one. */
static int empty_exception(rl_ctx *c, uint8_t *mem, uint64_t p)
{
    if (!embed_access(c, p, 16, 0, 1))
        return 0;
    if (rl_ld64(mem, p) || rl_ld64(mem, p + 8)) {
        embed_fault(c, GUEST);
        return 0;
    }
    return 1;
}
SVC(svc_msvcp_ExceptionPtrCreate)
{
    CHECK(A(0), 16, 1);
    memset(mem + A(0), 0, 16);
}
SVC(svc_msvcp_ExceptionPtrDestroy) { empty_exception(c, mem, A(0)); }
SVC(svc_msvcp_ExceptionPtrCopy)
{
    if (empty_exception(c, mem, A(1)))
        svc_msvcp_ExceptionPtrCreate(c, mem);
}
SVC(svc_msvcp_ExceptionPtrAssign)
{
    if (empty_exception(c, mem, A(0)))
        svc_msvcp_ExceptionPtrCopy(c, mem);
}
SVC(svc_msvcp_ExceptionPtrToBool)
{
    CHECK(A(0), 16, 0);
    RET(rl_ld64(mem, A(0)) != 0);
}

/* The MSVC x64 condition storage reserves a pointer before its native
 * condition variable. Serialized activations never have sleeping waiters;
 * reject an occupied wait queue instead of reporting a successful wake. */
SVC(svc_msvcp__Cnd_init_in_situ)
{
    CHECK(A(0), 72, 1);
    rl_st64(mem, A(0) + 8, 0);
}
SVC(svc_msvcp__Cnd_destroy_in_situ)
{
    CHECK(A(0), 72, 0);
    if (rl_ld64(mem, A(0) + 8))
        embed_fault(c, BUSY);
}
SVC(svc_msvcp__Cnd_broadcast)
{
    CHECK(A(0), 72, 1);
    if (rl_ld64(mem, A(0) + 8)) {
        embed_fault(c, BUSY);
        return;
    }
    RET(0);
}
SVC(svc_msvcp__Mtx_current_owns)
{
    CHECK(A(0), MTX_BYTES, 0);
    RET(rl_ld32(mem, A(0) + 16) && rl_ld64(mem, A(0) + 8) == svc_thread_id());
}
/* PPL in a serialized instance has no COM apartment. Run submitted work
 * to completion before returning to the caller; the work can release its
 * own token and destroy the chore, so never access it after guest_call. */
SVC(svc_msvcp_PplTaskContext)
{
    CHECK(A(0), 16, 1);
    memset(mem + A(0), 0, 16);
    RET(A(0));
}
SVC(svc_msvcp_PplGetCurrentThreadId) { RET(svc_thread_id()); }
SVC(svc_msvcp_PplCapture)
{
    CHECK(A(0), 8, 1);
    if (rl_ld64(mem, A(0)))
        embed_fault(c, GUEST);
}
SVC(svc_msvcp_PplReset) { svc_msvcp_PplCapture(c, mem); }
SVC(svc_msvcp_PplSchedule_chore)
{
    uint64_t q = A(0);
    CHECK(q, 24, 1);
    uint64_t fn = rl_ld64(mem, q + 8), arg = rl_ld64(mem, q + 16);
    if (!fn || rl_ld64(mem, q)) {
        embed_fault(c, GUEST);
        return;
    }
    rl_st64(mem, q, q);
    guest_call(c, mem, fn, arg, 0);
    if (c->pend.kind == RL_PEND_NONE)
        RET(0);
}
SVC(svc_msvcp_PplRelease_chore)
{
    uint64_t q = A(0);
    CHECK(q, 24, 1);
    if (rl_ld64(mem, q) != q) {
        embed_fault(c, GUEST);
        return;
    }
    rl_st64(mem, q, 0);
}
SVC(svc_msvcp_PplCallInContext)
{
    uint64_t f = A(1);
    svc_msvcp_PplCapture(c, mem);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    CHECK(f, 64, 0);
    uint64_t obj = rl_ld64(mem, f + 56);
    CHECK(obj, 8, 0);
    uint64_t vt = rl_ld64(mem, obj);
    CHECK(vt, 40, 0);
    guest_call(c, mem, rl_ld64(mem, vt + 16), obj, 0);
    if (c->pend.kind == RL_PEND_NONE) {
        vt = rl_ld64(mem, obj);
        CHECK(vt, 40, 0);
        guest_call(c, mem, rl_ld64(mem, vt + 32), obj, obj != f);
    }
}
static void task_event(rl_ctx *c, uint8_t *mem, const char *name)
{
    CHECK(A(0), 1, 0);
    if (getenv("RELIFT_EMBED_TASK_TRACE"))
        fprintf(stderr, "task %llx %s\n", (unsigned long long)A(0), name);
}
SVC(svc_msvcp_PplLogCancelTask) { task_event(c, mem, "CancelTask"); }
SVC(svc_msvcp_PplLogScheduleTask) { task_event(c, mem, "ScheduleTask"); }
SVC(svc_msvcp_PplLogTaskCompleted) { task_event(c, mem, "TaskCompleted"); }
SVC(svc_msvcp_PplLogTaskExecutionCompleted) { task_event(c, mem, "TaskExecutionCompleted"); }
SVC(svc_msvcp_PplLogWorkItemCompleted) { task_event(c, mem, "WorkItemCompleted"); }
SVC(svc_msvcp_PplLogWorkItemStarted) { task_event(c, mem, "WorkItemStarted"); }

SVC(svc_msvcp__Mtx_init_in_situ)
{
    uint64_t m = A(0);
    CHECK(m, MTX_BYTES, 1);
    memset(mem + m, 0, MTX_BYTES);
    rl_st32(mem, m, (uint32_t)A(1));
}
SVC(svc_msvcp__Mtx_destroy_in_situ)
{
    uint64_t m = A(0);
    CHECK(m, MTX_BYTES, 1);
    if (rl_ld32(mem, m + 16))
        embed_fault(c, GUEST);
}
SVC(svc_msvcp__Mtx_lock)
{
    uint64_t m = A(0);
    CHECK(m, MTX_BYTES, 1);
    uint64_t owner = rl_ld64(mem, m + 8), self = svc_thread_id();
    uint32_t count = rl_ld32(mem, m + 16);
    if (count && owner != self) {
        embed_fault(c, BUSY);
        return;
    }
    if (count && !(rl_ld32(mem, m) & MTX_RECURSIVE)) {
        embed_fault(c, GUEST);
        return;
    }
    rl_st64(mem, m + 8, self);
    rl_st32(mem, m + 16, count + 1);
    RET(0);
}
SVC(svc_msvcp__Mtx_unlock)
{
    uint64_t m = A(0);
    CHECK(m, MTX_BYTES, 1);
    uint32_t count = rl_ld32(mem, m + 16);
    if (!count || rl_ld64(mem, m + 8) != svc_thread_id()) {
        embed_fault(c, GUEST);
        return;
    }
    rl_st32(mem, m + 16, count - 1);
    if (count == 1)
        rl_st64(mem, m + 8, 0);
    RET(0);
}

/* getenv_s reads the host environment. Invalid arguments return EINVAL; a
 * buffer too small returns ERANGE with the size needed, as the UCRT does. */
SVC(svc_crt_getenv_s)
{
    uint64_t need = A(0), buf = A(1), count = A(2), name = A(3);
    if (!need || !name || (!buf && count)) {
        RET(22);
        return;
    }
    CHECK(need, 8, 1);
    size_t n = guest_strlen(c, mem, name, 32768);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    char key[512];
    if (n >= sizeof key) {
        RET(22);
        return;
    }
    memcpy(key, mem + name, n);
    key[n] = 0;
    const char *v = getenv(key);
    uint64_t len = v ? strlen(v) + 1 : 0;
    rl_st64(mem, need, len);
    if (count) {
        CHECK(buf, 1, 1);
        if (!v)
            mem[buf] = 0;
    }
    if (!v || !count) {
        RET(0);
        return;
    }
    if (len > count) {
        RET(34);
        return;
    }
    CHECK(buf, len, 1);
    memcpy(mem + buf, v, len);
    RET(0);
}

/* wcscpy_s: a bad argument or a short buffer clears the destination and
 * calls the invalid parameter handler, whose default ends the process: the
 * call fails with GUEST. */
SVC(svc_crt_wcscpy_s)
{
    uint64_t dst = A(0), n = A(1), src = A(2);
    if (!dst || !n) {
        embed_fault(c, GUEST);
        return;
    }
    CHECK(dst, 2, 1);
    rl_st16(mem, dst, 0);
    if (!src) {
        embed_fault(c, GUEST);
        return;
    }
    uint64_t len = 0;
    for (;; ++len) {
        CHECK(src + 2 * len, 2, 0);
        if (!rl_ld16(mem, src + 2 * len))
            break;
        if (len + 1 >= n) {
            embed_fault(c, GUEST);
            return;
        }
    }
    CHECK(dst, 2 * (len + 1), 1);
    memmove(mem + dst, mem + src, 2 * (len + 1));
    RET(0);
}

#include "rtti.h"

/* The x64 SLIST_HEADER: depth in the low 16 bits, the first entry's address
 * in bits 4..63 of the high word. Entries came from the guest heap. */
SVC(svc_crt___std_type_info_destroy_list)
{
    uint64_t head = A(0);
    CHECK(head, 16, 1);
    uint64_t e = rl_ld64(mem, head + 8) >> 4 << 4;
    rl_st64(mem, head, 0);
    rl_st64(mem, head + 8, 0);
    for (unsigned n = 0; e && c->pend.kind == RL_PEND_NONE; ++n) {
        if (n > (1u << 20) || !embed_access(c, e, 8, 0, 8)) {
            embed_fault(c, GUEST);
            return;
        }
        uint64_t next = rl_ld64(mem, e);
        heap_free(c, e);
        e = next;
    }
}

/* Narrow and wide guest strings, bounded; a missing terminator faults. */
static uint64_t g_wcslen(rl_ctx *c, uint8_t *mem, uint64_t s, uint64_t max)
{
    for (uint64_t n = 0; n < max; ++n) {
        if (!embed_access(c, s + 2 * n, 2, 0, 1))
            return 0;
        if (!rl_ld16(mem, s + 2 * n))
            return n;
    }
    embed_fault(c, MEMORY);
    return 0;
}

/* Without a debugger attached OutputDebugString has no effect. */
SVC(svc_kernel32_OutputDebugStringW)
{
    if (!getenv("RELIFT_EMBED_DEBUG_STRINGS"))
        return;
    uint64_t src = A(0);
    int64_t n = (int64_t)g_wcslen(c, mem, src, 32768);
    for (int64_t i = 0; i < n; ++i) {
        uint8_t b[4];
        unsigned len = win_utf8(mem, src, n, &i, b);
        fwrite(b, 1, len, stderr);
    }
}

/* _splitpath_s: each part to its buffer, or EINVAL/ERANGE with every
 * given buffer emptied, as the UCRT does. */
static int split_part(rl_ctx *c, uint8_t *mem, uint64_t dst, uint64_t cap, uint64_t src, uint64_t n)
{
    if (!dst)
        return 0;
    if (n >= cap)
        return 34;
    if (!embed_access(c, dst, n + 1, 1, 1))
        return 22;
    memmove(mem + dst, mem + src, n);
    mem[dst + n] = 0;
    return 0;
}
SVC(svc_crt__splitpath_s)
{
    uint64_t path = A(0), dr = A(1), drn = A(2), di = A(3), din = A(4), fn = A(5), fnn = A(6), ex = A(7), exn = A(8);
    uint64_t bufs[4][2] = {{dr, drn}, {di, din}, {fn, fnn}, {ex, exn}};
    for (int i = 0; i < 4; ++i)
        if (!bufs[i][0] != !bufs[i][1] || !path) {
            RET(22);
            return;
        }
    size_t n = guest_strlen(c, mem, path, 32768);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    const uint8_t *p = mem + path;
    uint64_t d0 = 0, dl = n >= 2 && p[1] == ':' ? 2 : 0, dirend = dl, dot = n;
    for (uint64_t i = dl; i < n; ++i)
        if (p[i] == '\\' || p[i] == '/')
            dirend = i + 1;
    for (uint64_t i = n; i > dirend; --i)
        if (p[i - 1] == '.') {
            dot = i - 1;
            break;
        }
    uint64_t parts[4][2] = {{d0, dl}, {dl, dirend - dl}, {dirend, dot - dirend}, {dot, n - dot}};
    int rc = 0;
    for (int i = 0; i < 4 && !rc; ++i)
        rc = split_part(c, mem, bufs[i][0], bufs[i][1], path + parts[i][0], parts[i][1]);
    if (rc)
        for (int i = 0; i < 4; ++i)
            if (bufs[i][0] && embed_access(c, bufs[i][0], 1, 1, 1))
                mem[bufs[i][0]] = 0;
    if (c->pend.kind == RL_PEND_NONE)
        RET(rc);
}

/* strcpy_s / strcat_s: a short buffer empties the destination, ERANGE. */
static void str_copy(rl_ctx *c, uint8_t *mem, int cat)
{
    uint64_t dst = A(0), n = A(1), src = A(2);
    if (!dst || !n || !src) {
        RET(22);
        return;
    }
    uint64_t at = cat ? guest_strlen(c, mem, dst, n) : 0;
    uint64_t len = guest_strlen(c, mem, src, 1 << 20);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    CHECK(dst, 1, 1);
    if (at >= n || at + len >= n) {
        mem[dst] = 0;
        RET(at >= n ? 22 : 34);
        return;
    }
    CHECK(dst + at, len + 1, 1);
    memmove(mem + dst + at, mem + src, len + 1);
    RET(0);
}
SVC(svc_crt_strcpy_s) { str_copy(c, mem, 0); }
SVC(svc_crt_strcat_s) { str_copy(c, mem, 1); }
SVC(svc_crt__stricmp)
{
    uint64_t a = A(0), b = A(1);
    for (uint64_t i = 0;; ++i) {
        CHECK(a + i, 1, 0);
        CHECK(b + i, 1, 0);
        int x = mem[a + i], y = mem[b + i];
        x += x >= 'A' && x <= 'Z' ? 32 : 0;
        y += y >= 'A' && y <= 'Z' ? 32 : 0;
        if (x != y || !x) {
            RET((int64_t)(x - y));
            return;
        }
    }
}
SVC(svc_crt_atoi)
{
    uint64_t s = A(0);
    size_t n = guest_strlen(c, mem, s, 64);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    char tmp[65];
    memcpy(tmp, mem + s, n);
    tmp[n] = 0;
    RET((int64_t)(int32_t)strtol(tmp, NULL, 10));
}
static void wcs_find(rl_ctx *c, uint8_t *mem, int last)
{
    uint64_t s = A(0), found = 0;
    uint16_t ch = (uint16_t)A(1);
    uint64_t n = g_wcslen(c, mem, s, 1 << 20);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    for (uint64_t i = 0; i <= n; ++i)
        if (rl_ld16(mem, s + 2 * i) == ch) {
            found = s + 2 * i;
            if (!last)
                break;
        }
    RET(found);
}
SVC(svc_crt_wcschr) { wcs_find(c, mem, 0); }
SVC(svc_crt_wcsrchr) { wcs_find(c, mem, 1); }
SVC(svc_crt_wcsstr)
{
    uint64_t s = A(0), t = A(1);
    uint64_t n = g_wcslen(c, mem, s, 1 << 20), m = g_wcslen(c, mem, t, 1 << 20);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    for (uint64_t i = 0; i + m <= n; ++i)
        if (!memcmp(mem + s + 2 * i, mem + t, 2 * m)) {
            RET(s + 2 * i);
            return;
        }
    RET(0);
}
SVC(svc_crt_wcstol)
{
    uint64_t s = A(0), endp = A(1);
    int base = (int)A(2);
    uint64_t n = g_wcslen(c, mem, s, 64);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    char tmp[65];
    for (uint64_t i = 0; i < n; ++i) {
        uint16_t ch = rl_ld16(mem, s + 2 * i);
        tmp[i] = ch < 0x80 ? (char)ch : '?';
    }
    tmp[n] = 0;
    char *end;
    long v = strtol(tmp, &end, base);
    if (endp) {
        CHECK(endp, 8, 1);
        rl_st64(mem, endp, s + 2 * (uint64_t)(end - tmp));
    }
    RET((int64_t)(int32_t)(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v));
}

/* Environment lookups read the host environment by ASCII name. */
static const char *env_of(rl_ctx *c, uint8_t *mem, uint64_t name, int wide)
{
    char key[512];
    uint64_t n = wide ? g_wcslen(c, mem, name, sizeof key - 1) : guest_strlen(c, mem, name, sizeof key - 1);
    if (c->pend.kind != RL_PEND_NONE)
        return NULL;
    for (uint64_t i = 0; i < n; ++i) {
        uint16_t ch = wide ? rl_ld16(mem, name + 2 * i) : mem[name + i];
        key[i] = ch < 0x80 ? (char)ch : '?';
    }
    key[n] = 0;
    return getenv(key);
}
SVC(svc_crt__dupenv_s)
{
    uint64_t out = A(0), lenp = A(1), name = A(2);
    if (!out || !name) {
        RET(22);
        return;
    }
    CHECK(out, 8, 1);
    rl_st64(mem, out, 0);
    if (lenp) {
        CHECK(lenp, 8, 1);
        rl_st64(mem, lenp, 0);
    }
    const char *v = env_of(c, mem, name, 0);
    if (c->pend.kind != RL_PEND_NONE || !v) {
        RET(0);
        return;
    }
    uint64_t n = strlen(v) + 1, p = heap_alloc(c->thread->image, n);
    if (!p) {
        RET(12);
        return;
    }
    memcpy(mem + p, v, n);
    rl_st64(mem, out, p);
    if (lenp)
        rl_st64(mem, lenp, n);
    RET(0);
}
SVC(svc_crt__wgetenv_s)
{
    uint64_t need = A(0), buf = A(1), count = A(2), name = A(3);
    if (!need || !name || (!buf && count)) {
        RET(22);
        return;
    }
    CHECK(need, 8, 1);
    const char *v = env_of(c, mem, name, 1);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    uint64_t len = v ? strlen(v) + 1 : 0;
    rl_st64(mem, need, len);
    if (count) {
        CHECK(buf, 2, 1);
        rl_st16(mem, buf, 0);
    }
    if (!v || !count) {
        RET(0);
        return;
    }
    if (len > count) {
        RET(34);
        return;
    }
    CHECK(buf, 2 * len, 1);
    for (uint64_t i = 0; i < len; ++i)
        rl_st16(mem, buf + 2 * i, (uint8_t)v[i]);
    RET(0);
}
/* An embedded DLL sees no file system: every path is absent (ENOENT). */
SVC(svc_crt__waccess)
{
    g_wcslen(c, mem, A(0), 32768);
    if (c->pend.kind != RL_PEND_NONE)
        return;
    rl_st32(mem, c->gs_base + TEB_ERRNO, 2);
    RET((uint64_t)-1);
}

/* No registry: opening any key reports ERROR_FILE_NOT_FOUND; closing a
 * handle that was never opened is ERROR_INVALID_HANDLE. */
SVC(svc_advapi_RegOpenKeyExA)
{
    uint64_t out = A(4);
    CHECK(out, 8, 1);
    rl_st64(mem, out, 0);
    RET(2);
}
SVC(svc_advapi_RegOpenKeyExW)
{
    if (A(1))
        g_wcslen(c, mem, A(1), 32768);
    if (c->pend.kind == RL_PEND_NONE)
        svc_advapi_RegOpenKeyExA(c, mem);
}
SVC(svc_advapi_RegCloseKey) { RET(6); }
/* Win64 guest target: NT 10.0.19045 workstation, no service pack.
 * Version fields form a tuple (major, minor, SP major, SP minor); build,
 * platform, suites and product are separate tests. */
SVC(svc_kernel32_VerSetConditionMask)
{
    uint64_t mask = A(0);
    unsigned types = A(1) & 255;
    for (unsigned i = 8; i-- > 0;)
        if (types & (1u << i)) {
            mask |= (A(2) & 7) << (3 * i);
            break;
        }
    RET(mask);
}
static int win_compare(unsigned actual, unsigned expected, unsigned op)
{
    switch (op) {
    case 1: return actual == expected;
    case 2: return actual > expected;
    case 3: return actual >= expected;
    case 4: return actual < expected;
    case 5: return actual <= expected;
    case 6: return (actual & expected) == expected;
    case 7: return !expected || (actual & expected) != 0;
    default: return 0;
    }
}
SVC(svc_kernel32_VerifyVersionInfoW)
{
    uint64_t p = A(0), mask = A(2);
    uint32_t types = A(1);
    CHECK(p, 284, 0);
    RET(0);
    if (rl_ld32(mem, p) != 284 || !types || types > 255) {
        set_error(c, mem, 87);
        return;
    }
    const unsigned expected[] = {rl_ld32(mem, p + 8), rl_ld32(mem, p + 4), rl_ld32(mem, p + 12),
                                 rl_ld32(mem, p + 16), rl_ld16(mem, p + 278), rl_ld16(mem, p + 276),
                                 rl_ld16(mem, p + 280), mem[p + 282]};
    static const unsigned target[] = {0, 10, 19045, 2, 0, 0, 0x100, 1};
    static const unsigned order[] = {1, 0, 5, 4, 2, 3, 6, 7};
    unsigned tuple = types & 0x33; /* major + minor + service pack fields */
    int ok = 1, decided = 0;
    for (unsigned k = 0; k < COUNT(order); ++k) {
        unsigned i = order[k], op = (mask >> (3 * i)) & 7;
        if (!(types & (1u << i)))
            continue;
        if (!op || (i == 6 ? op < 6 : op > 5)) {
            set_error(c, mem, 87);
            return;
        }
        if (k < 4) {
            if (decided)
                continue;
            tuple &= ~(1u << i);
            if (target[i] == expected[i] && tuple)
                continue;
            decided = 1;
        }
        ok &= win_compare(target[i], expected[i], op);
    }
    if (!ok)
        set_error(c, mem, 1150);
    RET(ok);
}
SVC(svc_kernel32_CreateProcessW) { set_error(c, mem, 5); RET(0); }
#include "mutex.h"
#include "files.h"
#include "version.h"
#include "trust.h"
#include "streams.h"
#undef A
#undef SVC
#undef RET
#undef CHECK
