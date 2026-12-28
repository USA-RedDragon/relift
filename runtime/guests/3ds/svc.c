/**
 * @file svc.c
 * @brief The supervisor calls (3dbrew, SVC): rl_3ds_svc runs SVC n with the
 * thread's registers in its context, under the kernel lock, and gives the
 * core to a better ready thread at the end, as Horizon reschedules on the
 * way back to user mode. Arguments and results are in r0 to r5 the way
 * libctru's wrappers (svc.s) pass them; r0 returns the result code. An SVC
 * this layer does not implement stops the program with a report naming
 * it.
 */
#include "ctr.h"
#include "dsp.h"
#include "relift/finish.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const g_names[256] = {
    [0x01] = "ControlMemory", [0x02] = "QueryMemory", [0x03] = "ExitProcess", [0x04] = "GetProcessAffinityMask",
    [0x05] = "SetProcessAffinityMask", [0x06] = "GetProcessIdealProcessor", [0x07] = "SetProcessIdealProcessor",
    [0x08] = "CreateThread", [0x09] = "ExitThread", [0x0a] = "SleepThread", [0x0b] = "GetThreadPriority",
    [0x0c] = "SetThreadPriority", [0x0d] = "GetThreadAffinityMask", [0x0e] = "SetThreadAffinityMask",
    [0x0f] = "GetThreadIdealProcessor", [0x10] = "SetThreadIdealProcessor", [0x11] = "GetCurrentProcessorNumber",
    [0x12] = "Run", [0x13] = "CreateMutex", [0x14] = "ReleaseMutex", [0x15] = "CreateSemaphore",
    [0x16] = "ReleaseSemaphore", [0x17] = "CreateEvent", [0x18] = "SignalEvent", [0x19] = "ClearEvent",
    [0x1a] = "CreateTimer", [0x1b] = "SetTimer", [0x1c] = "CancelTimer", [0x1d] = "ClearTimer",
    [0x1e] = "CreateMemoryBlock", [0x1f] = "MapMemoryBlock", [0x20] = "UnmapMemoryBlock",
    [0x21] = "CreateAddressArbiter", [0x22] = "ArbitrateAddress", [0x23] = "CloseHandle",
    [0x24] = "WaitSynchronization1", [0x25] = "WaitSynchronizationN", [0x26] = "SignalAndWait",
    [0x27] = "DuplicateHandle", [0x28] = "GetSystemTick", [0x29] = "GetHandleInfo", [0x2a] = "GetSystemInfo",
    [0x2b] = "GetProcessInfo", [0x2c] = "GetThreadInfo", [0x2d] = "ConnectToPort", [0x2e] = "SendSyncRequest1",
    [0x2f] = "SendSyncRequest2", [0x30] = "SendSyncRequest3", [0x31] = "SendSyncRequest4", [0x32] = "SendSyncRequest",
    [0x33] = "OpenProcess", [0x34] = "OpenThread", [0x35] = "GetProcessId", [0x36] = "GetProcessIdOfThread",
    [0x37] = "GetThreadId", [0x38] = "GetResourceLimit", [0x39] = "GetResourceLimitLimitValues",
    [0x3a] = "GetResourceLimitCurrentValues", [0x3b] = "GetThreadContext", [0x3c] = "Break",
    [0x3d] = "OutputDebugString", [0x3e] = "ControlPerformanceCounter", [0x47] = "CreatePort",
    [0x48] = "CreateSessionToPort", [0x49] = "CreateSession", [0x4a] = "AcceptSession", [0x4b] = "ReplyAndReceive1",
    [0x4c] = "ReplyAndReceive2", [0x4d] = "ReplyAndReceive3", [0x4e] = "ReplyAndReceive4", [0x4f] = "ReplyAndReceive",
    [0x50] = "BindInterrupt", [0x51] = "UnbindInterrupt", [0x52] = "InvalidateProcessDataCache",
    [0x53] = "StoreProcessDataCache", [0x54] = "FlushProcessDataCache", [0x55] = "StartInterProcessDma",
    [0x56] = "StopDma", [0x57] = "GetDmaState", [0x58] = "RestartDma", [0x59] = "SetGpuProt",
    [0x5a] = "SetWifiEnabled", [0x60] = "DebugActiveProcess", [0x61] = "BreakDebugProcess",
    [0x62] = "TerminateDebugProcess", [0x63] = "GetProcessDebugEvent", [0x64] = "ContinueDebugEvent",
    [0x65] = "GetProcessList", [0x66] = "GetThreadList", [0x67] = "GetDebugThreadContext",
    [0x68] = "SetDebugThreadContext", [0x69] = "QueryDebugProcessMemory", [0x6a] = "ReadProcessMemory",
    [0x6b] = "WriteProcessMemory", [0x6c] = "SetHardwareBreakPoint", [0x6d] = "GetDebugThreadParam",
    [0x70] = "ControlProcessMemory", [0x71] = "MapProcessMemory", [0x72] = "UnmapProcessMemory",
    [0x73] = "CreateCodeSet", [0x74] = "RandomStub", [0x75] = "CreateProcess", [0x76] = "TerminateProcess",
    [0x77] = "SetProcessResourceLimits", [0x78] = "CreateResourceLimit", [0x79] = "SetResourceLimitLimitValues",
    [0x7a] = "AddCodeSegment", [0x7b] = "Backdoor", [0x7c] = "KernelSetState", [0x7d] = "QueryProcessMemory",
    [0xff] = "Stop point",
};

const char *ctr_svc_name(uint32_t n) { return n < 256 ? g_names[n] : NULL; }

typedef int svc_fn(rl_ctx *c, ctr_thread *t);

static int64_t s64(uint32_t lo, uint32_t hi) { return (int64_t)((uint64_t)hi << 32 | lo); }

static void out64(rl_ctx *c, uint64_t v)
{
    c->r[1] = (uint32_t)v;
    c->r[2] = (uint32_t)(v >> 32);
}

/** @brief Stops the program: the report and the process's end. */
static int stop(rl_ctx *c, const char *what)
{
    uint32_t code = rl_stop_code(c, "3ds", "%s", what);
    ctr_process_exit(code);
    return rl_pend_exit_process(c, code);
}

static int svc_native_firm_stub(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    c->r[0] = CTR_INVALID_ENUM;
    return RL_OK;
}

static int svc_control_memory(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    uint32_t out = 0;
    c->r[0] = ctr_control_memory(c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], &out);
    c->r[1] = out;
    return RL_OK;
}

static int query_memory(rl_ctx *c, uint32_t addr)
{
    uint32_t m[4];
    c->r[0] = ctr_query_memory(addr, m);
    c->r[1] = m[0];
    c->r[2] = m[1];
    c->r[3] = m[2];
    c->r[4] = m[3];
    c->r[5] = 0;
    return RL_OK;
}

static int svc_query_memory(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    return query_memory(c, c->r[2]);
}

static int svc_query_process_memory(rl_ctx *c, ctr_thread *t)
{
    if (ctr_handle_kind(t, c->r[2], CTR_K_PROCESS))
        return query_memory(c, c->r[3]);
    c->r[0] = CTR_INVALID_HANDLE;
    return RL_OK;
}

