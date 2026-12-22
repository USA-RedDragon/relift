/**
 * @file calls.c
 * @brief Calls from lifted code into system code (.work/design/windows-guest.md
 * 3.1, 3.3, 3.4): a dispatch miss on an address outside the program's own
 * modules is a call into the system, made by rl_win_fwd with the guest's
 * registers. Before the call, every guest function the system function
 * takes as a callback (rl_win_func's positions, from the signatures) is
 * replaced by its reverse stub; the roles (unwinds, context captures,
 * GetProcAddress) are handled around it.
 *
 * The vectored handler is the safety net: guest code is never executable,
 * so a call the positions missed faults here; it is served lifted and
 * counted (rl_win_stat_net), and names the guest function and its caller.
 */
#include "win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

uint64_t rl_win_stat_calls, rl_win_stat_callbacks, rl_win_stat_net, rl_win_stat_slab;

/** @brief Slots of the host address map: a power of two. */
#define MAP_SLOTS 8192u

typedef struct map_slot {
    uint64_t addr;
    uint32_t func;
} map_slot;

static map_slot g_map[MAP_SLOTS];
static SRWLOCK g_map_lock = SRWLOCK_INIT;
static SRWLOCK g_slab_lock = SRWLOCK_INIT;
static uint32_t g_slab_used;
uint64_t rl_win_slab_targets[RL_WIN_SLAB];

static uint32_t hash(uint64_t a) { return (uint32_t)((a * 0x9E3779B97F4A7C15ull) >> 51) & (MAP_SLOTS - 1); }

