/**
 * @file start.c
 * @brief The Windows guest's start, images and threads: the runtime starts
 * on the first entry into guest code (an image's entry point, a TLS
 * callback or DllMain, each a reverse stub), an image registers on its
 * first entry or on the first dispatch into it, each thread gets its
 * context and side stack on its first entry, and rl_win_run is the
 * dispatch loop of one entry.
 */
#include "win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

uint32_t rl_win_tls_index = UINT32_MAX;

/** @brief The side stack of each thread: lifted code returns through dispatch, so its depth does not follow the guest's. */
/* coverage: windows/runtime thr.stack */
#define SIDE_STACK (16u << 20)

/** @brief The most lifted images one program has. */
#define MAX_MODULES 256u

static const rl_guest_desc g_guest = {
    .name = "windows",
    .page_size = 4096,
    .address_bits = 47,
    .tick_hz = 1000000000ull,
    .write_marks = false,
};

/** @brief The description the spare stubs pass: always registered, it names no image. */
rl_win_desc rl_win_runtime_desc = { .magic = RL_WIN_DESC_MAGIC, .registered = 1, .name = "relift_win.dll" };

static SRWLOCK g_lock = SRWLOCK_INIT;
static int g_started;
static const rl_win_desc *g_modules[MAX_MODULES];
static uint32_t g_module_count;

static void stats(void)
{
    const char *e = getenv("RELIFT_STATS");
    if (!e || e[0] != '1')
        return;
    fprintf(stderr,
            "relift: windows: %llu calls into the system, %llu callbacks, %llu spare stubs, %llu calls through the "
            "safety net\n",
            (unsigned long long)rl_win_stat_calls, (unsigned long long)rl_win_stat_callbacks,
            (unsigned long long)rl_win_stat_slab, (unsigned long long)rl_win_stat_net);
}

static _Noreturn void fail(const char *what)
{
    fprintf(stderr, "relift: windows: %s\n", what);
    fflush(NULL);
    ExitProcess(70);
}

static void start_runtime(const rl_win_desc *d)
{
    DWORD idx = TlsAlloc();
    if (idx == TLS_OUT_OF_INDEXES || idx >= 64)
        fail("no TLS slot below 64 for the thread object");
    if (rl_core_init(&g_guest, rl_x64_cpu()) != 0)
        fail("cannot start the runtime core");
    rl_set_mem_base(NULL);
    rl_x64_set_trampoline(1);
    rl_x64_set_miss_hook(rl_win_miss);
    rl_dispatch_set_image(d->image_id);
    if (rl_dispatch_reserve(d->program_lo, d->program_hi) != 0)
        fail("cannot allocate the dispatch table");
    if (rl_win_calls_init() != 0)
        fail("cannot install the vectored handler");
    atexit(stats);
    __atomic_store_n(&rl_win_tls_index, (uint32_t)idx, __ATOMIC_RELEASE);
}

/** @brief Registers d; the caller holds g_lock. */
static void add_module(rl_win_desc *d)
{
    if (d->registered)
        return;
    if (d->magic != RL_WIN_DESC_MAGIC)
        fail("an image description is damaged");
    if (g_module_count == MAX_MODULES)
        fail("too many lifted images");
    if (d->unit_count && rl_units_register(d->units, d->unit_count) != 0)
        fail("a lifted unit was refused");
    rl_win_calls_add(d);
    g_modules[g_module_count] = d;
    __atomic_store_n(&g_module_count, g_module_count + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&d->registered, 1u, __ATOMIC_RELEASE);
}

/* coverage: windows/runtime thr.context */
static win_thread *new_thread(void)
{
    win_thread *w = calloc(1, sizeof *w);
    if (!w)
        fail("out of memory");
    w->rt = rl_thread_alloc();
    if (!w->rt)
        fail("cannot create a thread context");
    rl_thread_bind(w->rt);
    w->c = w->rt->ctx;
    w->side_size = SIDE_STACK;
    w->side = VirtualAlloc(NULL, SIDE_STACK, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!w->side)
        fail("cannot allocate a side stack");
    w->side_top = (uint64_t)(uintptr_t)(w->side + w->side_size) - 64;
    /* coverage: windows/runtime tls.teb-slots thr.teb-self thr.peb thr.gs-other */
    w->c->gs_base = (uint64_t)(uintptr_t)NtCurrentTeb();
    /* coverage: windows/runtime thr.preempt */
    w->c->time.budget = INT64_MAX;
    TlsSetValue(rl_win_tls_index, w);
    return w;
}

uint32_t rl_win_err_take(void) { return (uint32_t)GetLastError(); }

void rl_win_err_give(uint32_t e) { SetLastError((DWORD)e); }

win_thread *rl_win_attach(rl_win_desc *desc)
{
    uint32_t err = rl_win_err_take();
    /* coverage: windows/runtime ldr.lock */
    AcquireSRWLockExclusive(&g_lock);
    if (!g_started) {
        start_runtime(desc);
        g_started = 1;
    }
    add_module(desc);
    ReleaseSRWLockExclusive(&g_lock);
    win_thread *w = rl_win_self();
    if (!w)
        w = new_thread();
    rl_win_err_give(err);
    return w;
}