static int svc_control_process_memory(rl_ctx *c, ctr_thread *t)
{
    if (c->r[0] == CTR_CUR_PROCESS)
        return stop(c, "svcControlProcessMemory: the current-process alias is unsupported");
    if (!ctr_handle_kind(t, c->r[0], CTR_K_PROCESS)) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    uint32_t addr = c->r[1], size = c->r[3], operation = c->r[4], perm = c->r[5];
    if (operation == 4 || operation == 5) {
        if (!ctr_heap_alias_change(operation, addr, c->r[2], size, perm))
            return stop(c, "svcControlProcessMemory: unsupported private heap alias operation or range");
        c->r[0] = CTR_OK;
        return RL_OK;
    }
    if (operation != 6 || (perm != CTR_PERM_R && perm != (CTR_PERM_R | CTR_PERM_W)))
        return stop(c, "svcControlProcessMemory: only non-executable heap protection is implemented");
    if (!size || ((addr | size) & (CTR_PAGE - 1u)) ||
        addr < CTR_HEAP_BASE || (uint64_t)addr + size > CTR_HEAP_END)
        return stop(c, "svcControlProcessMemory: unsupported heap protection range");
    uint32_t query[4];
    for (uint64_t p = addr, end = p + size; p < end; p = (uint64_t)query[0] + query[1]) {
        if (ctr_query_memory((uint32_t)p, query) != CTR_OK || query[3] != CTR_MS_PRIVATE ||
            (uint64_t)query[0] + query[1] <= p)
            return stop(c, "svcControlProcessMemory: heap protection requires a mapped private range");
    }
    uint32_t ignored;
    if (ctr_control_memory(operation, addr, 0, size, perm, &ignored) != CTR_OK)
        return stop(c, "svcControlProcessMemory: cannot change the heap protection");
    c->r[0] = CTR_OK;
    return RL_OK;
}

static int svc_exit_process(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    rl_log(RL_LOG_INFO, "3ds", "svcExitProcess");
    ctr_process_exit(0);
    return rl_pend_exit_process(c, 0);
}

static int svc_create_thread(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    ctr_thread *n = NULL;
    uint32_t r = ctr_thread_create(c->r[1], c->r[2], c->r[3] & ~7u, (int32_t)c->r[0], (int32_t)c->r[4], &n);
    uint32_t h = 0;
    if (r == CTR_OK)
        r = ctr_handle_add(&n->o, &h);
    if (r == CTR_OK && ctr_thread_start(n) != 0)
        r = CTR_OUT_OF_MEMORY;
    if (n)
        ctr_obj_unref(&n->o);
    c->r[0] = r;
    c->r[1] = h;
    return RL_OK;
}

static int svc_exit_thread(rl_ctx *c, ctr_thread *t)
{
    if (t->ipc_received)
        return stop(c, "svcExitThread: an unreplied guest IPC request");
    return rl_pend_exit_thread(c);
}

static int svc_sleep_thread(rl_ctx *c, ctr_thread *t)
{
    ctr_sleep(t, s64(c->r[0], c->r[1]));
    return RL_OK;
}

static int svc_get_thread_priority(rl_ctx *c, ctr_thread *t)
{
    ctr_thread *x = ctr_handle_kind(t, c->r[1], CTR_K_THREAD);
    c->r[0] = x ? CTR_OK : CTR_INVALID_HANDLE;
    c->r[1] = x ? (uint32_t)x->prio : 0;
    return RL_OK;
}

static int svc_set_thread_priority(rl_ctx *c, ctr_thread *t)
{
    ctr_thread *x = ctr_handle_kind(t, c->r[0], CTR_K_THREAD);
    int32_t p = (int32_t)c->r[1];
    if (!x)
        c->r[0] = CTR_INVALID_HANDLE;
    else if (p < 0 || p > 0x3F)
        c->r[0] = CTR_OUT_OF_RANGE;
    else {
        x->base_prio = p;
        ctr_mutex_priorities();
        c->r[0] = CTR_OK;
    }
    return RL_OK;
}

static int svc_get_thread_affinity_mask(rl_ctx *c, ctr_thread *t)
{
    ctr_thread *x = ctr_handle_kind(t, c->r[1], CTR_K_THREAD);
    if (!x) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    if (c->r[2] != CTR_CORES)
        return stop(c, "svcGetThreadAffinityMask: only the full Old 3DS processor count is implemented");
    uint32_t mask = x->ideal_core == -1 ? (1u << CTR_CORES) - 1u : 1u | (1u << (uint32_t)x->core);
    uint8_t affinity[CTR_CORES];
    for (uint32_t core = 0; core < CTR_CORES; ++core)
        affinity[core] = (uint8_t)((mask >> core) & 1u);
    if (!ctr_write(c->r[0], affinity, sizeof affinity))
        return stop(c, "svcGetThreadAffinityMask: invalid output range");
    c->r[0] = CTR_OK;
    return RL_OK;
}

static int svc_get_thread_ideal_processor(rl_ctx *c, ctr_thread *t)
{
    ctr_thread *x = ctr_handle_kind(t, c->r[1], CTR_K_THREAD);
    c->r[0] = x ? CTR_OK : CTR_INVALID_HANDLE;
    if (x)
        c->r[1] = (uint32_t)x->ideal_core;
    return RL_OK;
}

static int svc_processor(rl_ctx *c, ctr_thread *t)
{
    c->r[0] = (uint32_t)t->core;
    return RL_OK;
}

static void limit_drop(ctr_obj *o)
{
    int i = o->kind == CTR_K_EVENT ? 3 : o->kind == CTR_K_MUTEX ? 4 : o->kind == CTR_K_SEMAPHORE ? 5
            : o->kind == CTR_K_TIMER ? 6 : o->kind == CTR_K_ARBITER ? 8 : -1;
    if (i >= 0 && ctr_p.current[i])
        ctr_p.current[i]--;
    if (o->kind == CTR_K_TIMER) {
        for (uint32_t k = 0; k < ctr_p.timer_count; k++) {
            if (ctr_p.timers[k] == (ctr_event *)o) {
                ctr_p.timers[k] = ctr_p.timers[--ctr_p.timer_count];
                break;
            }
        }
    }
}

/** @brief A new object of kind counted against resource limit index i, in a handle; the handle in r1, the result in r0. */
static void *new_counted(rl_ctx *c, ctr_kind kind, size_t size, int i)
{
    c->r[1] = 0;
    if (ctr_p.current[i] >= ctr_p.limit[i]) {
        c->r[0] = CTR_LIMIT;
        return NULL;
    }
    ctr_obj *o = ctr_obj_new(kind, size);
    if (!o) {
        c->r[0] = CTR_OUT_OF_MEMORY;
        return NULL;
    }
    ctr_p.current[i]++;
    o->drop = limit_drop;
    c->r[0] = ctr_handle_add(o, &c->r[1]);
    ctr_obj_unref(o);
    return c->r[0] == CTR_OK ? o : NULL;
}

static int svc_create_mutex(rl_ctx *c, ctr_thread *t)
{
    bool locked = c->r[1] != 0;
    ctr_mutex *m = new_counted(c, CTR_K_MUTEX, sizeof *m, 4);
    if (m && locked)
        ctr_obj_acquire(&m->o, t);
    return RL_OK;
}

static int svc_release_mutex(rl_ctx *c, ctr_thread *t)
{
    ctr_mutex *m = ctr_handle_kind(t, c->r[0], CTR_K_MUTEX);
    if (!m)
        c->r[0] = CTR_INVALID_HANDLE;
    else if (m->owner != t)
        c->r[0] = CTR_NOT_OWNER;
    else {
        ctr_mutex_release(m);
        c->r[0] = CTR_OK;
    }
    return RL_OK;
}

static int svc_create_semaphore(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    int32_t initial = (int32_t)c->r[1], max = (int32_t)c->r[2];
    if (initial < 0 || max < initial) {
        c->r[0] = CTR_OUT_OF_RANGE;
        c->r[1] = 0;
        return RL_OK;
    }
    ctr_semaphore *s = new_counted(c, CTR_K_SEMAPHORE, sizeof *s, 5);
    if (s) {
        s->count = initial;
        s->max = max;
    }
    return RL_OK;
}