static void map_put(uint64_t addr, uint32_t func)
{
    if (!addr)
        return;
    AcquireSRWLockExclusive(&g_map_lock);
    for (uint32_t i = hash(addr), n = 0; n < MAP_SLOTS; i = (i + 1) & (MAP_SLOTS - 1), n++) {
        if (g_map[i].addr == addr || g_map[i].addr == 0) {
            g_map[i].func = func;
            __atomic_store_n(&g_map[i].addr, addr, __ATOMIC_RELEASE);
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_map_lock);
}

static uint32_t map_get(uint64_t addr)
{
    for (uint32_t i = hash(addr), n = 0; n < MAP_SLOTS; i = (i + 1) & (MAP_SLOTS - 1), n++) {
        uint64_t a = __atomic_load_n(&g_map[i].addr, __ATOMIC_ACQUIRE);
        if (a == addr)
            return g_map[i].func;
        if (a == 0)
            break;
    }
    return UINT32_MAX;
}

/*
 * System targets already classified: a dispatch miss on an address outside every lifted image classifies it once
 * (stub, landing stub, unregistered lifted image, system function, executable memory) and a target found to be system
 * code is kept here with the loader generation it was classified at (rl_win_load_gen), so later calls to it skip the
 * classification and its address queries. An image load or unload bumps the generation, so no entry outlives the
 * mapping it was read from. Open addressing, lock-free reads, inserts under g_sys_lock; a full table keeps no more.
 */
#define SYS_SLOTS 16384u

typedef struct sys_slot {
    uint64_t addr;
    /** @brief The loader generation, and in bit 32 whether the target is GetProcAddress. */
    uint64_t gen_kind;
} sys_slot;

static sys_slot g_sys[SYS_SLOTS];
static SRWLOCK g_sys_lock = SRWLOCK_INIT;

static uint32_t sys_hash(uint64_t a) { return (uint32_t)((a * 0x9E3779B97F4A7C15ull) >> 50) & (SYS_SLOTS - 1); }

/** @brief The handler of system target a when it was classified at the current loader generation, else NULL. */
static rl_fn sys_get(uint64_t a);

static void sys_put(uint64_t a, int getproc, uint32_t gen)
{
    if (gen == UINT32_MAX)
        return;
    AcquireSRWLockExclusive(&g_sys_lock);
    for (uint32_t i = sys_hash(a), n = 0; n < SYS_SLOTS; i = (i + 1) & (SYS_SLOTS - 1), n++) {
        uint64_t s = g_sys[i].addr;
        if (s == a || s == 0) {
            __atomic_store_n(&g_sys[i].gen_kind, (uint64_t)gen | (getproc ? 1ull << 32 : 0), __ATOMIC_RELEASE);
            __atomic_store_n(&g_sys[i].addr, a, __ATOMIC_RELEASE);
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_sys_lock);
}

static uint32_t func_by_name(const char *name)
{
    uint32_t lo = 0, hi = rl_win_func_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int k = strcmp(rl_win_funcs[mid].name, name);
        if (k == 0)
            return mid;
        if (k < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return UINT32_MAX;
}

/** @brief The reverse stub of guest function g: its own, or a spare one bound to it now. */
static uint64_t stub_of(uint64_t g)
{
    const rl_win_desc *p = rl_win_find_module(g);
    if (p) {
        uint32_t lo = 0, hi = p->stub_count;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if (p->stubs[mid].guest < g)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < p->stub_count && p->stubs[lo].guest == g)
            return (uint64_t)(uintptr_t)p->stubs[lo].stub;
    }
    uint64_t s = 0;
    AcquireSRWLockExclusive(&g_slab_lock);
    for (uint32_t i = 0; i < g_slab_used; i++)
        if (rl_win_slab_targets[i] == g)
            s = (uint64_t)(uintptr_t)(rl_win_slab_stubs + (size_t)i * RL_WIN_SLAB_BYTES);
    if (!s && g_slab_used < RL_WIN_SLAB) {
        __atomic_store_n(&rl_win_slab_targets[g_slab_used], g, __ATOMIC_RELEASE);
        s = (uint64_t)(uintptr_t)(rl_win_slab_stubs + (size_t)g_slab_used * RL_WIN_SLAB_BYTES);
        g_slab_used++;
        __atomic_add_fetch(&rl_win_stat_slab, 1, __ATOMIC_RELAXED);
        rl_log(RL_LOG_INFO, "windows", "guest function 0x%llx has no stub of its own; spare stub %u bound",
               (unsigned long long)g, g_slab_used - 1);
    }
    ReleaseSRWLockExclusive(&g_slab_lock);
    return s ? s : g;
}

/** @brief The reverse stub for v when v is a guest code address, else v (a stub is already one). */
static uint64_t as_callback(uint64_t v) { return v && (rl_win_code_has(v) || (rl_win_find_module(v) && !rl_win_stub_guest(v))) ? stub_of(v) : v; }

static const int k_arg_reg[4] = { 1, 2, 8, 9 };

static uint64_t *arg_at(rl_ctx *c, unsigned i)
{
    if (i < 4)
        return &c->r[k_arg_reg[i]];
    return (uint64_t *)(uintptr_t)(c->r[4] + 8 + 8 * (uint64_t)i);
}

/** @brief A structure field patched for the length of one call. */
typedef struct patch {
    uint64_t *at;
    uint64_t old;
} patch;

/** @brief The most structure fields one call patches. */
#define MAX_PATCHES 8

/* coverage: windows/runtime exc.rtlvirtualunwind exc.rtlrestorecontext exc.veh-remove exc.veh-rtl */
/* coverage: windows/runtime thr.suspend ldr.ldr-exports ldr.dll-notify rtl.createuserthread rtl.timers */
/* coverage: windows/runtime rtl.heap-other */
/* coverage: windows/ntdll-syscalls * */
/** @brief The safety net's registration (rl_win_net_first replaces it). */
static void *g_net;
static SRWLOCK g_net_lock = SRWLOCK_INIT;

static uint64_t call_host(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t err = rl_win_err_take();
    win_thread *w = rl_win_self();
    uint64_t target = c->pc;
    uint32_t fi = map_get(target);
    const rl_win_func *f = fi < rl_win_func_count ? &rl_win_funcs[fi] : NULL;
    patch patches[MAX_PATCHES];
    unsigned np = 0;
    uint64_t *arrays[2] = { NULL, NULL };
    unsigned na = 0;
    __atomic_add_fetch(&rl_win_stat_calls, 1, __ATOMIC_RELAXED);
    uint64_t first_arg = c->r[1];
    if (rl_win_code_call(c, w, err)) {
        uint64_t ra = *(const uint64_t *)(uintptr_t)c->r[4];
        c->r[4] += 8;
        return ra;
    }
    if (f) {
        for (unsigned k = 0; k < f->cb_count; k++) {
            const rl_win_cb *cb = &rl_win_cbs[f->cb_first + k];
            uint64_t *a = arg_at(c, cb->arg);
            switch (cb->kind) {
            case RL_WIN_CB_ARG:
                *a = as_callback(*a);
                break;
            case RL_WIN_CB_ARG_IF:
                if ((int32_t)*arg_at(c, cb->arg2) == (int32_t)cb->value)
                    *a = as_callback(*a);
                break;
            case RL_WIN_CB_FIELD:
                if (*a && np < MAX_PATCHES) {
                    uint64_t *fld = (uint64_t *)(uintptr_t)(*a + cb->offset);
                    uint64_t v = as_callback(*fld);
                    if (v != *fld) {
                        patches[np].at = fld;
                        patches[np].old = *fld;
                        np++;
                        *fld = v;
                    }
                }
                break;
            case RL_WIN_CB_ARRAY: {
                uint64_t *b = arg_at(c, cb->arg2);
                uint64_t first = *a, end = *b;
                if (na < 2 && first && end > first && (end - first) % 8 == 0) {
                    uint64_t n = (end - first) / 8;
                    uint64_t *copy = malloc(n * 8 + 8);
                    if (copy) {
                        for (uint64_t i = 0; i < n; i++)
                            copy[i] = as_callback(((const uint64_t *)(uintptr_t)first)[i]);
                        arrays[na++] = copy;
                        *a = (uint64_t)(uintptr_t)copy;
                        *b = (uint64_t)(uintptr_t)(copy + n);
                    }
                }
                break;
            }
            default:
                break;
            }
        }
        if (f->role == RL_WIN_ROLE_UNWIND && c->r[2]) {
            /* A guest's own __C_specific_handler (a statically linked CRT, Mono's) unwinds to the __except
             * target it reads from its scope table, which the build points at the target's landing stub. */
            /* coverage: windows/runtime exc.cspecific-guest */
            uint64_t g = rl_win_land_guest(c->r[2]);
            w->land_pc = g ? g : c->r[2];
            c->r[2] = (uint64_t)(uintptr_t)rl_win_land;
        /* coverage: windows/runtime rtl.capturecontext */
        } else if (f->role == RL_WIN_ROLE_CAPTURE) {
            CONTEXT *x = (CONTEXT *)(uintptr_t)c->r[1];
            uint64_t ra = *(const uint64_t *)(uintptr_t)c->r[4];
            rl_win_err_give(err);
            rl_win_fwd(c, target, w);
            DWORD64 *gp = &x->Rax;
            for (int i = 0; i < 16; i++)
                gp[i] = c->r[i];
            x->Rsp = c->r[4] + 8;
            x->Rip = ra;
            for (int i = 0; i < 16; i++)
                memcpy(&x->Xmm0 + i, &c->xmm[i], 16);
            x->MxCsr = c->mxcsr;
            c->r[4] += 8;
            return ra;
        }
    }
    rl_win_err_give(err);
    rl_win_fwd(c, target, w);
    err = rl_win_err_take();
    if (f && f->role == RL_WIN_ROLE_VEH && first_arg != 0 && c->r[0])
        rl_win_net_first();
    while (np)
        *patches[np - 1].at = patches[np - 1].old, np--;
    while (na)
        free(arrays[--na]);
    rl_win_err_give(err);
    uint64_t ra = *(const uint64_t *)(uintptr_t)c->r[4];
    c->r[4] += 8;
    return ra;
}

/* coverage: windows/runtime ldr.getprocaddress */
static uint64_t getproc_host(rl_ctx *c, uint8_t *mem)
{
    HMODULE module = (HMODULE)c->r[1];
    uint64_t name = c->r[2];
    uint64_t ra = call_host(c, mem);
    uint32_t err = rl_win_err_take();
    if (!c->r[0] && (name >> 16) != 0 && module == GetModuleHandleW(L"ntdll.dll") &&
        (!strcmp((const char *)name, "NtExtendSection") || !strcmp((const char *)name, "ZwExtendSection")))
        c->r[0] = rl_win_extend_token();
    if (c->r[0] && (name >> 16) != 0)
        map_put(c->r[0], func_by_name((const char *)(uintptr_t)name));
    rl_win_err_give(err);
    return ra;
}

uint64_t rl_win_stub_guest(uint64_t a)
{
    const rl_win_desc *d = rl_win_find_module(a);
    if (d && d->stub_count) {
        uint64_t first = (uint64_t)(uintptr_t)d->stubs[0].stub;
        if (a >= first && (a - first) % RL_WIN_STUB_BYTES == 0 && (a - first) / RL_WIN_STUB_BYTES < d->stub_count)
            return d->stubs[(a - first) / RL_WIN_STUB_BYTES].guest;
    }
    uint64_t slab = (uint64_t)(uintptr_t)rl_win_slab_stubs;
    if (a >= slab && (a - slab) % RL_WIN_SLAB_BYTES == 0 && (a - slab) / RL_WIN_SLAB_BYTES < RL_WIN_SLAB)
        return __atomic_load_n(&rl_win_slab_targets[(a - slab) / RL_WIN_SLAB_BYTES], __ATOMIC_ACQUIRE);
    return 0;
}

static bool landing_span(const rl_win_desc *d, uint64_t at, size_t bytes, bool stub)
{
    MEMORY_BASIC_INFORMATION m;
    return rl_win_query(at, &m) && m.State == MEM_COMMIT && m.Type == MEM_IMAGE &&
           (uintptr_t)m.AllocationBase == d->base && !(m.Protect & PAGE_GUARD) &&
           ((m.Protect & PAGE_EXECUTE_READ) ||
            (!stub && (m.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY)))) &&
           bytes <= m.RegionSize - (at - (uintptr_t)m.BaseAddress);
}

uint64_t rl_win_land_guest(uint64_t a)
{
    /* A landing stub (guests/windows table.rs stubs_asm) follows the reverse stubs in 32-byte steps:
     * movabsq $guest, %r10 (49 BA imm64), then jmpq *__imp_rl_win_land_to(%rip) (FF 25 rel32). */
    const rl_win_desc *d = rl_win_find_module(a);
    if (!d || !d->stub_count)
        return 0;
    uint64_t first = (uint64_t)(uintptr_t)d->stubs[0].stub;
    if (a < first || (a - first) % RL_WIN_STUB_BYTES != 0 || (a - first) / RL_WIN_STUB_BYTES < d->stub_count)
        return 0;
    if (!landing_span(d, a, 16, true))
        return 0;
    const uint8_t *s = (const uint8_t *)(uintptr_t)a;
    if (s[0] != 0x49 || s[1] != 0xBA || s[10] != 0xFF || s[11] != 0x25)
        return 0;
    int32_t rel;
    memcpy(&rel, s + 12, 4);
    uint64_t slot = a + 16 + (int64_t)rel;
    if (!landing_span(d, slot, 8, false))
        return 0;
    uint64_t target;
    memcpy(&target, (const void *)(uintptr_t)slot, sizeof target);
    if (target != (uintptr_t)rl_win_land_to)
        return 0;
    uint64_t g;
    memcpy(&g, s + 2, 8);
    return g;
}

static rl_fn sys_get(uint64_t a)
{
    uint32_t gen = rl_win_load_gen();
    if (gen == UINT32_MAX)
        return NULL;
    for (uint32_t i = sys_hash(a), n = 0; n < SYS_SLOTS; i = (i + 1) & (SYS_SLOTS - 1), n++) {
        uint64_t s = __atomic_load_n(&g_sys[i].addr, __ATOMIC_ACQUIRE);
        if (s == a) {
            uint64_t gk = __atomic_load_n(&g_sys[i].gen_kind, __ATOMIC_ACQUIRE);
            if ((uint32_t)gk != gen)
                return NULL;
            return gk >> 32 ? getproc_host : call_host;
        }
        if (s == 0)
            break;
    }
    return NULL;
}

static uint64_t generated(rl_ctx *c, uint8_t *mem)
{
    uint32_t err = rl_win_err_take();
    uint64_t to = rl_rtcode_enter(c, mem);
    rl_win_err_give(err);
    return to;
}

uint64_t rl_win_unlifted(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return (uint64_t)rl_guest_fatal(c, "windows", "refusing to execute unlifted code outside a system image at 0x%llx",
                                    (unsigned long long)c->pc);
}

static int executable_image(uint64_t target, MEMORY_BASIC_INFORMATION *mbi)
{
    return rl_win_query(target, mbi) && mbi->State == MEM_COMMIT && mbi->Type == MEM_IMAGE &&
           !(mbi->Protect & PAGE_GUARD) && (mbi->Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ));
}

