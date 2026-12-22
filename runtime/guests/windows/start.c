/**
 * @file start.c
 * @brief The Windows guest's start, images and threads: the runtime starts
 * on the first entry into guest code (an image's entry point, a TLS
 * callback or DllMain, each a reverse stub), an image registers on its
 * first entry or on the first dispatch into it, each thread gets its
 * context and side stack on its first entry, and rl_win_run is the
 * dispatch loop of one entry.
 */
#include <relift/finish.h>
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
static DWORD g_cleanup = FLS_OUT_OF_INDEXES;

/*
 * rl_win_find_module's answer for addresses outside every registered image, kept per 64 KiB allocation granule (an
 * allocation, and so an image, starts on a granule and covers whole granules, so a granule lies in one allocation):
 * a call from lifted code into a system DLL looks up its target on every call, and asking the system each time
 * (VirtualQuery) cost more than the rest of the call. An entry holds the granule and the loader generation it was
 * made at; the loader's DLL notification bumps the generation at every image load and unload, so no answer outlives
 * the mapping it was read from. Lifted images enter only through the loader. Before the notification is registered
 * nothing is kept.
 */
#define NEG_SLOTS 4096u
static uint64_t g_neg[NEG_SLOTS];
static uint32_t g_load_gen;
static int g_load_watch;

uint64_t rl_win_stat_query;

static void CALLBACK load_changed(ULONG reason, const void *data, void *ctx)
{
    (void)reason;
    (void)data;
    (void)ctx;
    rl_win_mapping_changed();
}

void rl_win_mapping_changed(void)
{
    __atomic_add_fetch(&g_load_gen, 1, __ATOMIC_ACQ_REL);
}

typedef LONG(NTAPI *ldr_register_fn)(ULONG, void(CALLBACK *)(ULONG, const void *, void *), void *, void **);

static void watch_loads(void)
{
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    ldr_register_fn reg = nt ? (ldr_register_fn)(void *)GetProcAddress(nt, "LdrRegisterDllNotification") : NULL;
    void *cookie = NULL;
    if (reg && reg(0, load_changed, NULL, &cookie) == 0)
        __atomic_store_n(&g_load_watch, 1, __ATOMIC_RELEASE);
}

uint32_t rl_win_load_gen(void)
{
    if (!__atomic_load_n(&g_load_watch, __ATOMIC_ACQUIRE))
        return UINT32_MAX;
    return __atomic_load_n(&g_load_gen, __ATOMIC_ACQUIRE) & 0x7fffffffu;
}

int rl_win_system_module(uint64_t a, void *allocation)
{
    HMODULE module;
    WCHAR path[MAX_PATH], dir[MAX_PATH];
    DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExW(flags, (LPCWSTR)(uintptr_t)a, &module) || module != allocation)
        return 0;
    DWORD n = GetModuleFileNameW(module, path, ARRAYSIZE(path));
    UINT d = GetSystemDirectoryW(dir, ARRAYSIZE(dir));
    return n && n < ARRAYSIZE(path) && d && d < n && path[d] == L'\\' &&
           CompareStringOrdinal(path, d, dir, d, TRUE) == CSTR_EQUAL && !wcschr(path + d + 1, L'\\') &&
           n > d + 5 && !_wcsicmp(path + n - 4, L".dll");
}

int rl_win_query(uint64_t a, MEMORY_BASIC_INFORMATION *m)
{
    __atomic_add_fetch(&rl_win_stat_query, 1, __ATOMIC_RELAXED);
    return VirtualQuery((const void *)(uintptr_t)a, m, sizeof *m) != 0;
}
static const rl_win_desc *g_modules[MAX_MODULES];
static uint32_t g_module_count;
/** @brief The registered images sorted by base, with their count, replaced whole (never changed in place) at each
 * registration, so lookups read it without a lock; an old copy is never freed (a reader may hold it), and there are
 * at most MAX_MODULES of them. */
typedef struct by_base {
    uint32_t n;
    const rl_win_desc *d[MAX_MODULES];
} by_base;
static const by_base *g_by_base;

extern void rl_rtcode_profile_dump(void);