static int svc_release_semaphore(rl_ctx *c, ctr_thread *t)
{
    ctr_semaphore *s = ctr_handle_kind(t, c->r[1], CTR_K_SEMAPHORE);
    int32_t n = (int32_t)c->r[2];
    if (!s) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    if (n < 0 || (int64_t)s->count + n > s->max) {
        c->r[0] = CTR_LIMIT;
        return RL_OK;
    }
    c->r[1] = (uint32_t)s->count;
    s->count += n;
    ctr_obj_signaled(&s->o);
    c->r[0] = CTR_OK;
    return RL_OK;
}

static int create_event(rl_ctx *c, ctr_kind kind, int i)
{
    uint32_t reset = c->r[1];
    if (reset > CTR_RESET_PULSE) {
        c->r[0] = CTR_INVALID_ENUM;
        c->r[1] = 0;
        return RL_OK;
    }
    if (kind == CTR_K_TIMER && ctr_p.timer_count >= sizeof ctr_p.timers / sizeof ctr_p.timers[0]) {
        c->r[0] = CTR_LIMIT;
        c->r[1] = 0;
        return RL_OK;
    }
    ctr_event *e = new_counted(c, kind, sizeof *e, i);
    if (e) {
        e->reset = reset;
        if (kind == CTR_K_TIMER) {
            ctr_p.timers[ctr_p.timer_count++] = e;
            if (ctr_timers_start() != 0)
                c->r[0] = CTR_OUT_OF_MEMORY;
        }
    }
    return RL_OK;
}

static int svc_create_event(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    if (c->r[1] == CTR_RESET_PULSE)
        return stop(c, "svcCreateEvent: pulse reset behavior is not established");
    return create_event(c, CTR_K_EVENT, 3);
}

static int svc_signal_event(rl_ctx *c, ctr_thread *t)
{
    ctr_event *e = ctr_handle_kind(t, c->r[0], CTR_K_EVENT);
    if (!e) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    if (ctr_dsp_doorbell(e)) {
        const char *error = ctr_dsp_signal();
        if (error)
            return stop(c, error);
    } else {
        e->signaled = true;
        ctr_obj_signaled(&e->o);
    }
    c->r[0] = CTR_OK;
    return RL_OK;
}

static int svc_clear_event(rl_ctx *c, ctr_thread *t)
{
    ctr_event *e = ctr_handle_kind(t, c->r[0], CTR_K_EVENT);
    if (e)
        e->signaled = false;
    c->r[0] = e ? CTR_OK : CTR_INVALID_HANDLE;
    return RL_OK;
}

static int svc_create_timer(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    return create_event(c, CTR_K_TIMER, 6);
}

static int svc_set_timer(rl_ctx *c, ctr_thread *t)
{
    ctr_event *e = ctr_handle_kind(t, c->r[0], CTR_K_TIMER);
    int64_t initial = s64(c->r[2], c->r[3]), interval = s64(c->r[1], c->r[4]);
    if (!e) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    if (initial < 0)
        return stop(c, "svcSetTimer: negative initial delay behavior is not established");
    if (interval < 0)
        return stop(c, "svcSetTimer: negative interval behavior is not established");
    const uint64_t now = rl_clock_ns();
    e->period = (uint64_t)interval;
    e->due = now + (uint64_t)initial;
    if (!initial)
        ctr_timer_expire(e, now);
    ctr_timers_kick();
    c->r[0] = CTR_OK;
    return RL_OK;
}

static int svc_cancel_timer(rl_ctx *c, ctr_thread *t)
{
    ctr_event *e = ctr_handle_kind(t, c->r[0], CTR_K_TIMER);
    if (e)
        e->due = 0;
    c->r[0] = e ? CTR_OK : CTR_INVALID_HANDLE;
    return RL_OK;
}

static int svc_clear_timer(rl_ctx *c, ctr_thread *t)
{
    ctr_event *e = ctr_handle_kind(t, c->r[0], CTR_K_TIMER);
    if (e)
        e->signaled = false;
    c->r[0] = e ? CTR_OK : CTR_INVALID_HANDLE;
    return RL_OK;
}

static int svc_create_memory_block(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    uint32_t h = 0;
    c->r[0] = ctr_memblock_create(c->r[1], c->r[2], c->r[3], c->r[0], &h);
    c->r[1] = h;
    return RL_OK;
}

static int svc_map_memory_block(rl_ctx *c, ctr_thread *t)
{
    ctr_memblock *b = ctr_handle_kind(t, c->r[0], CTR_K_MEMBLOCK);
    uint32_t result = b ? ctr_memblock_map(b, c->r[1], c->r[2]) : CTR_INVALID_HANDLE;
    if (result == CTR_MEMBLOCK_MAP_ROLLBACK_ERROR)
        return stop(c, "svcMapMemoryBlock: cannot roll back a failed host mapping");
    if (result == CTR_MEMBLOCK_MAP_HOST_ERROR)
        return stop(c, "svcMapMemoryBlock: cannot initialize host mapping");
    c->r[0] = result;
    return RL_OK;
}

static int svc_unmap_memory_block(rl_ctx *c, ctr_thread *t)
{
    ctr_memblock *b = ctr_handle_kind(t, c->r[0], CTR_K_MEMBLOCK);
    c->r[0] = b ? ctr_memblock_unmap(b, c->r[1]) : CTR_INVALID_HANDLE;
    return RL_OK;
}

static int svc_create_arbiter(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    new_counted(c, CTR_K_ARBITER, sizeof(ctr_obj), 8);
    return RL_OK;
}

enum { ARB_SIGNAL, ARB_WAIT_LT, ARB_DEC_WAIT_LT, ARB_WAIT_LT_TIMEOUT, ARB_DEC_WAIT_LT_TIMEOUT };

static int svc_arbitrate(rl_ctx *c, ctr_thread *t)
{
    ctr_obj *a = ctr_handle_kind(t, c->r[0], CTR_K_ARBITER);
    uint32_t addr = c->r[1], type = c->r[2];
    int32_t value = (int32_t)c->r[3];
    if (!a) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    if (type > ARB_DEC_WAIT_LT_TIMEOUT) {
        c->r[0] = CTR_INVALID_ENUM;
        return RL_OK;
    }
    if (addr & 3u || !ctr_mem_ok(addr, 4, type == ARB_DEC_WAIT_LT || type == ARB_DEC_WAIT_LT_TIMEOUT)) {
        c->r[0] = CTR_INVALID_ADDRESS;
        return RL_OK;
    }
    if (type == ARB_SIGNAL) {
        for (int32_t n = 0; value < 0 || n < value; n++) {
            ctr_thread *best = NULL;
            for (ctr_thread *x = ctr_p.threads; x; x = x->next)
                if (x->state == CTR_TS_WAITING && !x->wdone && x->warb == a && x->waddr == addr &&
                    (!best || x->prio < best->prio || (x->prio == best->prio && x->seq < best->seq)))
                    best = x;
            if (!best)
                break;
            ctr_wake(best, CTR_OK, 0);
        }
        c->r[0] = CTR_OK;
        return RL_OK;
    }
    int32_t v = (int32_t)ctr_read32(addr);
    if (v >= value) {
        c->r[0] = CTR_OK;
        return RL_OK;
    }
    if (type == ARB_DEC_WAIT_LT || type == ARB_DEC_WAIT_LT_TIMEOUT)
        ctr_write32(addr, (uint32_t)(v - 1));
    bool timed = type == ARB_WAIT_LT_TIMEOUT || type == ARB_DEC_WAIT_LT_TIMEOUT;
    int64_t ns = timed ? s64(c->r[4], c->r[5]) : -1;
    if (timed && ns == 0) {
        c->r[0] = CTR_TIMEOUT;
        return RL_OK;
    }
    t->wn = 0;
    t->warb = a;
    t->waddr = addr;
    t->wdone = false;
    ctr_obj_ref(a);
    t->arb_ref = a;
    ctr_block(t, ctr_deadline(ns));
    ctr_release_wait_refs(t);
    c->r[0] = t->wresult;
    return RL_OK;
}