static rl_fn miss(rl_ctx *c, uint64_t target)
{
    if (target == rl_win_extend_token())
        return call_host;
    if (rl_win_module_of(target))
        return rl_win_unlifted;
    MEMORY_BASIC_INFORMATION mbi;
    rl_fn known = sys_get(target);
    if (known)
        return executable_image(target, &mbi) ? known : rl_win_unlifted;
    uint32_t gen = rl_win_load_gen();
    /* A reverse stub's address reaches guest code as a value: the system returns it (SetUnhandledExceptionFilter
     * gives the previous filter, a stub when the guest set one) or a guest copies it from a structure the system
     * filled. Guest code that calls or jumps there runs the stub's guest function, lifted. */
    uint64_t g = rl_win_stub_guest(target);
    if (!g)
        g = rl_win_land_guest(target);
    if (g) {
        if (!executable_image(target, &mbi))
            return rl_win_unlifted;
        c->pc = g;
        return rl_find(c, g);
    }
    if (rl_win_find_module(target))
        return rl_find(c, target);
    if (rl_win_code_has(target))
        return generated;
    if (!executable_image(target, &mbi) || !rl_win_system_module(target, mbi.AllocationBase))
        return rl_win_unlifted;
    uint32_t fi = map_get(target);
    if (fi < rl_win_func_count && rl_win_funcs[fi].role == RL_WIN_ROLE_GETPROC) {
        sys_put(target, 1, gen);
        return getproc_host;
    }
    sys_put(target, 0, gen);
    return call_host;
}

