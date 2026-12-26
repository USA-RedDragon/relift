/**
 * @file threads.c
 * @brief The thread and synchronization imports of SceLibKernel, SceThreadmgr
 * and SceThreadmgrCoredumpTime: threads (create, start, exit, delay, wait for
 * the end, the ID), semaphores, mutexes, lightweight mutexes and event
 * flags, with the signatures, attributes and error codes of vita-headers'
 * psp2/kernel/threadmgr.h and psp2common/kernel/threadmgr.h.
 *
 * A wait queue is the waiting threads in the order they began to wait, or
 * by priority when the object was created with SCE_KERNEL_ATTR_THREAD_PRIO.
 * A semaphore serves its queue in order and stops at the first waiter its
 * count cannot satisfy. A timeout pointer holds microseconds; the time left
 * is written back (0 after a timeout).
 *
 * A lightweight mutex keeps its state in the kernel; its work area's first
 * word holds the UID (the console's own layout of the 32-byte work area is
 * not documented publicly).
 */
#include "vita.h"

#include <stdlib.h>
#include <string.h>

/** @brief The host deadline of the timeout pointer at a (0 for none). */
static uint64_t deadline_of(uint32_t a)
{
    return a ? vita_deadline_us(vita_read32(a)) : 0;
}

/** @brief Writes the microseconds left before deadline to a. */
static void left_to(uint32_t a, uint64_t deadline)
{
    if (!a || !deadline)
        return;
    uint64_t now = rl_clock_ns();
    vita_write32(a, now >= deadline ? 0u : (uint32_t)((deadline - now) / 1000u));
}

/** @brief Blocks t on o with the wait's count, pattern and mode; the result. */
static uint32_t wait_on(vita_thread *t, vita_obj *o, uint32_t need, uint32_t bits, uint32_t mode, uint32_t timeout)
{
    if (timeout && vita_read32(timeout) == 0)
        return SCE_KERNEL_ERROR_WAIT_TIMEOUT;
    uint64_t deadline = deadline_of(timeout);
    t->wobj = o;
    t->wneed = need;
    t->wbits = bits;
    t->wmode = mode;
    t->wdone = false;
    vita_block(t, deadline);
    left_to(timeout, deadline);
    return t->wresult;
}

static int result(rl_ctx *c, uint32_t r)
{
    c->r[0] = r;
    return RL_OK;
}

static int create_thread(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_thread *n = NULL;
    return result(c, vita_thread_create(c->r[0], c->r[1], c->r[2], c->r[3], vita_arg(c, 4), &n));
}

static int start_thread(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_thread *n = (vita_thread *)vita_obj_get(c->r[0], VITA_K_THREAD);
    if (!n)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_THREAD_ID);
    return result(c, vita_thread_start(n, c->r[1], c->r[2]));
}

static int exit_thread(rl_ctx *c, vita_thread *t)
{
    t->exit_status = (int32_t)c->r[0];
    return rl_pend_exit_thread(c);
}

static int exit_delete_thread(rl_ctx *c, vita_thread *t)
{
    t->delete_on_exit = true;
    return exit_thread(c, t);
}

static int delay_thread(rl_ctx *c, vita_thread *t)
{
    vita_delay(t, c->r[0]);
    return result(c, SCE_OK);
}

static int wait_thread_end(rl_ctx *c, vita_thread *t)
{
    uint32_t stat = c->r[1], timeout = c->r[2];
    vita_thread *n = (vita_thread *)vita_obj_get(c->r[0], VITA_K_THREAD);
    if (!n)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_THREAD_ID);
    if (n == t)
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_THREAD_ID);
    uint32_t r = SCE_OK;
    int32_t status = n->exit_status;
    if (n->state != VITA_TS_DORMANT) {
        r = wait_on(t, &n->o, 0, 0, 0, timeout);
        status = (int32_t)t->wbits;
    }
    if (r == SCE_OK && stat)
        vita_write32(stat, (uint32_t)status);
    return result(c, r);
}

static int get_thread_id(rl_ctx *c, vita_thread *t) { return result(c, t->o.uid); }