static int svc_close_handle(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    uint32_t result = ctr_handle_close(c->r[0]);
    if (result == CTR_INVALID_ADDRESS_STATE)
        return stop(c, "svcCloseHandle: guest IPC mappings could not be released");
    c->r[0] = result;
    return RL_OK;
}

/** @brief Waits on the objects of handles hs; the result in *res and the index of the ready one in *index. */
static int wait_on(ctr_thread *t, const uint32_t *hs, int32_t n, bool all, int64_t ns, uint32_t *res, int32_t *index)
{
    *index = -1;
    if (n < 0 || n > CTR_WAIT_MAX) {
        *res = CTR_OUT_OF_RANGE;
        return RL_OK;
    }
    for (int32_t i = 0; i < n; i++) {
        ctr_obj *o = ctr_handle_get(t, hs[i]);
        if (!o || o->kind == CTR_K_ARBITER || o->kind == CTR_K_MEMBLOCK || o->kind == CTR_K_RESLIMIT) {
            *res = CTR_INVALID_HANDLE;
            return RL_OK;
        }
        t->wobj[i] = o;
    }
    for (int32_t i = 0; i < n; ++i) {
        const char *error = ctr_dsp_wait(t->wobj[i]);
        if (error)
            return stop(t->c, error);
    }
    t->wn = n;
    t->wall = all;
    bool any = false, every = true;
    int32_t first = -1;
    for (int32_t i = 0; i < n; i++) {
        bool r = ctr_obj_ready(t->wobj[i], t);
        every = every && r;
        if (r && first < 0)
            first = i;
        any = any || r;
    }
    if (all && every) {
        for (int32_t i = 0; i < n; i++)
            ctr_obj_acquire(t->wobj[i], t);
        t->wn = 0;
        *res = CTR_OK;
        *index = 0;
        return RL_OK;
    }
    if (n && !all && any) {
        ctr_obj_acquire(t->wobj[first], t);
        t->wn = 0;
        *res = CTR_OK;
        *index = first;
        return RL_OK;
    }
    if (ns == 0) {
        t->wn = 0;
        *res = CTR_TIMEOUT;
        return RL_OK;
    }
    for (int32_t i = 0; i < n; i++)
        ctr_obj_ref(t->wobj[i]);
    t->wait_refs = n;
    t->wdone = false;
    t->warb = NULL;
    ctr_block(t, ctr_deadline(ns));
    ctr_release_wait_refs(t);
    *res = t->wresult;
    *index = t->windex;
    return RL_OK;
}

static int svc_wait1(rl_ctx *c, ctr_thread *t)
{
    uint32_t h = c->r[0], res;
    int32_t index;
    int progress = wait_on(t, &h, 1, false, s64(c->r[2], c->r[3]), &res, &index);
    if (progress != RL_OK)
        return progress;
    c->r[0] = res;
    return RL_OK;
}

static int svc_wait_n(rl_ctx *c, ctr_thread *t)
{
    int32_t n = (int32_t)c->r[2];
    uint32_t hs[CTR_WAIT_MAX];
    if (n < 0 || n > CTR_WAIT_MAX) {
        c->r[0] = CTR_OUT_OF_RANGE;
        return RL_OK;
    }
    if (!ctr_read(c->r[1], hs, (uint32_t)n * 4u)) {
        c->r[0] = CTR_INVALID_ADDRESS;
        return RL_OK;
    }
    for (int32_t i = 0; i < n; i++)
        hs[i] = rl_guest_order32(hs[i]);
    uint32_t res;
    int32_t index;
    int progress = wait_on(t, hs, n, c->r[3] != 0, s64(c->r[0], c->r[4]), &res, &index);
    if (progress != RL_OK)
        return progress;
    c->r[0] = res;
    c->r[1] = (uint32_t)index;
    return RL_OK;
}

static int svc_duplicate(rl_ctx *c, ctr_thread *t)
{
    ctr_obj *o = ctr_handle_get(t, c->r[1]);
    uint32_t h = 0;
    c->r[0] = o ? ctr_handle_add(o, &h) : CTR_INVALID_HANDLE;
    c->r[1] = h;
    return RL_OK;
}

static int svc_tick(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    uint64_t v = ctr_ticks();
    c->r[0] = (uint32_t)v;
    c->r[1] = (uint32_t)(v >> 32);
    return RL_OK;
}

static int svc_handle_info(rl_ctx *c, ctr_thread *t)
{
    ctr_obj *o = ctr_handle_get(t, c->r[1]);
    uint32_t type = c->r[2];
    if (!o) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    if ((type == 0 && o->kind == CTR_K_PROCESS) || type == 0x32107) {
        c->r[0] = CTR_OK;
        out64(c, 0);
        return RL_OK;
    }
    if (type == 1) {
        c->r[0] = CTR_OK;
        out64(c, o->refs);
        return RL_OK;
    }
    char what[96];
    snprintf(what, sizeof what, "svcGetHandleInfo type %u on a %s is not implemented", type, ctr_kind_name(o->kind));
    return stop(c, what);
}

static int svc_system_info(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    uint32_t type = c->r[1], param = c->r[2];
    if (type >= 0x10000) {
        c->r[0] = CTR_INVALID_ENUM;
        return RL_OK;
    }
    if (type == 0 && param <= 3) {
        c->r[0] = CTR_OK;
        out64(c, param == 0 || param == 1 ? ctr_p.committed : 0);
        return RL_OK;
    }
    if (type == 26) {
        c->r[0] = CTR_OK;
        out64(c, 5);
        return RL_OK;
    }
    char what[80];
    snprintf(what, sizeof what, "svcGetSystemInfo type %u (param %u) is not implemented", type, param);
    return stop(c, what);
}

static int svc_process_info(rl_ctx *c, ctr_thread *t)
{
    uint32_t type = c->r[2];
    if (!ctr_handle_kind(t, c->r[1], CTR_K_PROCESS)) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    if (type >= 0x10000) {
        c->r[0] = CTR_INVALID_ENUM;
        return RL_OK;
    }
    if (type == 0 || type == 2) {
        c->r[0] = CTR_OK;
        out64(c, ctr_p.committed);
        return RL_OK;
    }
    if (type >= 4 && type <= 8) {
        c->r[0] = CTR_OK;
        uint64_t value = type == 4 ? ctr_p.handle_count : type == 5 ? ctr_p.handle_peak :
                         type == 7 ? ctr_p.current[2] : 0;
        out64(c, value);
        return RL_OK;
    }
    if (type >= 9 && type <= 18) {
        c->r[0] = 0xD8E007EDu;
        return RL_OK;
    }
    if (type == 19) {
        c->r[0] = CTR_OK;
        out64(c, 0x100u);
        return RL_OK;
    }
    if (type == 20) {
        c->r[0] = CTR_OK;
        out64(c, ctr_linear_phys_offset());
        return RL_OK;
    }
    char what[64];
    snprintf(what, sizeof what, "svcGetProcessInfo type %u is not implemented", type);
    return stop(c, what);
}

static int svc_thread_info(rl_ctx *c, ctr_thread *t)
{
    c->r[0] = ctr_handle_kind(t, c->r[1], CTR_K_THREAD) ? 0xD8E007EDu : CTR_INVALID_HANDLE;
    return RL_OK;
}

static ctr_guest_port *find_guest_port(const char *name)
{
    for (uint32_t i = 1; i < ctr_p.handle_cap; i++) {
        ctr_obj *o = ctr_p.handles[i];
        if (!o || o->kind != CTR_K_PORT_SERVER)
            continue;
        ctr_guest_port *server = (ctr_guest_port *)o;
        if (server->name[0] && strcmp(server->name, name) == 0)
            return server->peer;
    }
    return NULL;
}