rl_fn rl_win_miss(rl_ctx *c, uint64_t target)
{
    uint32_t err = rl_win_err_take();
    rl_fn f = miss(c, target);
    rl_win_err_give(err);
    return f;
}

static _Noreturn void resume_fault(win_thread *w, const CONTEXT *x)
{
    win_entry *e = w->fault_entry;
    rl_ctx *c = w->c;
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    const DWORD64 *gpr = &x->Rax;
    for (unsigned i = 0; i < 16; ++i)
        r.r[i] = gpr[i];
    r.rip = x->Rip;
    r.rflags = x->EFlags;
    rl_x64_regs_set(c, &r);
    rl_x64_fx_set(c, (const uint8_t *)&x->FltSave);
    c->mxcsr = x->MxCsr;
    w->fault_entry = e->inherited_fault_entry;
    w->entries = e;
    w->side_top = e->side_top;
    e->resume = x->Rip;
    rl_win_resume(&e->jb);
}

__declspec(dllimport) LONG WINAPI NtRaiseException(EXCEPTION_RECORD *record, CONTEXT *context, BOOLEAN first);

void rl_win_raise_fault(win_thread *w, const rl_pending *p)
{
    CONTEXT x;
    RtlCaptureContext(&x);
    x.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT;
    rl_x64_regs r;
    rl_x64_regs_get(w->c, &r);
    DWORD64 *gpr = &x.Rax;
    for (unsigned i = 0; i < 16; ++i)
        gpr[i] = r.r[i];
    x.Rip = p->pc;
    x.EFlags = (DWORD)r.rflags;
    rl_x64_fx_get(w->c, (uint8_t *)&x.FltSave);
    x.MxCsr = x.FltSave.MxCsr;
    EXCEPTION_RECORD record = {
        .ExceptionCode = (DWORD)EXCEPTION_ACCESS_VIOLATION,
        .ExceptionAddress = (void *)(uintptr_t)p->pc,
        .NumberParameters = 2,
        .ExceptionInformation = { p->code, p->sp },
    };
    uint32_t err = rl_win_err_take();
    uint64_t side = w->side_top;
    win_entry *outer = w->fault_entry;
    w->fault_entry = w->entries;
    w->side_top = (RL_HOST_SP() - 512) & ~(uint64_t)63;
    rl_win_err_give(err);
    NtRaiseException(&record, &x, TRUE);
    w->side_top = side;
    w->fault_entry = outer;
    rl_guest_stop_at(w->c, "memory fault", p->pc,
                     "%s guest address 0x%llx faulted in code written at run time at guest pc 0x%llx, and no handler took it",
                     p->code ? "a write to" : "a read of", (unsigned long long)p->sp, (unsigned long long)p->pc);
}