static void stats(void)
{
    static LONG reported;
    if (InterlockedExchange(&reported, 1))
        return;
    rl_rtcode_profile_dump();
    const char *e = getenv("RELIFT_STATS");
    if (!e || e[0] != '1')
        return;
    rl_rtcode_report();
    fprintf(stderr,
            "relift: windows: %llu calls into the system, %llu callbacks, %llu spare stubs, %llu calls through the "
            "safety net, %llu address queries, %llu entries into run-time code, %llu pages of run-time code\n",
            (unsigned long long)rl_win_stat_calls, (unsigned long long)rl_win_stat_callbacks,
            (unsigned long long)rl_win_stat_slab, (unsigned long long)rl_win_stat_net,
            (unsigned long long)rl_win_stat_query, (unsigned long long)rl_rtcode_entries(),
            (unsigned long long)rl_win_code_pages());
}

static _Noreturn void fail(const char *what)
{
    fflush(NULL);
    rl_finish_exit(rl_stop_code(NULL, "windows", "%s", what));
}

typedef struct {
    rl_win_desc *desc;
    by_base *index;
    DWORD tls;
    bool first;
} registration;

extern void rl_rtcode_program(void);

static void publish_module(void *data)
{
    registration *reg = data;
    if (reg->first) {
        rl_set_mem_base(NULL);
        rl_rtcode_set_identity(rl_win_code_has);
        rl_rtcode_program();
        rl_x64_set_trampoline(1);
        rl_x64_set_miss_hook(rl_win_miss);
        rl_win_calls_publish();
        __atomic_store_n(&rl_win_tls_index, (uint32_t)reg->tls, __ATOMIC_RELEASE);
        g_started = 1;
    }
    if (!reg->index)
        return;
    rl_win_desc *d = reg->desc;
    rl_win_calls_add(d);
    g_modules[g_module_count] = d;
    __atomic_store_n(&g_by_base, reg->index, __ATOMIC_RELEASE);
    __atomic_store_n(&g_module_count, g_module_count + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&d->registered, 1u, __ATOMIC_RELEASE);
}

static by_base *insert_module(const rl_win_desc *d)
{
    by_base *b = calloc(1, sizeof *b);
    if (!b)
        return NULL;
    const by_base *old = g_by_base;
    uint32_t n = 0;
    for (uint32_t i = 0; old && i < old->n; i++) {
        if (n == i && old->d[i]->base > d->base)
            b->d[n++] = d;
        b->d[n++] = old->d[i];
    }
    if (n == (old ? old->n : 0))
        b->d[n++] = d;
    b->n = n;
    return b;
}

static void discard_thread(win_thread *w)
{
    if (!w)
        return;
    if (w->side)
        VirtualFree(w->side, 0, MEM_RELEASE);
    rl_thread_free(w->rt);
    free(w);
}

static void CALLBACK drop_thread(void *data)
{
    if (data && rl_win_self() == data) {
        if (!TlsSetValue(rl_win_tls_index, NULL))
            fail("cannot clear the thread object");
        rl_thread_bind(NULL);
    }
    discard_thread(data);
}

/* coverage: windows/runtime thr.context */
static const char *new_thread(DWORD tls, win_thread **out)
{
    win_thread *w = calloc(1, sizeof *w);
    *out = w;
    if (!w)
        return "out of memory";
    w->rt = rl_thread_alloc();
    if (!w->rt)
        return "cannot create a thread context";
    w->c = w->rt->ctx;
    w->side_size = SIDE_STACK;
    w->side = VirtualAlloc(NULL, SIDE_STACK, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!w->side)
        return "cannot allocate a side stack";
    w->side_top = (uint64_t)(uintptr_t)(w->side + w->side_size) - 64;
    /* coverage: windows/runtime tls.teb-slots thr.teb-self thr.peb thr.gs-other */
    w->c->gs_base = (uint64_t)(uintptr_t)NtCurrentTeb();
    /* coverage: windows/runtime thr.preempt */
    w->c->time.budget = INT64_MAX;
    if (!TlsSetValue(tls, w))
        return "cannot set the thread object";
    return FlsSetValue(g_cleanup, w) ? NULL : "cannot install thread cleanup";
}