static int svc_connect(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    char name[13] = { 0 };
    for (uint32_t i = 0; i < 12; i++) {
        uint8_t b = 0;
        if (!ctr_read(c->r[1] + i, &b, 1)) {
            c->r[0] = CTR_INVALID_ADDRESS;
            return RL_OK;
        }
        name[i] = (char)b;
        if (!b)
            break;
    }
    if (strcmp(name, "srv:") != 0) {
        ctr_guest_port *port = find_guest_port(name);
        if (port) {
            uint32_t h = 0;
            c->r[0] = ctr_guest_port_connect(port, &h);
            c->r[1] = h;
            return RL_OK;
        }
        char what[64];
        snprintf(what, sizeof what, "svcConnectToPort \"%s\": the port is not implemented", name);
        return stop(c, what);
    }
    ctr_session *s = ctr_session_new(&ctr_srv_port);
    uint32_t h = 0;
    c->r[0] = s ? ctr_handle_add(&s->o, &h) : CTR_OUT_OF_MEMORY;
    c->r[1] = h;
    if (s)
        ctr_obj_unref(&s->o);
    return RL_OK;
}

static bool clear_guest_ipc_maps(ctr_guest_session *s)
{
    while (s->mapped_count) {
        const ctr_ipc_mapping *m = &s->mapped[s->mapped_count - 1u];
        if (!ctr_p.vm_ready && ctr_p.exiting)
            ctr_obj_unref(m->shared_owner);
        else if (!ctr_ipc_unmap(m))
            return false;
        s->mapped_count--;
    }
    return true;
}

static void finish_guest_ipc(ctr_guest_session *s, uint32_t result)
{
    ctr_thread *request = s->request;
    if (request) {
        s->request = request->ipc_next;
        if (!s->request)
            s->request_tail = NULL;
        request->ipc_next = NULL;
    }
    if (s->receiver) {
        s->receiver->ipc_received--;
        s->receiver = NULL;
    }
    if (request)
        ctr_wake(request, result, -1);
}

bool ctr_guest_session_disconnect(ctr_obj *o)
{
    ctr_guest_session *s = (ctr_guest_session *)o;
    ctr_guest_session *peer = s->peer;
    if (!peer)
        return true;
    ctr_guest_session *server = o->kind == CTR_K_GUEST_SERVER ? s : peer;
    if (!clear_guest_ipc_maps(server))
        return false;
    s->peer = NULL;
    peer->peer = NULL;
    while (server->request)
        finish_guest_ipc(server, CTR_SESSION_CLOSED);
    ctr_obj_signaled(&server->o);
    if (server->port) {
        ctr_guest_port *port = server->port;
        server->port = NULL;
        port->active--;
        ctr_srv_ports_wake();
        ctr_obj_unref(&port->o);
    }
    if (server->queued_on) {
        ctr_guest_session **at = &server->queued_on->pending;
        while (*at != server)
            at = &(*at)->next_pending;
        *at = server->next_pending;
        server->queued_on = NULL;
        server->next_pending = NULL;
        ctr_obj_unref(&server->o);
    }
    return true;
}

static void drop_guest_session(ctr_obj *o)
{
    if (!ctr_guest_session_disconnect(o))
        rl_stop("3ds", "discarding a session with live IPC mappings");
}

static uint32_t new_guest_session(ctr_guest_session **server, ctr_guest_session **client)
{
    *server = ctr_obj_new(CTR_K_GUEST_SERVER, sizeof **server);
    *client = ctr_obj_new(CTR_K_GUEST_CLIENT, sizeof **client);
    if (!*server || !*client) {
        ctr_obj_unref(*server ? &(*server)->o : NULL);
        ctr_obj_unref(*client ? &(*client)->o : NULL);
        return CTR_OUT_OF_MEMORY;
    }
    (*server)->peer = *client;
    (*client)->peer = *server;
    (*server)->o.drop = drop_guest_session;
    (*client)->o.drop = drop_guest_session;
    return CTR_OK;
}

void ctr_guest_port_close(ctr_obj *o)
{
    ctr_guest_port *server = (ctr_guest_port *)o;
    if (!server->peer)
        return;
    ctr_guest_port *client = server->peer;
    server->peer = NULL;
    client->peer = NULL;
    while (server->pending) {
        ctr_guest_session *session = server->pending;
        server->pending = session->next_pending;
        session->next_pending = NULL;
        session->queued_on = NULL;
        ctr_obj_unref(&session->o);
    }
    ctr_obj_signaled(o);
    ctr_srv_ports_wake();
    ctr_obj_unref(&client->o);
}

static int svc_create_guest_port(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    char name[9] = {0};
    uint32_t addr = c->r[2], limit = c->r[3];
    if (!limit || limit > INT16_MAX)
        return stop(c, "svcCreatePort: unsupported session limit");
    if (addr) {
        size_t n = 0;
        for (; n < sizeof name; n++) {
            if (!ctr_read(addr + (uint32_t)n, &name[n], 1)) {
                c->r[0] = CTR_INVALID_ADDRESS;
                return RL_OK;
            }
            if (!name[n])
                break;
        }
        if (!n || n == sizeof name || strcmp(name, "srv:") == 0 || find_guest_port(name))
            return stop(c, "svcCreatePort: empty, overlong, duplicate or reserved name");
    }
    uint32_t sh, ch;
    c->r[0] = ctr_guest_port_create(name, limit, &sh, &ch);
    c->r[1] = sh;
    c->r[2] = ch;
    return RL_OK;
}

uint32_t ctr_guest_port_create(const char name[9], uint32_t limit, uint32_t *out_server, uint32_t *out_client)
{
    *out_server = *out_client = 0;
    if (!limit || limit > INT16_MAX)
        return CTR_WRONG_ARG;
    ctr_guest_port *server = ctr_obj_new(CTR_K_PORT_SERVER, sizeof *server);
    ctr_guest_port *client = ctr_obj_new(CTR_K_PORT_CLIENT, sizeof *client);
    uint32_t sh = 0, ch = 0, result = CTR_OUT_OF_MEMORY;
    if (server && client) {
        memcpy(server->name, name, sizeof server->name);
        client->limit = limit;
        client->peer = server;
        server->peer = client;
        server->o.drop = ctr_guest_port_close;
        ctr_obj_ref(&client->o);
        result = ctr_handle_add(&server->o, &sh);
        if (result == CTR_OK)
            result = ctr_handle_add(&client->o, &ch);
        if (result != CTR_OK && sh)
            ctr_handle_close(sh);
    }
    ctr_obj_unref(server ? &server->o : NULL);
    ctr_obj_unref(client ? &client->o : NULL);
    *out_server = result == CTR_OK ? sh : 0;
    *out_client = ch;
    return result;
}

uint32_t ctr_guest_port_connect(ctr_guest_port *port, uint32_t *handle)
{
    if (!port->peer)
        return CTR_SESSION_CLOSED;
    if (port->active >= port->limit)
        return 0xD0401834u;
    ctr_guest_session *server, *client;
    uint32_t result = new_guest_session(&server, &client);
    if (result != CTR_OK)
        return result;
    result = ctr_handle_add(&client->o, handle);
    if (result == CTR_OK) {
        server->port = port;
        ctr_obj_ref(&port->o);
        port->active++;
        server->queued_on = port->peer;
        ctr_guest_session **tail = &port->peer->pending;
        while (*tail)
            tail = &(*tail)->next_pending;
        *tail = server;
        ctr_obj_signaled(&port->peer->o);
    } else {
        ctr_obj_unref(&server->o);
    }
    ctr_obj_unref(&client->o);
    return result;
}