static int guest_code(uint64_t a) { return rl_win_code_has(a) || rl_win_find_module(a) != NULL; }

/* A call into lifted guest code the runtime did not route (system code, or code the guest wrote at run time,
 * calling a guest function directly) faults on the code page. The guest function must not run inside this
 * handler: the guest stack is the thread's real stack, and the dispatcher's frames (the exception record, the
 * context, this handler) lie just below the caller's stack pointer, where the guest function's own frames go.
 * So the thread resumes at rl_win_rev, the reverse stubs' entry, with the guest address in rax and its image
 * description in r11 (neither is an argument register at a call): the dispatcher's frames are gone by then, and
 * the call runs exactly as from a reverse stub. */
static LONG CALLBACK safety_net(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *r = ep->ExceptionRecord;
    CONTEXT *x = ep->ContextRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2 ||
        r->ExceptionInformation[0] != 8 || !guest_code(x->Rip))
        return EXCEPTION_CONTINUE_SEARCH;
    uint32_t err = rl_win_err_take();
    win_thread *w = rl_win_self();
    if (w && w->fault_entry && w->fault_entry == w->entries && x->Rsp <= w->fault_entry->real_rsp) {
        uint64_t ret = *(const uint64_t *)(uintptr_t)x->Rsp;
        MEMORY_BASIC_INFORMATION mbi;
        if (!executable_image(ret, &mbi) || !rl_win_system_module(ret, mbi.AllocationBase)) {
            rl_win_err_give(err);
            resume_fault(w, x);
        }
    }
    uint64_t caller = *(const uint64_t *)(uintptr_t)x->Rsp;
    __atomic_add_fetch(&rl_win_stat_net, 1, __ATOMIC_RELAXED);
    rl_log(RL_LOG_WARN, "windows", "the system called guest function 0x%llx (from 0x%llx) through the safety net",
           (unsigned long long)x->Rip, (unsigned long long)caller);
    x->Rax = x->Rip;
    const rl_win_desc *desc = rl_win_find_module(x->Rip);
    x->R11 = (DWORD64)(uintptr_t)(desc ? desc : &rl_win_runtime_desc);
    x->Rip = (DWORD64)(uintptr_t)rl_win_rev;
    rl_win_err_give(err);
    return EXCEPTION_CONTINUE_EXECUTION;
}