static const char *attach_locked(rl_win_desc *d, win_thread **out)
{
    if (d->magic != RL_WIN_DESC_MAGIC)
        return "an image description is damaged";
    if (!d->registered && g_module_count == MAX_MODULES)
        return "too many lifted images";
    registration reg = {.desc = d, .first = !g_started, .tls = rl_win_tls_index};
    rl_startup *tx = NULL;
    win_thread *w = NULL;
    const char *error = NULL;
    if (reg.first) {
        g_cleanup = FlsAlloc(drop_thread);
        if (g_cleanup == FLS_OUT_OF_INDEXES)
            return "cannot register thread cleanup";
        reg.tls = TlsAlloc();
        error = "no TLS slot below 64 for the thread object";
        if (reg.tls >= 64)
            goto abort;
        error = "cannot start the runtime core";
        if (rl_core_init(&g_guest, rl_x64_cpu()) != 0)
            goto abort;
    }
    if (reg.first || !d->registered) {
        tx = rl_startup_begin();
        error = "cannot allocate the dispatch table";
        if (!tx || (reg.first && rl_startup_flat(tx, d->program_lo, d->program_hi, NULL, 0, d->image_id) != 0))
            goto abort;
        if (!d->registered) {
            error = "a lifted unit was refused";
            if (rl_startup_units(tx, d->units, d->unit_count) != 0)
                goto abort;
            error = "out of memory";
            reg.index = insert_module(d);
            if (!reg.index)
                goto abort;
        }
        error = "out of memory";
        if (rl_startup_defer(tx, publish_module, NULL, &reg) != 0)
            goto abort;
    }
    if (out && !(*out = rl_win_self())) {
        error = new_thread(reg.tls, &w);
        if (error)
            goto abort;
        *out = w;
    }
    if (reg.first && (!rl_fault_install_identity() || rl_win_calls_init() != 0)) {
        error = "cannot install the vectored handler";
        goto abort;
    }
    if (tx && rl_startup_commit(tx) != 0) {
        tx = NULL;
        error = "cannot register the image";
        goto abort;
    }
    if (reg.first) {
        watch_loads();
        (void)rl_at_runtime_finish(stats);
        atexit(stats);
    }
    if (w)
        rl_thread_bind(w->rt);
    return NULL;

abort:
    if (w) {
        if (FlsGetValue(g_cleanup) == w && !FlsSetValue(g_cleanup, NULL))
            fail("cannot clear thread cleanup");
        TlsSetValue(reg.tls, NULL);
    }
    if (reg.first) {
        FlsFree(g_cleanup);
        g_cleanup = FLS_OUT_OF_INDEXES;
    }
    discard_thread(w);
    free(reg.index);
    rl_startup_abort(tx);
    if (reg.first && reg.tls != TLS_OUT_OF_INDEXES)
        TlsFree(reg.tls);
    return error;
}

uint32_t rl_win_err_take(void) { return (uint32_t)GetLastError(); }

void rl_win_err_give(uint32_t e) { SetLastError((DWORD)e); }

typedef struct image_view {
    uintptr_t base;
    size_t size;
} image_view;

static bool image_span(image_view v, uintptr_t addr, size_t bytes, bool writable)
{
    if (!bytes)
        return true;
    if (addr < v.base || bytes > v.size || addr - v.base > v.size - bytes)
        return false;
    while (bytes) {
        MEMORY_BASIC_INFORMATION m;
        if (!rl_win_query(addr, &m) || (uintptr_t)m.AllocationBase != v.base || m.State != MEM_COMMIT ||
            m.Type != MEM_IMAGE || (m.Protect & PAGE_GUARD))
            return false;
        if (!(m.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) &&
            (writable || !(m.Protect & (PAGE_EXECUTE_READ | PAGE_READONLY))))
            return false;
        size_t avail = m.RegionSize - (addr - (uintptr_t)m.BaseAddress);
        if (avail >= bytes)
            return true;
        addr += avail;
        bytes -= avail;
    }
    return true;
}

static bool image_string(image_view v, const char *s)
{
    if (!s)
        return true;
    for (uintptr_t a = (uintptr_t)s; a - v.base < v.size;) {
        size_t n = 4096 - (a & 4095);
        if (n > v.size - (a - v.base))
            n = v.size - (a - v.base);
        if (!image_span(v, a, n, false))
            return false;
        if (memchr((const void *)a, 0, n))
            return true;
        a += n;
    }
    return false;
}

static bool image_code(image_view v, uintptr_t at, MEMORY_BASIC_INFORMATION *code)
{
    if (at - v.base >= v.size)
        return false;
    if (at - (uintptr_t)code->BaseAddress < code->RegionSize)
        return true;
    return rl_win_query(at, code) && (uintptr_t)code->AllocationBase == v.base && code->Type == MEM_IMAGE &&
           code->State == MEM_COMMIT && !(code->Protect & PAGE_GUARD) &&
           (code->Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ));
}