win_thread *rl_win_self(void)
{
    uint32_t idx = __atomic_load_n(&rl_win_tls_index, __ATOMIC_ACQUIRE);
    if (idx >= 64)
        return NULL;
    /* coverage: windows/runtime tls.emutls */
    return TlsGetValue(idx);
}

const rl_win_desc *rl_win_module_of(uint64_t a)
{
    uint32_t n = __atomic_load_n(&g_module_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++)
        if (a >= g_modules[i]->base && a - g_modules[i]->base < g_modules[i]->size)
            return g_modules[i];
    return NULL;
}

/* coverage: windows/runtime tls.dynamic-dll ldr.loadlibrary ldr.forwarders */
const rl_win_desc *rl_win_find_module(uint64_t a)
{
    const rl_win_desc *d = rl_win_module_of(a);
    if (d)
        return d;
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery((const void *)(uintptr_t)a, &m, sizeof m) || m.Type != MEM_IMAGE || !m.AllocationBase)
        return NULL;
    const uint8_t *base = m.AllocationBase;
    uint32_t rva;
    memcpy(&rva, base + RL_WIN_DESC_RVA_AT, 4);
    if (base[0] != 'M' || base[1] != 'Z' || rva == 0)
        return NULL;
    rl_win_desc *nd = (rl_win_desc *)(uintptr_t)(base + rva);
    if (nd->magic != RL_WIN_DESC_MAGIC || nd->base != (uint64_t)(uintptr_t)base)
        return NULL;
    AcquireSRWLockExclusive(&g_lock);
    add_module(nd);
    ReleaseSRWLockExclusive(&g_lock);
    return nd;
}

static void finish(rl_ctx *c)
{
    rl_ctx_common *k = rl_common(c);
    /* coverage: windows/runtime thr.exit */
    if (k->pend.kind == RL_PEND_EXIT_PROCESS || k->pend.kind == RL_PEND_EXIT_THREAD) {
        fflush(NULL);
        ExitProcess(k->pend.code ? (UINT)k->pend.code : 70u);
    }
    fprintf(stderr, "relift: windows: guest stopped (pending kind %u at 0x%llx)\n", (unsigned)k->pend.kind,
            (unsigned long long)k->pend.pc);
    fflush(NULL);
    ExitProcess(70);
}

void rl_win_run(win_thread *w, uint64_t fn)
{
    rl_ctx *c = w->c;
    win_entry e;
    memset(&e, 0, sizeof e);
    e.real_rsp = c->r[4];
    e.side_top = w->side_top;
    e.prev = w->entries;
    w->entries = &e;
    uint64_t outer_ra = c->entry_ra, outer_set = c->entry_set;
    volatile uint64_t ra = *(const uint64_t *)(uintptr_t)c->r[4];
    volatile uint64_t pc = fn;
    if (rl_win_save(&e.jb)) {
        c = w->c;
        pc = e.resume;
    }
    c->entry_ra = ra;
    c->entry_set = 1;
    for (;;) {
        c->pc = pc;
        uint64_t to = rl_lookup(c, pc)(c, NULL);
        if (to == RL_PENDING && c->pend.kind != RL_PEND_NONE) {
            if (c->pend.kind == RL_PEND_RETURN) {
                c->pend.kind = RL_PEND_NONE;
                break;
            }
            if (c->pend.kind != RL_PEND_REDIRECT)
                finish(c);
            to = c->pend.pc;
            c->pend.kind = RL_PEND_NONE;
        }
        if (to == ra)
            break;
        pc = to;
    }
    c->pc = ra;
    c->entry_ra = outer_ra;
    c->entry_set = outer_set;
    w->entries = e.prev;
}

rl_ctx *rl_win_rev_run(win_thread *w, uint64_t fn)
{
    uint32_t err = rl_win_err_take();
    __atomic_add_fetch(&rl_win_stat_callbacks, 1, __ATOMIC_RELAXED);
    rl_win_err_give(err);
    rl_win_run(w, fn);
    return w->c;
}

/* coverage: windows/runtime exc.rtlunwind-nonexit */
_Noreturn void rl_win_land_c(win_thread *w)
{
    uint64_t t = w->c->r[4];
    win_entry *e = w->entries;
    while (e && !(t < e->real_rsp))
        e = e->prev;
    if (!e)
        fail("an unwind landed outside every guest entry on this thread");
    w->entries = e;
    w->side_top = e->side_top;
    e->resume = w->land_pc;
    rl_win_resume(&e->jb);
}

const char *rl_settings_app(void) { return NULL; }

bool rl_settings_user_dir(char *out, size_t size, const char *app)
{
    (void)app;
    if (size)
        out[0] = 0;
    return false;
}