static int create_sema(rl_ctx *c, vita_thread *t)
{
    (void)t;
    int32_t init = (int32_t)c->r[2], max = (int32_t)c->r[3];
    if (max <= 0 || init < 0 || init > max)
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
    char n[VITA_NAME] = "";
    if (c->r[0] && !vita_read_str(c->r[0], n, sizeof n))
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_ADDR);
    vita_sema *s = calloc(1, sizeof *s);
    if (!s || vita_obj_add(&s->o, VITA_K_SEMA, n, c->r[1]) != 0) {
        free(s);
        return result(c, SCE_KERNEL_ERROR_NO_MEMORY);
    }
    s->count = init;
    s->max = max;
    return result(c, s->o.uid);
}

/** @brief Serves the semaphore's queue in order while its count lasts. */
static void sema_serve(vita_sema *s)
{
    for (vita_thread *w; (w = vita_next_waiter(&s->o)) && (int32_t)w->wneed <= s->count;) {
        s->count -= (int32_t)w->wneed;
        vita_wake(w, SCE_OK);
    }
}

static int signal_sema(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_sema *s = (vita_sema *)vita_obj_get(c->r[0], VITA_K_SEMA);
    int32_t n = (int32_t)c->r[1];
    if (!s)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_SEMA_ID);
    if (n <= 0)
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
    if (n > s->max - s->count)
        return result(c, SCE_KERNEL_ERROR_SEMA_OVF);
    s->count += n;
    sema_serve(s);
    return result(c, SCE_OK);
}

static int wait_sema(rl_ctx *c, vita_thread *t)
{
    vita_sema *s = (vita_sema *)vita_obj_get(c->r[0], VITA_K_SEMA);
    int32_t n = (int32_t)c->r[1];
    if (!s)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_SEMA_ID);
    if (n <= 0 || n > s->max)
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
    if (!vita_next_waiter(&s->o) && s->count >= n) {
        s->count -= n;
        return result(c, SCE_OK);
    }
    return result(c, wait_on(t, &s->o, (uint32_t)n, 0, 0, c->r[2]));
}

static int delete_sema(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_obj *o = vita_obj_get(c->r[0], VITA_K_SEMA);
    if (!o)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_SEMA_ID);
    vita_obj_remove(o);
    free(o);
    return result(c, SCE_OK);
}

/** @brief The codes of the mutex kinds: unknown ID, recursive, overflow, underflow, not owned. */
static const uint32_t g_mutex_err[2][5] = {
    { SCE_KERNEL_ERROR_UNKNOWN_MUTEX_ID, SCE_KERNEL_ERROR_MUTEX_RECURSIVE, SCE_KERNEL_ERROR_MUTEX_LOCK_OVF,
      SCE_KERNEL_ERROR_MUTEX_UNLOCK_UDF, SCE_KERNEL_ERROR_MUTEX_NOT_OWNED },
    { SCE_KERNEL_ERROR_UNKNOWN_LW_MUTEX_ID, SCE_KERNEL_ERROR_LW_MUTEX_RECURSIVE, SCE_KERNEL_ERROR_LW_MUTEX_LOCK_OVF,
      SCE_KERNEL_ERROR_LW_MUTEX_UNLOCK_UDF, SCE_KERNEL_ERROR_LW_MUTEX_NOT_OWNED },
};

static uint32_t mutex_new(vita_thread *t, vita_kind kind, uint32_t name, uint32_t attr, int32_t init, uint32_t work,
                          uint32_t *uid)
{
    if (init < 0 || (init > 1 && !(attr & VITA_MUTEX_RECURSIVE)))
        return SCE_KERNEL_ERROR_ILLEGAL_COUNT;
    char n[VITA_NAME] = "";
    if (name && !vita_read_str(name, n, sizeof n))
        return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
    vita_mutex *m = calloc(1, sizeof *m);
    if (!m || vita_obj_add(&m->o, kind, n, attr) != 0) {
        free(m);
        return SCE_KERNEL_ERROR_NO_MEMORY;
    }
    m->count = init;
    m->owner = init ? t : NULL;
    m->work = work;
    *uid = m->o.uid;
    return SCE_OK;
}

static uint32_t mutex_lock(vita_thread *t, vita_mutex *m, int32_t n, uint32_t timeout, bool lw)
{
    const uint32_t *err = g_mutex_err[lw];
    if (n <= 0 || (n > 1 && !(m->o.attr & VITA_MUTEX_RECURSIVE)))
        return SCE_KERNEL_ERROR_ILLEGAL_COUNT;
    if (m->owner == t) {
        if (!(m->o.attr & VITA_MUTEX_RECURSIVE))
            return err[1];
        if (m->count > INT32_MAX - n)
            return err[2];
        m->count += n;
        return SCE_OK;
    }
    if (!m->owner) {
        m->owner = t;
        m->count = n;
        return SCE_OK;
    }
    return wait_on(t, &m->o, (uint32_t)n, 0, 0, timeout);
}