#define IMAGE_ARRAY(p, n) image_span(v, (uintptr_t)(p), (size_t)(n) * sizeof *(p), false)
static bool image_tables(image_view v, const rl_win_desc *d)
{
    if (!IMAGE_ARRAY(d->image_id, RL_IMAGE_ID_BYTES) || !image_string(v, d->name) ||
        !IMAGE_ARRAY(d->units, d->unit_count) ||
        !IMAGE_ARRAY(d->stubs, d->stub_count) || !IMAGE_ARRAY(d->imports, d->import_count))
        return false;
    MEMORY_BASIC_INFORMATION code = { 0 };
    for (uint32_t i = 0; i < d->stub_count; i++)
        if (!image_code(v, (uintptr_t)d->stubs[i].stub, &code))
            return false;
    for (uint32_t i = 0; i < d->import_count; i++)
        if (!image_string(v, d->imports[i].name) || !image_span(v, d->imports[i].iat, 8, false))
            return false;
    for (uint32_t i = 0; i < d->unit_count; i++) {
        const rl_unit *u = d->units[i];
        if (!IMAGE_ARRAY(u, 1) || u->abi_version != RL_ABI_VERSION || u->ctx_size != sizeof(rl_ctx) ||
            !image_string(v, u->name) || !IMAGE_ARRAY(u->fns, u->fn_count) ||
            !IMAGE_ARRAY(u->maps, u->map_count) || !IMAGE_ARRAY(u->lines, u->line_count))
            return false;
        for (uint32_t j = 0; j < u->fn_count; j++)
            if (!image_code(v, (uintptr_t)u->fns[j].fn, &code))
                return false;
        for (uint32_t j = 0; j < u->map_count; j++) {
            const rl_fn_map *map = u->maps[j];
            if (!IMAGE_ARRAY(map, 1) || map->version != RL_FN_MAP_VERSION ||
                !image_string(v, map->module) || !image_string(v, map->shard) ||
                !IMAGE_ARRAY(map->fns, map->count))
                return false;
            for (uint32_t k = 0; k < map->count; k++)
                if (!image_code(v, (uintptr_t)map->fns[k].fn, &code) ||
                   !image_string(v, map->fns[k].host_sym) || !image_string(v, map->fns[k].guest_name))
                    return false;
        }
    }
    return true;
}
#undef IMAGE_ARRAY

static rl_win_desc *image_descriptor(HMODULE module)
{
    image_view v = { (uintptr_t)module, UINT32_MAX };
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)module;
    if (!image_span(v, v.base, sizeof *dos, false) || dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew < (LONG)sizeof *dos || (dos->e_lfanew & 3))
        return NULL;
    uint32_t rva;
    memcpy(&rva, (const uint8_t *)module + RL_WIN_DESC_RVA_AT, sizeof rva);
    if (!rva || rva % _Alignof(rl_win_desc))
        return NULL;
    uintptr_t header = v.base + dos->e_lfanew;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)header;
    if (!image_span(v, header, sizeof *nt, false) || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->FileHeader.SizeOfOptionalHeader != sizeof nt->OptionalHeader ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return NULL;
    v.size = nt->OptionalHeader.SizeOfImage;
    const IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
    if (!image_span(v, (uintptr_t)sections, nt->FileHeader.NumberOfSections * sizeof *sections, false))
        return NULL;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        const IMAGE_SECTION_HEADER *s = &sections[i];
        if (!(s->Characteristics & IMAGE_SCN_MEM_WRITE) || rva < s->VirtualAddress ||
            (uint64_t)(rva - s->VirtualAddress) + sizeof(rl_win_desc) > s->Misc.VirtualSize)
            continue;
        rl_win_desc *d = (rl_win_desc *)(v.base + rva);
        if (image_span(v, (uintptr_t)d, sizeof *d, true) && d->magic == RL_WIN_DESC_MAGIC &&
            d->base == v.base && d->size && d->size <= rva &&
            (!__atomic_load_n(&d->registered, __ATOMIC_ACQUIRE) || rl_win_module_of(v.base) == d) &&
            image_tables(v, d))
            return d;
    }
    return NULL;
}

static rl_win_desc *retain_descriptor(uint64_t at, const void *expected)
{
    HMODULE image;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCSTR)(uintptr_t)at, &image))
        return NULL;
    rl_win_desc *d = !expected || expected == image ? image_descriptor(image) : NULL;
    HMODULE retained;
    if (d && (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                  (LPCSTR)image, &retained) || retained != image))
        d = NULL;
    FreeLibrary(image);
    return d;
}