static int svc_session_to_port(rl_ctx *c, ctr_thread *t)
{
    ctr_guest_port *port = ctr_handle_kind(t, c->r[1], CTR_K_PORT_CLIENT);
    uint32_t h = 0;
    if (port && !port->peer)
        return stop(c, "svcCreateSessionToPort: server port closed");
    c->r[0] = port ? ctr_guest_port_connect(port, &h) : CTR_INVALID_HANDLE;
    c->r[1] = h;
    return RL_OK;
}

static int svc_accept_guest_session(rl_ctx *c, ctr_thread *t)
{
    ctr_guest_port *port = ctr_handle_kind(t, c->r[1], CTR_K_PORT_SERVER);
    uint32_t h = 0;
    ctr_guest_session *s = port ? port->pending : NULL;
    c->r[0] = s ? ctr_handle_add(&s->o, &h) : port ? 0xD8401823u : CTR_INVALID_HANDLE;
    if (c->r[0] == CTR_OK) {
        port->pending = s->next_pending;
        s->next_pending = NULL;
        s->queued_on = NULL;
        ctr_obj_unref(&s->o);
    }
    c->r[1] = h;
    return RL_OK;
}

static int svc_create_guest_session(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    ctr_guest_session *server, *client;
    uint32_t sh = 0, ch = 0, result = new_guest_session(&server, &client);
    if (result == CTR_OK) {
        result = ctr_handle_add(&server->o, &sh);
        if (result == CTR_OK)
            result = ctr_handle_add(&client->o, &ch);
        if (result != CTR_OK && sh)
            ctr_handle_close(sh);
        ctr_obj_unref(&server->o);
        ctr_obj_unref(&client->o);
    }
    c->r[0] = result;
    c->r[1] = result == CTR_OK ? sh : 0;
    c->r[2] = ch;
    return RL_OK;
}

#define GUEST_IPC_WORDS 64u

static bool guest_ipc_static(uint32_t d)
{
    return (d & 0x3FFu) == 2u;
}

static bool guest_ipc_mapped(uint32_t d)
{
    return (d & 0x9u) == 8u && (d & 6u);
}

static uint32_t guest_ipc_read(const ctr_thread *from, uint32_t cmd[GUEST_IPC_WORDS])
{
    const uint32_t addr = ctr_cmdbuf(from);
    uint32_t head;
    if (!ctr_read(addr, &head, sizeof head))
        return 0;
    const uint32_t hdr = rl_guest_order32(head);
    const uint32_t first = 1u + ctr_ipc_normal(hdr), end = first + ctr_ipc_translate(hdr);
    if (end > GUEST_IPC_WORDS || ctr_ipc_id(hdr) == 0xFFFFu || !ctr_read(addr, cmd, end * 4u))
        return 0;
    for (uint32_t i = 0; i < end; i++)
        cmd[i] = rl_guest_order32(cmd[i]);
    if (cmd[0] != hdr)
        return 0;
    for (uint32_t i = first; i < end;) {
        const uint32_t d = cmd[i++];
        if (guest_ipc_static(d) || guest_ipc_mapped(d)) {
            if (i == end)
                return 0;
            i++;
        } else {
            const uint32_t count = (d >> 26) + 1u, kind = d & 0x03FFFFFFu;
            if (count > end - i || (kind != 0 && kind != 0x10u && (kind != 0x20u || count != 1)))
                return 0;
            i += count;
        }
    }
    return end;
}

static bool prepare_guest_ipc_maps(ctr_guest_session *s, uint32_t *cmd, uint32_t first, uint32_t n,
                                   bool reply, const char **failure)
{
    uint32_t maps = 0;
    for (uint32_t i = first; i < n;) {
        uint32_t d = cmd[i++];
        if (guest_ipc_mapped(d)) {
            uint32_t address = cmd[i];
            if (reply) {
                if (maps >= s->mapped_count)
                    return false;
                const ctr_ipc_mapping *m = &s->mapped[maps];
                if (m->target != address || m->descriptor != d ||
                    !ctr_mem_ok(address, d >> 4, false) ||
                    ((d & 4u) && !ctr_ipc_can_copy_back(m)))
                    return false;
            } else {
                if (s->mapped_count >= CTR_IPC_MAP_MAX)
                    return false;
                ctr_ipc_mapping *m = &s->mapped[s->mapped_count];
                bool ok = ctr_ipc_map(m, address, d);
                if (m->target)
                    s->mapped_count++;
                if (!ok) {
                    *failure = m->failure;
                    return false;
                }
                cmd[i] = m->target;
            }
            maps++;
            i++;
        } else if (guest_ipc_static(d)) {
            i++;
        } else {
            i += (d >> 26) + 1u;
        }
    }
    return !reply || maps == s->mapped_count;
}

static bool guest_ipc_copy(ctr_guest_session *s, ctr_thread *from, const ctr_thread *to, bool reply,
                           const char **failure)
{
    uint32_t cmd[GUEST_IPC_WORDS];
    const uint32_t n = guest_ipc_read(from, cmd), addr = ctr_cmdbuf(to);
    if (!n || !ctr_mem_ok(addr, n * 4u, true))
        return false;
    const uint32_t first = 1u + ctr_ipc_normal(cmd[0]);
    uint32_t static_target[GUEST_IPC_WORDS], max_size = 0;
    for (uint32_t i = first; i < n;) {
        const uint32_t d = cmd[i++];
        if (!guest_ipc_static(d)) {
            i += guest_ipc_mapped(d) ? 1u : (d >> 26) + 1u;
            continue;
        }
        const uint32_t slot = (d >> 10) & 0xFu, size = d >> 14;
        const uint32_t entry = to->tls + 0x180u + 8u * slot;
        uint32_t words[2];
        if (!ctr_read(entry, words, sizeof words))
            return false;
        const uint32_t target = rl_guest_order32(words[1]);
        if ((rl_guest_order32(words[0]) >> 14) < size || !ctr_mem_ok(cmd[i], size, false) ||
            !ctr_mem_ok(target, size, true))
            return false;
        static_target[i++] = target;
        if (size > max_size)
            max_size = size;
    }
    uint8_t *buffer = max_size ? malloc(max_size) : NULL;
    if (max_size && !buffer)
        return false;
    if (!prepare_guest_ipc_maps(s, cmd, first, n, reply, failure))
        goto fail;
    uint32_t mapped = 0;
    for (uint32_t i = first; i < n;) {
        const uint32_t d = cmd[i++];
        if (guest_ipc_static(d)) {
            const uint32_t size = d >> 14, target = static_target[i];
            if (size && (!ctr_read(cmd[i], buffer, size) || !ctr_write(target, buffer, size)))
                goto fail;
            cmd[i++] = target;
            continue;
        }
        if (guest_ipc_mapped(d)) {
            if (reply) {
                const ctr_ipc_mapping *m = &s->mapped[mapped++];
                if ((d & 4u) && !ctr_ipc_copy_back(m))
                    goto fail;
            }
            i++;
            continue;
        }
        const uint32_t count = (d >> 26) + 1u;
        if (d == 0x20u) {
            cmd[i++] = ctr_p.pid;
            continue;
        }
        for (uint32_t k = 0; k < count; k++, i++) {
            uint32_t source = cmd[i], target = 0;
            ctr_obj *o = source ? ctr_handle_get(from, source) : NULL;
            if (o && ctr_handle_add(o, &target) == CTR_OK && (d & 0x10u) &&
                source != CTR_CUR_THREAD && source != CTR_CUR_PROCESS && ctr_handle_close(source) != CTR_OK) {
                ctr_handle_close(target);
                goto fail;
            }
            cmd[i] = target;
        }
    }
    for (uint32_t i = 0; i < n; i++)
        cmd[i] = rl_guest_order32(cmd[i]);
    if (!ctr_write(addr, cmd, n * 4u))
        goto fail;
    free(buffer);
    return !reply || clear_guest_ipc_maps(s);

fail:
    free(buffer);
    if (!reply && !clear_guest_ipc_maps(s)) {
        rl_log(RL_LOG_ERROR, "3ds", "retaining guest IPC mappings that could not be released");
        *failure = "cannot roll back guest request IPC mappings";
    }
    return false;
}