static uint32_t mutex_unlock(vita_thread *t, vita_mutex *m, int32_t n, bool lw)
{
    const uint32_t *err = g_mutex_err[lw];
    if (n <= 0)
        return SCE_KERNEL_ERROR_ILLEGAL_COUNT;
    if (m->owner != t)
        return err[4];
    if (n > m->count)
        return err[3];
    m->count -= n;
    if (m->count)
        return SCE_OK;
    m->owner = NULL;
    vita_thread *w = vita_next_waiter(&m->o);
    if (w) {
        m->owner = w;
        m->count = (int32_t)w->wneed;
        vita_wake(w, SCE_OK);
    }
    return SCE_OK;
}

static int create_mutex(rl_ctx *c, vita_thread *t)
{
    uint32_t uid = 0;
    uint32_t r = mutex_new(t, VITA_K_MUTEX, c->r[0], c->r[1], (int32_t)c->r[2], 0, &uid);
    return result(c, r == SCE_OK ? uid : r);
}

static int lock_mutex(rl_ctx *c, vita_thread *t)
{
    vita_mutex *m = (vita_mutex *)vita_obj_get(c->r[0], VITA_K_MUTEX);
    if (!m)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_MUTEX_ID);
    return result(c, mutex_lock(t, m, (int32_t)c->r[1], c->r[2], false));
}

static int unlock_mutex(rl_ctx *c, vita_thread *t)
{
    vita_mutex *m = (vita_mutex *)vita_obj_get(c->r[0], VITA_K_MUTEX);
    if (!m)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_MUTEX_ID);
    return result(c, mutex_unlock(t, m, (int32_t)c->r[1], false));
}

static int delete_mutex(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_obj *o = vita_obj_get(c->r[0], VITA_K_MUTEX);
    if (!o)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_MUTEX_ID);
    vita_obj_remove(o);
    free(o);
    return result(c, SCE_OK);
}

/** @brief The lightweight mutex whose work area is at work, or NULL. */
static vita_mutex *lw_of(uint32_t work)
{
    if (!work || !vita_mem_ok(work, 4, false))
        return NULL;
    vita_mutex *m = (vita_mutex *)vita_obj_get(vita_read32(work), VITA_K_LWMUTEX);
    return m && m->work == work ? m : NULL;
}

static int create_lw_mutex(rl_ctx *c, vita_thread *t)
{
    uint32_t work = c->r[0];
    if (!work || !vita_mem_ok(work, 0x20, true))
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_ADDR);
    uint32_t uid = 0;
    uint32_t r = mutex_new(t, VITA_K_LWMUTEX, c->r[1], c->r[2], (int32_t)c->r[3], work, &uid);
    if (r != SCE_OK)
        return result(c, r);
    static const uint8_t zero[0x20];
    vita_write(work, zero, sizeof zero);
    vita_write32(work, uid);
    return result(c, SCE_OK);
}

static int lock_lw_mutex(rl_ctx *c, vita_thread *t)
{
    vita_mutex *m = lw_of(c->r[0]);
    if (!m)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_LW_MUTEX_ID);
    return result(c, mutex_lock(t, m, (int32_t)c->r[1], c->r[2], true));
}

static int unlock_lw_mutex(rl_ctx *c, vita_thread *t)
{
    vita_mutex *m = lw_of(c->r[0]);
    if (!m)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_LW_MUTEX_ID);
    return result(c, mutex_unlock(t, m, (int32_t)c->r[1], true));
}

static int delete_lw_mutex(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_mutex *m = lw_of(c->r[0]);
    if (!m)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_LW_MUTEX_ID);
    vita_write32(c->r[0], 0);
    vita_obj_remove(&m->o);
    free(m);
    return result(c, SCE_OK);
}

static int create_event_flag(rl_ctx *c, vita_thread *t)
{
    (void)t;
    char n[VITA_NAME] = "";
    if (c->r[0] && !vita_read_str(c->r[0], n, sizeof n))
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_ADDR);
    vita_evf *e = calloc(1, sizeof *e);
    if (!e || vita_obj_add(&e->o, VITA_K_EVF, n, c->r[1]) != 0) {
        free(e);
        return result(c, SCE_KERNEL_ERROR_NO_MEMORY);
    }
    e->bits = c->r[2];
    return result(c, e->o.uid);
}