win_thread *rl_win_attach(rl_win_desc *desc)
{
    uint32_t err = rl_win_err_take();
    if (desc != &rl_win_runtime_desc &&
        (!__atomic_load_n(&desc->registered, __ATOMIC_ACQUIRE) || rl_win_module_of(desc->base) != desc) &&
        retain_descriptor((uintptr_t)desc, NULL) != desc)
        fail("invalid lifted image description");
    /* coverage: windows/runtime ldr.lock */
    AcquireSRWLockExclusive(&g_lock);
    win_thread *w = NULL;
    const char *error = attach_locked(desc, &w);
    ReleaseSRWLockExclusive(&g_lock);
    if (error)
        fail(error);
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
    const by_base *b = __atomic_load_n(&g_by_base, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    if (!b)
        return NULL;
    const rl_win_desc *const *m = b->d;
    /* The last image whose base is at or below a. */
    uint32_t lo = 0, hi = b->n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (m[mid]->base <= a)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return NULL;
    const rl_win_desc *d = m[lo - 1];
    return a - d->base < d->size ? d : NULL;
}

/* coverage: windows/runtime tls.dynamic-dll ldr.loadlibrary ldr.forwarders */
const rl_win_desc *rl_win_find_module(uint64_t a)
{
    const rl_win_desc *d = rl_win_module_of(a);
    if (d)
        return d;
    uint64_t granule = a >> 16;
    uint32_t gen = rl_win_load_gen();
    int keep = gen != UINT32_MAX && granule < (1ull << 32);
    uint64_t key = granule << 32 | gen;
    uint64_t *slot = &g_neg[(granule * 0x9E3779B97F4A7C15ull) >> 52 & (NEG_SLOTS - 1)];
    if (keep && __atomic_load_n(slot, __ATOMIC_ACQUIRE) == key + 1)
        return NULL;
    MEMORY_BASIC_INFORMATION m;
    if (!rl_win_query(a, &m) || m.Type != MEM_IMAGE || !m.AllocationBase) {
        if (keep)
            __atomic_store_n(slot, key + 1, __ATOMIC_RELEASE);
        return NULL;
    }
    rl_win_desc *nd = retain_descriptor(a, m.AllocationBase);
    if (!nd)
        return NULL;
    AcquireSRWLockExclusive(&g_lock);
    const char *error = attach_locked(nd, NULL);
    ReleaseSRWLockExclusive(&g_lock);
    if (error)
        fail(error);
    return nd;
}

static void finish(rl_ctx *c)
{
    rl_ctx_common *k = rl_common(c);
    /* coverage: windows/runtime thr.exit */
    fflush(NULL);
    if ((k->pend.kind == RL_PEND_EXIT_PROCESS || k->pend.kind == RL_PEND_EXIT_THREAD) && k->pend.code)
        rl_finish_exit((UINT)k->pend.code);
    rl_stop("windows", "guest stopped (pending kind %u at 0x%llx)", (unsigned)k->pend.kind,
            (unsigned long long)k->pend.pc);
}

void rl_win_run(win_thread *w, uint64_t fn)
{
    rl_ctx *c = w->c;
    win_entry e;
    memset(&e, 0, sizeof e);
    e.real_rsp = c->r[4];
    e.side_top = w->side_top;
    e.prev = w->entries;
    e.inherited_fault_entry = w->fault_entry;
    w->entries = &e;
    uint64_t outer_ra = c->entry_ra, outer_set = c->entry_set, outer_floor = c->host_floor;
    volatile uint64_t ra = *(const uint64_t *)(uintptr_t)c->r[4];
    volatile uint64_t pc = fn;
    if (rl_win_save(&e.jb)) {
        c = w->c;
        pc = e.resume;
    }
    c->entry_ra = ra;
    c->entry_set = 1;
    c->host_floor = rl_host_floor(outer_floor, RL_HOST_SP());
    for (;;) {
        c->pc = pc;
        rl_fn enter = __atomic_load_n(&rl_win_code_version, __ATOMIC_ACQUIRE) && rl_win_module_of(pc) &&
                              !rl_win_pristine(pc, pc + 1)
                          ? rl_win_unlifted
                          : rl_lookup(c, pc);
        uint64_t to = enter(c, NULL);
        if (to == RL_PENDING && c->pend.kind != RL_PEND_NONE) {
            if (c->pend.kind == RL_PEND_RETURN) {
                c->pend.kind = RL_PEND_NONE;
                break;
            }
            if (c->pend.kind == RL_PEND_RTCODE_FAULT) {
                rl_pending fault = c->pend;
                c->pend.kind = RL_PEND_NONE;
                rl_win_raise_fault(w, &fault);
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
    c->host_floor = outer_floor;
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
    w->fault_entry = e->inherited_fault_entry;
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