static int send_guest_ipc(rl_ctx *c, ctr_thread *t, ctr_guest_session *client)
{
    ctr_guest_session *server = client->peer;
    if (!server) {
        c->r[0] = CTR_SESSION_CLOSED;
        return RL_OK;
    }
    uint32_t cmd[GUEST_IPC_WORDS];
    if (!guest_ipc_read(t, cmd))
        return stop(c, "svcSendSyncRequest: unsupported guest IPC header or translation descriptors");
    t->wn = 0;
    t->warb = NULL;
    t->wdone = false;
    t->ipc_next = NULL;
    if (server->request_tail)
        server->request_tail->ipc_next = t;
    else
        server->request = t;
    server->request_tail = t;
    if (!server->receiver)
        ctr_obj_signaled(&server->o);
    ctr_block(t, 0);
    c->r[0] = t->wresult;
    return RL_OK;
}

static int svc_guest_reply_receive(rl_ctx *c, ctr_thread *t)
{
    const uint32_t count = c->r[2], target = c->r[3];
    uint32_t handles[CTR_WAIT_MAX];
    if (count > CTR_WAIT_MAX || (!count && !target))
        return stop(c, "svcReplyAndReceive: unsupported guest wait set");
    if (count && !ctr_read(c->r[1], handles, count * 4u)) {
        c->r[0] = CTR_INVALID_ADDRESS;
        return RL_OK;
    }
    for (uint32_t i = 0; i < count; i++) {
        handles[i] = rl_guest_order32(handles[i]);
        ctr_obj *wait = ctr_handle_get(t, handles[i]);
        if (!wait || (wait->kind != CTR_K_GUEST_SERVER && wait->kind != CTR_K_PORT_SERVER)) {
            c->r[0] = CTR_INVALID_HANDLE;
            return RL_OK;
        }
    }
    if (target) {
        ctr_guest_session *server = ctr_handle_kind(t, target, CTR_K_GUEST_SERVER);
        if (!server) {
            c->r[0] = CTR_INVALID_HANDLE;
            return RL_OK;
        }
        if (!server->peer) {
            c->r[0] = CTR_SESSION_CLOSED;
            c->r[1] = UINT32_MAX;
            return RL_OK;
        }
        if (!server->request || server->receiver != t)
            return stop(c, "svcReplyAndReceive: no guest request received by this thread");
        if (!guest_ipc_copy(server, t, server->request, true, NULL))
            return stop(c, "svcReplyAndReceive: unsupported or inaccessible guest reply");
        finish_guest_ipc(server, CTR_OK);
        if (server->request)
            ctr_obj_signaled(&server->o);
    }
    while (count) {
        uint32_t result;
        int32_t index;
        int progress = wait_on(t, handles, (int32_t)count, false, -1, &result, &index);
        if (progress != RL_OK)
            return progress;
        c->r[0] = result;
        if (result != CTR_OK) {
            c->r[1] = (uint32_t)index;
            return RL_OK;
        }
        if ((uint32_t)index >= count)
            return stop(c, "svcReplyAndReceive: invalid ready index");
        uint32_t handle = handles[index];
        ctr_obj *ready = ctr_handle_get(t, handle);
        if (!ready) {
            c->r[0] = CTR_INVALID_HANDLE;
            return RL_OK;
        }
        if (ready->kind == CTR_K_PORT_SERVER) {
            ctr_guest_port *port = (ctr_guest_port *)ready;
            if (port->pending) {
                c->r[1] = (uint32_t)index;
                return RL_OK;
            }
            if (!port->peer)
                return stop(c, "svcReplyAndReceive: server port disconnected");
            continue;
        }
        if (ready->kind != CTR_K_GUEST_SERVER) {
            c->r[0] = CTR_INVALID_HANDLE;
            return RL_OK;
        }
        ctr_guest_session *server = (ctr_guest_session *)ready;
        if (!server->peer) {
            c->r[0] = CTR_SESSION_CLOSED;
            c->r[1] = (uint32_t)index;
            return RL_OK;
        }
        if (server->request && !server->receiver) {
            const char *failure = NULL;
            if (!guest_ipc_copy(server, server->request, t, false, &failure)) {
                if (!failure)
                    return stop(c, "svcReplyAndReceive: unsupported or inaccessible guest request");
                char what[96];
                snprintf(what, sizeof what, "svcReplyAndReceive: %s", failure);
                return stop(c, what);
            }
            server->receiver = t;
            t->ipc_received++;
            c->r[1] = (uint32_t)index;
            return RL_OK;
        }
    }
    c->r[0] = CTR_OK;
    c->r[1] = 0;
    return RL_OK;
}

static int svc_send_sync(rl_ctx *c, ctr_thread *t)
{
    ctr_guest_session *client = ctr_handle_kind(t, c->r[0], CTR_K_GUEST_CLIENT);
    if (client)
        return send_guest_ipc(c, t, client);
    ctr_session *s = ctr_handle_kind(t, c->r[0], CTR_K_SESSION);
    if (!s) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    uint32_t res = CTR_OK;
    int r = ctr_ipc_request(c, t, s, &res);
    if (r == RL_OK)
        c->r[0] = res;
    return r;
}

static int svc_open_process(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    uint32_t h = 0;
    c->r[0] = c->r[1] == ctr_p.pid ? ctr_handle_add(&ctr_p.o, &h) : 0xD9001818u;
    c->r[1] = h;
    return RL_OK;
}

static int svc_open_thread(rl_ctx *c, ctr_thread *t)
{
    if (!c->r[1])
        return stop(c, "svcOpenThread: process handle zero is not implemented");
    if (!ctr_handle_kind(t, c->r[1], CTR_K_PROCESS)) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    for (ctr_thread *x = ctr_p.threads; x; x = x->next) {
        if (x->id != c->r[2])
            continue;
        if (x->state == CTR_TS_DEAD)
            return stop(c, "svcOpenThread: reopening an exited thread is not implemented");
        uint32_t h = 0;
        c->r[0] = ctr_handle_add(&x->o, &h);
        c->r[1] = h;
        return RL_OK;
    }
    c->r[0] = 0xD9001819u;
    return RL_OK;
}

static int svc_process_id(rl_ctx *c, ctr_thread *t)
{
    bool ok = ctr_handle_kind(t, c->r[1], CTR_K_PROCESS) != NULL;
    c->r[0] = ok ? CTR_OK : CTR_INVALID_HANDLE;
    c->r[1] = ok ? ctr_p.pid : 0;
    return RL_OK;
}

static int svc_process_id_of_thread(rl_ctx *c, ctr_thread *t)
{
    bool ok = ctr_handle_kind(t, c->r[1], CTR_K_THREAD) != NULL;
    c->r[0] = ok ? CTR_OK : CTR_INVALID_HANDLE;
    c->r[1] = ok ? ctr_p.pid : 0;
    return RL_OK;
}

static int svc_thread_id(rl_ctx *c, ctr_thread *t)
{
    ctr_thread *x = ctr_handle_kind(t, c->r[1], CTR_K_THREAD);
    c->r[0] = x ? CTR_OK : CTR_INVALID_HANDLE;
    c->r[1] = x ? x->id : 0;
    return RL_OK;
}

static int svc_resource_limit(rl_ctx *c, ctr_thread *t)
{
    uint32_t h = 0;
    c->r[0] = ctr_handle_kind(t, c->r[1], CTR_K_PROCESS) ? ctr_handle_add(&ctr_p.reslimit, &h) : CTR_INVALID_HANDLE;
    c->r[1] = h;
    return RL_OK;
}