/** @brief Whether the flag's bits meet a wait for want in mode. */
static bool evf_test(const vita_evf *e, uint32_t want, uint32_t mode)
{
    return (mode & VITA_EVF_WAITOR) ? (e->bits & want) != 0 : (e->bits & want) == want;
}

/** @brief The clear a met wait's mode asks for. */
static void evf_clear(vita_evf *e, uint32_t want, uint32_t mode)
{
    if (mode & VITA_EVF_WAITCLEAR)
        e->bits = 0;
    else if (mode & VITA_EVF_WAITCLEAR_PAT)
        e->bits &= ~want;
}

/** @brief Whether waiter a is served before b on o. */
static bool before(const vita_obj *o, const vita_thread *a, const vita_thread *b)
{
    if ((o->attr & VITA_ATTR_THREAD_PRIO) && a->prio != b->prio)
        return a->prio < b->prio;
    return a->wseq < b->wseq;
}

static int set_event_flag(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_evf *e = (vita_evf *)vita_obj_get(c->r[0], VITA_K_EVF);
    if (!e)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_EVF_ID);
    e->bits |= c->r[1];
    for (;;) {
        vita_thread *best = NULL;
        for (vita_thread *w = vita_p.threads; w; w = w->next)
            if (w->state == VITA_TS_WAITING && !w->wdone && w->wobj == &e->o && evf_test(e, w->wneed, w->wmode) &&
                (!best || before(&e->o, w, best)))
                best = w;
        if (!best)
            break;
        best->wbits = e->bits;
        evf_clear(e, best->wneed, best->wmode);
        vita_wake(best, SCE_OK);
    }
    return result(c, SCE_OK);
}

static int clear_event_flag(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_evf *e = (vita_evf *)vita_obj_get(c->r[0], VITA_K_EVF);
    if (!e)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_EVF_ID);
    e->bits &= c->r[1];
    return result(c, SCE_OK);
}

static int wait_event_flag(rl_ctx *c, vita_thread *t)
{
    vita_evf *e = (vita_evf *)vita_obj_get(c->r[0], VITA_K_EVF);
    uint32_t want = c->r[1], mode = c->r[2], out = c->r[3], timeout = vita_arg(c, 4);
    if (!e)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_EVF_ID);
    if (!want)
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_PATTERN);
    if (mode & ~(VITA_EVF_WAITOR | VITA_EVF_WAITCLEAR | VITA_EVF_WAITCLEAR_PAT) ||
        (mode & (VITA_EVF_WAITCLEAR | VITA_EVF_WAITCLEAR_PAT)) == (VITA_EVF_WAITCLEAR | VITA_EVF_WAITCLEAR_PAT))
        return result(c, SCE_KERNEL_ERROR_ILLEGAL_MODE);
    uint32_t seen = e->bits;
    uint32_t r = SCE_OK;
    if (evf_test(e, want, mode))
        evf_clear(e, want, mode);
    else {
        if (!(e->o.attr & VITA_EVF_WAITMULTIPLE) && vita_next_waiter(&e->o))
            return result(c, SCE_KERNEL_ERROR_EVF_MULTI);
        r = wait_on(t, &e->o, want, 0, mode, timeout);
        seen = t->wbits;
    }
    if (out && (r == SCE_OK || r == SCE_KERNEL_ERROR_WAIT_TIMEOUT))
        vita_write32(out, r == SCE_OK ? seen : e->bits);
    return result(c, r);
}

static int delete_event_flag(rl_ctx *c, vita_thread *t)
{
    (void)t;
    vita_obj *o = vita_obj_get(c->r[0], VITA_K_EVF);
    if (!o)
        return result(c, SCE_KERNEL_ERROR_UNKNOWN_EVF_ID);
    vita_obj_remove(o);
    free(o);
    return result(c, SCE_OK);
}

static int exit_process(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t code = c->r[0];
    rl_log(RL_LOG_INFO, "vita", "sceKernelExitProcess(%d)", (int32_t)code);
    vita_process_exit(code);
    return rl_pend_exit_process(c, code);
}