void rl_win_calls_add(const rl_win_desc *d)
{
    for (uint32_t i = 0; i < d->import_count; i++) {
        if (!d->imports[i].name)
            continue;
        uint32_t fi = func_by_name(d->imports[i].name);
        if (fi != UINT32_MAX)
            map_put(*(const uint64_t *)(uintptr_t)d->imports[i].iat, fi);
    }
}

void rl_win_calls_publish(void)
{
    rl_win_code_init();
    static const char *const known[] = { "RtlUnwindEx", "RtlUnwind", "RtlCaptureContext", "GetProcAddress" };
    static const char *const from[] = { "ntdll.dll", "kernel32.dll", "kernelbase.dll" };
    for (unsigned i = 0; i < sizeof known / sizeof known[0]; i++) {
        uint32_t fi = func_by_name(known[i]);
        for (unsigned k = 0; k < sizeof from / sizeof from[0]; k++) {
            HMODULE m = GetModuleHandleA(from[k]);
            uint64_t a = m ? (uint64_t)(uintptr_t)GetProcAddress(m, known[i]) : 0;
            if (a && fi != UINT32_MAX)
                map_put(a, fi);
        }
    }
}

int rl_win_calls_init(void)
{
    g_net = AddVectoredExceptionHandler(1, safety_net);
    return g_net ? 0 : -1;
}

/*
 * The safety net's faults are the runtime's own (guest code is never executable on the host); the guest's vectored
 * handlers must not see them, as they never happen when the program runs natively. A handler the guest adds first
 * would run before the net on each of them (Mono's looks the faulting address up in its JIT tables, through a
 * callback, on every one), so after such an add the net is removed and added first again.
 */
void rl_win_net_first(void)
{
    AcquireSRWLockExclusive(&g_net_lock);
    void *old = g_net;
    void *now = AddVectoredExceptionHandler(1, safety_net);
    if (now) {
        g_net = now;
        if (old)
            RemoveVectoredExceptionHandler(old);
    }
    ReleaseSRWLockExclusive(&g_net_lock);
}