static int limit_values(rl_ctx *c, ctr_thread *t, bool current)
{
    if (!ctr_handle_kind(t, c->r[1], CTR_K_RESLIMIT)) {
        c->r[0] = CTR_INVALID_HANDLE;
        return RL_OK;
    }
    uint32_t values = c->r[0], names = c->r[2];
    int32_t n = (int32_t)c->r[3];
    for (int32_t i = 0; i < n; i++) {
        uint32_t k = ctr_read32(names + 4u * (uint32_t)i);
        if (k >= CTR_RL_COUNT) {
            c->r[0] = CTR_INVALID_ENUM;
            return RL_OK;
        }
        uint64_t v = current ? (k == 1 ? ctr_p.committed : ctr_p.current[k]) : ctr_p.limit[k];
        ctr_write32(values + 8u * (uint32_t)i, (uint32_t)v);
        ctr_write32(values + 8u * (uint32_t)i + 4u, (uint32_t)(v >> 32));
    }
    c->r[0] = CTR_OK;
    return RL_OK;
}

static int svc_limit_values(rl_ctx *c, ctr_thread *t) { return limit_values(c, t, false); }
static int svc_current_values(rl_ctx *c, ctr_thread *t) { return limit_values(c, t, true); }

static int svc_break(rl_ctx *c, ctr_thread *t)
{
    static const char *const reasons[] = { "panic", "assert", "user" };
    uint32_t r = c->r[0];
    char what[96];
    snprintf(what, sizeof what, "svcBreak (%s, reason %u) in thread %u", r < 3 ? reasons[r] : "unknown", r, t->id);
    return stop(c, what);
}

static int svc_debug_string(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    uint32_t len = c->r[1];
    char buf[4097];
    if (len > 4096)
        len = 4096;
    if (!ctr_read(c->r[0], buf, len)) {
        c->r[0] = CTR_INVALID_ADDRESS;
        return RL_OK;
    }
    buf[len] = 0;
    if (ctr_p.debug_out)
        ctr_p.debug_out(buf, len);
    while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
        buf[--len] = 0;
    rl_log(RL_LOG_INFO, "3ds debug", "%s", buf);
    c->r[0] = CTR_OK;
    return RL_OK;
}

static int svc_cache(rl_ctx *c, ctr_thread *t)
{
    c->r[0] = ctr_handle_kind(t, c->r[0], CTR_K_PROCESS) ? CTR_OK : CTR_INVALID_HANDLE;
    return RL_OK;
}

static int svc_process_list(rl_ctx *c, ctr_thread *t)
{
    (void)t;
    const uint32_t addr = c->r[1];
    const bool write = (int32_t)c->r[2] > 0;
    const uint32_t pid = rl_guest_order32(ctr_p.pid);
    const bool valid = write ? ctr_write(addr, &pid, sizeof pid) : ctr_mem_ok(addr, 1, false);
    c->r[0] = valid ? CTR_OK : CTR_INVALID_POINTER;
    c->r[1] = valid && write ? 1 : 0;
    return RL_OK;
}

/// coverage: 3ds/svc 0x01 0x02 0x03 0x08 0x09 0x0A 0x0B 0x0C 0x0D 0x0F 0x11 0x13 0x14 0x15 0x16 0x17 0x18 0x19 0x1A 0x1B 0x1C 0x1D 0x1E 0x1F 0x20 0x21 0x22 0x23 0x24 0x25 0x27 0x28 0x29 0x2A 0x2B 0x2C 0x2D 0x32 0x35 0x36 0x37 0x38 0x39 0x3A 0x3C 0x3D 0x52 0x53 0x54
/// coverage: 3ds/svc 0x0E 0x10 0x26 0x2E 0x2F 0x30 0x31 0x3B 0x4B 0x4C 0x4D 0x4E 0x74
/// coverage: 3ds/svc 0x33 0x34 0x47 0x48 0x49 0x4A 0x4F 0x65 0x70 0x7D
static svc_fn *const g_svcs[256] = {
    [0x01] = svc_control_memory,
    [0x02] = svc_query_memory,
    [0x03] = svc_exit_process,
    [0x08] = svc_create_thread,
    [0x09] = svc_exit_thread,
    [0x0a] = svc_sleep_thread,
    [0x0b] = svc_get_thread_priority,
    [0x0c] = svc_set_thread_priority,
    [0x0d] = svc_get_thread_affinity_mask,
    [0x0e] = svc_native_firm_stub,
    [0x0f] = svc_get_thread_ideal_processor,
    [0x10] = svc_native_firm_stub,
    [0x11] = svc_processor,
    [0x13] = svc_create_mutex,
    [0x14] = svc_release_mutex,
    [0x15] = svc_create_semaphore,
    [0x16] = svc_release_semaphore,
    [0x17] = svc_create_event,
    [0x18] = svc_signal_event,
    [0x19] = svc_clear_event,
    [0x1a] = svc_create_timer,
    [0x1b] = svc_set_timer,
    [0x1c] = svc_cancel_timer,
    [0x1d] = svc_clear_timer,
    [0x1e] = svc_create_memory_block,
    [0x1f] = svc_map_memory_block,
    [0x20] = svc_unmap_memory_block,
    [0x21] = svc_create_arbiter,
    [0x22] = svc_arbitrate,
    [0x23] = svc_close_handle,
    [0x24] = svc_wait1,
    [0x25] = svc_wait_n,
    [0x26] = svc_native_firm_stub,
    [0x27] = svc_duplicate,
    [0x28] = svc_tick,
    [0x29] = svc_handle_info,
    [0x2a] = svc_system_info,
    [0x2b] = svc_process_info,
    [0x2c] = svc_thread_info,
    [0x2d] = svc_connect,
    [0x2e] = svc_native_firm_stub,
    [0x2f] = svc_native_firm_stub,
    [0x30] = svc_native_firm_stub,
    [0x31] = svc_native_firm_stub,
    [0x32] = svc_send_sync,
    [0x33] = svc_open_process,
    [0x34] = svc_open_thread,
    [0x35] = svc_process_id,
    [0x36] = svc_process_id_of_thread,
    [0x37] = svc_thread_id,
    [0x38] = svc_resource_limit,
    [0x39] = svc_limit_values,
    [0x3a] = svc_current_values,
    [0x3b] = svc_native_firm_stub,
    [0x3c] = svc_break,
    [0x3d] = svc_debug_string,
    [0x47] = svc_create_guest_port,
    [0x48] = svc_session_to_port,
    [0x49] = svc_create_guest_session,
    [0x4a] = svc_accept_guest_session,
    [0x4b] = svc_native_firm_stub,
    [0x4c] = svc_native_firm_stub,
    [0x4d] = svc_native_firm_stub,
    [0x4e] = svc_native_firm_stub,
    [0x4f] = svc_guest_reply_receive,
    [0x52] = svc_cache,
    [0x53] = svc_cache,
    [0x54] = svc_cache,
    [0x65] = svc_process_list,
    [0x70] = svc_control_process_memory,
    [0x74] = svc_native_firm_stub,
    [0x7d] = svc_query_process_memory,
};

int rl_3ds_svc(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    uint32_t n = code & 0xFFu;
    ctr_lock();
    ctr_thread *t = ctr_self(c);
    if (ctr_p.exiting || !t)
        ctr_park();
    svc_fn *fn = g_svcs[n];
    int r;
    if (!fn) {
        const char *name = g_names[n];
        char what[96];
        snprintf(what, sizeof what, "svc 0x%02X (%s) is not implemented", n, name ? name : "no such SVC");
        r = stop(c, what);
    } else {
        r = fn(c, t);
        if (r == RL_OK)
            ctr_resched_point(t);
    }
    ctr_unlock();
    return r;
}