/// coverage: vita/imports SceLibKernel:0xC5C11EE7 SceLibKernel:0xF08DE149 SceThreadmgrCoredumpTime:0x0C8A38E1 SceThreadmgr:0x1D17DECF SceThreadmgr:0x4B675D05 SceLibKernel:0xDDB395A9 SceLibKernel:0x0FB972F9 SceLibKernel:0x1BD67366 SceThreadmgr:0xE6B761D1 SceLibKernel:0x0C7B834B SceThreadmgr:0xDB32948A SceLibKernel:0xED53334A SceLibKernel:0x1D8D7945 SceThreadmgr:0x1A372EC8 SceThreadmgr:0xCB78710D SceLibKernel:0xDA6EC8EF SceLibKernel:0x46E7BE7B SceLibKernel:0x91FA6614 SceLibKernel:0x244E76D2 SceLibKernel:0x8516D040 SceThreadmgr:0xEC94DFF7 SceThreadmgr:0x4CB87CA7 SceLibKernel:0x83C0E2AF SceThreadmgr:0x5840162C SceLibKernel:0x7595D9AA
const vita_hle vita_hle_threads[] = {
    { VITA_LIB_SCELIBKERNEL, 0xC5C11EE7u, "sceKernelCreateThread", create_thread },
    { VITA_LIB_SCELIBKERNEL, 0xF08DE149u, "sceKernelStartThread", start_thread },
    { 0x5E8D0E22u, 0x0C8A38E1u, "sceKernelExitThread", exit_thread },
    { VITA_LIB_SCETHREADMGR, 0x1D17DECFu, "sceKernelExitDeleteThread", exit_delete_thread },
    { VITA_LIB_SCETHREADMGR, 0x4B675D05u, "sceKernelDelayThread", delay_thread },
    { VITA_LIB_SCELIBKERNEL, 0xDDB395A9u, "sceKernelWaitThreadEnd", wait_thread_end },
    { VITA_LIB_SCELIBKERNEL, 0x0FB972F9u, "sceKernelGetThreadId", get_thread_id },
    { VITA_LIB_SCELIBKERNEL, 0x1BD67366u, "sceKernelCreateSema", create_sema },
    { VITA_LIB_SCETHREADMGR, 0xE6B761D1u, "sceKernelSignalSema", signal_sema },
    { VITA_LIB_SCELIBKERNEL, 0x0C7B834Bu, "sceKernelWaitSema", wait_sema },
    { VITA_LIB_SCETHREADMGR, 0xDB32948Au, "sceKernelDeleteSema", delete_sema },
    { VITA_LIB_SCELIBKERNEL, 0xED53334Au, "sceKernelCreateMutex", create_mutex },
    { VITA_LIB_SCELIBKERNEL, 0x1D8D7945u, "sceKernelLockMutex", lock_mutex },
    { VITA_LIB_SCETHREADMGR, 0x1A372EC8u, "sceKernelUnlockMutex", unlock_mutex },
    { VITA_LIB_SCETHREADMGR, 0xCB78710Du, "sceKernelDeleteMutex", delete_mutex },
    { VITA_LIB_SCELIBKERNEL, 0xDA6EC8EFu, "sceKernelCreateLwMutex", create_lw_mutex },
    { VITA_LIB_SCELIBKERNEL, 0x46E7BE7Bu, "sceKernelLockLwMutex", lock_lw_mutex },
    { VITA_LIB_SCELIBKERNEL, 0x91FA6614u, "sceKernelUnlockLwMutex", unlock_lw_mutex },
    { VITA_LIB_SCELIBKERNEL, 0x244E76D2u, "sceKernelDeleteLwMutex", delete_lw_mutex },
    { VITA_LIB_SCELIBKERNEL, 0x8516D040u, "sceKernelCreateEventFlag", create_event_flag },
    { VITA_LIB_SCETHREADMGR, 0xEC94DFF7u, "sceKernelSetEventFlag", set_event_flag },
    { VITA_LIB_SCETHREADMGR, 0x4CB87CA7u, "sceKernelClearEventFlag", clear_event_flag },
    { VITA_LIB_SCELIBKERNEL, 0x83C0E2AFu, "sceKernelWaitEventFlag", wait_event_flag },
    { VITA_LIB_SCETHREADMGR, 0x5840162Cu, "sceKernelDeleteEventFlag", delete_event_flag },
    { VITA_LIB_SCELIBKERNEL, 0x7595D9AAu, "sceKernelExitProcess", exit_process },
};
const uint32_t vita_hle_threads_count = sizeof vita_hle_threads / sizeof vita_hle_threads[0];
