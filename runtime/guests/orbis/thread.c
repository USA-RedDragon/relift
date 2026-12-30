/**
 * @file thread.c
 * @brief Guest threads: a host thread over one guest address space, each
 * with a context, a stack, and a kernel block holding its TLS image, its
 * control block (FS points at it; its first word is its own address and
 * the second the dynamic thread vector) and its errno word. pthread_self,
 * pthread_join and pthread_detach work on the handles of these threads.
 * The program's main thread is the only one the layer starts; threads the
 * program creates use pthread_create or supply a stack and TLS via thr_new.
 */
#include "orbis_int.h"
#include "hle_handlers.h"
#include "relift/finish.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

static _Thread_local rl_orbis_thread *t_self;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_ended = PTHREAD_COND_INITIALIZER;
static rl_orbis_thread *g_threads;
enum { ORBIS_FIRST_TID = 10002 };
static uint32_t g_last_guest_tid = ORBIS_FIRST_TID - 1;
static rl_orbis_tls_template g_single;
static const rl_orbis_tls_template *g_tls;
static size_t g_tls_count;
static uint64_t g_tls_extent, g_tls_align;
static uint64_t g_proc_param;

void rl_orbis_wait_begin(const char *kind, uint64_t object)
{
    rl_orbis_thread *t = t_self;
    if (!t)
        return;
    uint64_t start = rl_clock_ns();
    unsigned v = __atomic_load_n(&t->wait_version, __ATOMIC_RELAXED);
    __atomic_store_n(&t->wait_version, v + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&t->wait_object, object, __ATOMIC_RELEASE);
    __atomic_store_n(&t->wait_since, start, __ATOMIC_RELEASE);
    __atomic_store_n(&t->wait_kind, kind, __ATOMIC_RELEASE);
    __atomic_store_n(&t->wait_version, v + 2, __ATOMIC_RELEASE);
}

void rl_orbis_wait_end(void)
{
    if (t_self)
        __atomic_store_n(&t_self->wait_kind, NULL, __ATOMIC_RELEASE);
}

void rl_orbis_sleep(uint64_t duration, uint64_t object)
{
    if (duration)
        rl_orbis_wait_begin("sleep", object);
    rl_sleep_ns(duration);
    if (duration)
        rl_orbis_wait_end();
}

static const char *report_name(const rl_orbis_thread *t)
{
    if (!*t->name)
        return t->is_main ? "main" : "-";
    if (strspn(t->name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") != strlen(t->name))
        return "[redacted]";
    return t->name;
}

size_t rl_orbis_thread_report(char *buf, size_t capacity)
{
    if (!capacity)
        return 0;
    if (pthread_mutex_trylock(&g_lock)) {
        snprintf(buf, capacity, "\nthreads unavailable: registry busy\n");
        return strlen(buf);
    }
    snprintf(buf, capacity, "\nguest threads:\n");
    size_t used = strlen(buf);
    for (rl_orbis_thread *t = g_threads; t; t = t->next) {
        unsigned version = __atomic_load_n(&t->wait_version, __ATOMIC_ACQUIRE);
        const char *kind = __atomic_load_n(&t->wait_kind, __ATOMIC_ACQUIRE);
        uint64_t object = __atomic_load_n(&t->wait_object, __ATOMIC_ACQUIRE);
        uint64_t start = __atomic_load_n(&t->wait_since, __ATOMIC_ACQUIRE);
        const char *last = __atomic_load_n(&t->last_import, __ATOMIC_RELAXED);
        bool changing = (version & 1) || version != __atomic_load_n(&t->wait_version, __ATOMIC_ACQUIRE) ||
                        kind != __atomic_load_n(&t->wait_kind, __ATOMIC_ACQUIRE);
        if (changing || t->finished || t->raw_exiting)
            kind = NULL;
        const char *state = t->finished ? "finished" : t->raw_exiting ? "exiting" : changing ? "changing" :
                            kind ? "waiting" : "running";
        uint64_t now = kind ? rl_clock_ns() : 0;
        char id[16] = "unassigned";
        if (t->guest_tid)
            snprintf(id, sizeof id, "%" PRIu32, t->guest_tid);
        int n = snprintf(buf + used, capacity - used,
                         "tid=%s handle=0x%" PRIx64 " name=%s state=%s wait=%s object=0x%" PRIx64
                         " elapsed_us=%" PRIu64 " last_import=%s%s\n",
                         id, t->tp, report_name(t), state, kind ? kind : "-", kind ? object : 0,
                         now > start ? (now - start) / 1000 : 0, last ? last : "-", t == t_self ? " current" : "");
        if (n < 0 || (size_t)n >= capacity - used) {
            snprintf(buf + used, capacity - used, "threads truncated\n");
            used += strlen(buf + used);
            break;
        }
        used += (size_t)n;
    }
    pthread_mutex_unlock(&g_lock);
    return used;
}

void rl_orbis_set_tls_template(uint64_t init, uint64_t init_size, uint64_t size, uint64_t align)
{
    align = align < 8 ? 8 : align;
    g_tls_align = align;
    g_tls_extent = (size + align - 1) & ~(align - 1);
    g_single = (rl_orbis_tls_template){ init, init_size, size, g_tls_extent };
    g_tls = &g_single;
    g_tls_count = 1;
}

bool rl_orbis_configure_tls(const rl_orbis_program *p)
{
    if (!p->tls_count) {
        rl_orbis_set_tls_template(p->tls_init, p->tls_init_size, p->tls_size, p->tls_align);
        return true;
    }
    uint64_t align = p->tls_max_align;
    if (!p->tls_templates || align < 8 || (align & (align - 1)))
        return false;
    uint64_t end = 0;
    for (size_t i = 0; i < p->tls_count; i++) {
        const rl_orbis_tls_template *t = &p->tls_templates[i];
        if (!t->size && !t->init_size)
            continue;
        if (t->init_size > t->size || t->offset < t->size || t->offset - t->size < end || t->offset > p->tls_extent)
            return false;
        end = t->offset;
    }
    g_tls = p->tls_templates;
    g_tls_count = p->tls_count;
    g_tls_extent = p->tls_extent;
    g_tls_align = align;
    return true;
}

static bool read_tls_index(uint64_t addr, uint64_t (*index)[2])
{
    rl_vm *vm = rl_orbis_vm();
    uint64_t n = sizeof *index;
    if (addr > vm->size || n > vm->size - addr)
        return false;
    pthread_mutex_lock(&vm->lock);
    bool ok = true;
    for (uint64_t at = addr; at < addr + n;) {
        rl_vm_block b = rl_vm_query(vm, at);
        if (!b.tag || !(b.perm & RL_VM_R)) {
            ok = false;
            break;
        }
        at = b.addr + b.size;
    }
    if (ok)
        ok = rl_vm_kernel_read_checked(vm, *index, addr, n) == 0;
    pthread_mutex_unlock(&vm->lock);
    return ok;
}

uint64_t h___tls_get_addr(rl_orbis_call *k)
{
    uint64_t index[2];
    if (!read_tls_index(k->a[0], &index))
        rl_stop("orbis-tls", "unreadable index at %#" PRIx64, k->a[0]);
    if (!index[0] || index[0] > g_tls_count)
        rl_stop("orbis-tls", "unknown module %" PRIu64 " at offset %" PRIu64 " (TLS size unavailable)", index[0], index[1]);
    const rl_orbis_tls_template *m = &g_tls[index[0] - 1];
    if (index[1] >= m->size)
        rl_stop("orbis-tls", "offset %" PRIu64 " outside module %" PRIu64 " TLS size %" PRIu64, index[1], index[0], m->size);
    rl_orbis_thread *t = rl_orbis_self();
    if (!t)
        rl_stop("orbis-tls", "no current thread for module %" PRIu64 " offset %" PRIu64 " TLS size %" PRIu64, index[0], index[1], m->size);
    return t->tp - m->offset + index[1];
}

void rl_orbis_set_proc_param(uint64_t addr) { g_proc_param = addr; }

uint64_t rl_orbis_proc_param(void) { return g_proc_param; }

rl_orbis_thread *rl_orbis_self(void) { return t_self; }

#if defined(RL_X64_CLOSED_DEV)
void rl_orbis_closed_bind(rl_orbis_thread *t)
{
    t_self = t;
    rl_thread_bind(t ? t->rt : NULL);
}
#endif

static uint32_t current_guest_tid(void)
{
    rl_orbis_thread *t = t_self;
    if (!t)
        rl_orbis_stop("orbis-pthread", "no current guest thread for thread ID query");
    pthread_mutex_lock(&g_lock);
    if (!t->guest_tid && g_last_guest_tid < INT32_MAX)
        t->guest_tid = ++g_last_guest_tid;
    uint32_t id = t->guest_tid;
    pthread_mutex_unlock(&g_lock);
    if (!id)
        rl_orbis_stop("orbis-pthread", "guest thread IDs exhausted");
    return id;
}

/** orbdata 4d899a86 PS5 libkernel name at 0x14da0 forwards to
 * pthread_getthreadid_np, a caller-local integral ID, not pthread_self. */
uint64_t h_scePthreadGetthreadid(rl_orbis_call *k)
{
    (void)k;
    return current_guest_tid();
}

int64_t rl_orbis_sys_thr_self(rl_orbis_call *k)
{
    const uint64_t id = current_guest_tid();
    uint64_t out = k->a[0];
    if (!out || !rl_orbis_guest_accessible(out, sizeof id, RL_VM_W) || !rl_orbis_write(out, &id, sizeof id))
        return -RL_ORBIS_EFAULT;
    return 0;
}

uint64_t rl_orbis_errno_addr(const rl_orbis_thread *t) { return t->tp + RL_ORBIS_TCB_ERRNO; }

uint64_t rl_orbis_thread_handle(const rl_orbis_thread *t) { return t->tp; }

rl_ctx *rl_orbis_thread_ctx(const rl_orbis_thread *t) { return t->ctx; }

bool rl_orbis_pending(const rl_ctx *c) { return rl_common((rl_ctx *)c)->pend.kind != RL_PEND_NONE; }

void rl_orbis_set_errno(int e)
{
    if (t_self) {
        int32_t v = e;
        (void)rl_orbis_write(rl_orbis_errno_addr(t_self), &v, 4);
    }
}

int rl_orbis_errno(void)
{
    int32_t v = 0;
    if (t_self)
        (void)rl_orbis_read(rl_orbis_errno_addr(t_self), &v, 4);
    return v;
}

bool rl_orbis_thread_block(rl_orbis_thread *t)
{
    uint64_t align = g_tls_align < 64 ? 64 : g_tls_align;
    const uint64_t limit = rl_orbis_vm()->size;
    if (align > limit || g_tls_extent > limit - align || RL_ORBIS_TCB_SIZE > limit - align - g_tls_extent)
        return false;
    uint64_t len = g_tls_extent + align + RL_ORBIS_TCB_SIZE;
    uint64_t words_available = (limit - len) / sizeof(uint64_t);
    if (words_available < 2 || g_tls_count > words_available - 2)
        return false;
    len += ((uint64_t)g_tls_count + 2) * sizeof(uint64_t);
    uint64_t a = rl_orbis_kernel_alloc(len);
    if (!a)
        return false;
    uint64_t tp = (a + g_tls_extent + align - 1) & ~(align - 1);
    uint64_t dtv = tp + RL_ORBIS_TCB_SIZE;
    uint64_t words[2] = { tp, dtv }, header[2] = { 1, (uint64_t)g_tls_count };
    if (!rl_orbis_write(tp, words, sizeof words) || !rl_orbis_write(tp + RL_ORBIS_TCB_SELF2, &tp, 8) ||
        !rl_orbis_write(dtv, header, sizeof header))
        goto fail;
    for (size_t i = 0; i < g_tls_count; i++) {
        const rl_orbis_tls_template *m = &g_tls[i];
        if (!m->size)
            continue;
        uint64_t base = tp - m->offset;
        if (!rl_orbis_write(dtv + ((uint64_t)i + 2) * 8, &base, 8))
            goto fail;
        uint8_t buf[4096];
        for (uint64_t n = 0; n < m->init_size;) {
            uint64_t take = m->init_size - n;
            if (take > sizeof buf)
                take = sizeof buf;
            if (!rl_orbis_read(m->addr + n, buf, (size_t)take) || !rl_orbis_write(base + n, buf, (size_t)take))
                goto fail;
            n += take;
        }
    }
    t->block = a;
    t->block_len = len;
    t->tp = tp;
    t->tls_templates = g_tls;
    t->ctx->fs_base = tp;
    return true;
fail:
    rl_orbis_release(a, len);
    return false;
}

static void priority_hint(struct rl_thread *rt, int32_t priority)
{
    (void)rl_thread_priority_hint(rt, (uint32_t)(RL_ORBIS_PRIO_MAX - priority),
                                  RL_ORBIS_PRIO_MAX - RL_ORBIS_PRIO_DEFAULT, RL_ORBIS_PRIO_MAX - RL_ORBIS_PRIO_MIN);
}

rl_orbis_thread *rl_orbis_thread_main(struct rl_thread *rt, uint64_t stack_size)
{
    rl_orbis_thread *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->rt = rt;
    t->ctx = rt->ctx;
    t->is_main = true;
    t->inherit = RL_ORBIS_SCHED_INHERIT;
    t->sched = (rl_orbis_sched){ RL_ORBIS_PRIO_DEFAULT, RL_ORBIS_SCHED_FIFO, RL_ORBIS_CPUMASK };
    t->stack_len = stack_size ? stack_size : RL_ORBIS_MAIN_STACK;
    t->stack_guard = RL_ORBIS_PAGE;
    t->stack = rl_orbis_stack_alloc(t->stack_len);
    if (!t->stack || !rl_orbis_thread_block(t)) {
        free(t);
        return NULL;
    }
    t->ctx->r[RL_X64_RSP] = t->stack + t->stack_len;
    priority_hint(rt, t->sched.priority);
    rl_orbis_proc_reset();
    pthread_mutex_lock(&g_lock);
    t->next = g_threads;
    g_threads = t;
    pthread_mutex_unlock(&g_lock);
    t_self = t;
    return t;
}

rl_orbis_thread *rl_orbis_main_thread(uint64_t stack_size)
{
    struct rl_thread *rt = rl_thread_alloc();
    if (!rt)
        return NULL;
    rl_thread_bind(rt);
    rl_orbis_thread *t = rl_orbis_thread_main(rt, stack_size);
    if (!t) {
        rl_thread_free(rt);
        return NULL;
    }
    return t;
}

void rl_orbis_threads_reset(void)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = g_threads;
    g_threads = NULL;
    g_last_guest_tid = ORBIS_FIRST_TID - 1;
    pthread_mutex_unlock(&g_lock);
    while (t) {
        rl_orbis_thread *n = t->next;
        free(t);
        t = n;
    }
    t_self = NULL;
}

static rl_orbis_thread *find(uint64_t handle)
{
    for (rl_orbis_thread *t = g_threads; t; t = t->next)
        if (t->tp == handle)
            return t;
    return NULL;
}

static rl_orbis_thread *find_guest_thread(uint64_t id)
{
    if (!id || id > INT32_MAX)
        return NULL;
    for (rl_orbis_thread *t = g_threads; t; t = t->next)
        if (t->guest_tid == id && !t->finished && !t->raw_exiting)
            return t;
    return NULL;
}

int64_t rl_orbis_sys_thr_wake(uint64_t id)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find_guest_thread((uint32_t)id);
    if (t)
        rl_orbis_thread_wake_token(t, t == t_self && id == t->guest_tid);
    const int64_t result = t ? 0 : -RL_ORBIS_ESRCH;
    pthread_mutex_unlock(&g_lock);
    return result;
}

bool rl_orbis_guest_thread_live(uint64_t id)
{
    pthread_mutex_lock(&g_lock);
    const bool live = find_guest_thread(id) != NULL;
    pthread_mutex_unlock(&g_lock);
    return live;
}

int64_t rl_orbis_sys_thr_set_name(const rl_orbis_call *k)
{
    char name[20] = { 0 };
    if (k->a[1]) {
        size_t i = 0;
        for (; i < sizeof name; ++i) {
            const uint64_t addr = k->a[1] + i;
            if (addr < k->a[1] || !rl_orbis_guest_accessible(addr, 1, RL_VM_R) ||
                !rl_orbis_read(addr, &name[i], 1))
                return -RL_ORBIS_EFAULT;
            if (!name[i])
                break;
        }
        if (i == sizeof name)
            return -RL_ORBIS_ENAMETOOLONG;
    }
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find_guest_thread((uint32_t)k->a[0]);
    const bool found = t != NULL;
    if (found)
        memcpy(t->name, name, sizeof name);
    pthread_mutex_unlock(&g_lock);
    return found ? 0 : -RL_ORBIS_ESRCH;
}

const char *rl_orbis_thr_kill2(uint64_t id, int32_t sig, int64_t *result)
{
    pthread_mutex_lock(&g_lock);
    bool found = false;
    if (id == UINT64_MAX) {
        for (rl_orbis_thread *t = g_threads; t; t = t->next)
            if (t != t_self && !t->finished && !t->raw_exiting) {
                found = true;
                break;
            }
    } else {
        found = find_guest_thread((uint32_t)id) != NULL;
    }
    pthread_mutex_unlock(&g_lock);
    if ((found || id == UINT64_MAX) && (sig < 0 || sig > 128))
        *result = -RL_ORBIS_EINVAL;
    else if (!found)
        *result = -RL_ORBIS_ESRCH;
    else if (sig)
        return "thr_kill2: nonzero signal delivery is not modeled";
    else
        *result = 0;
    return NULL;
}

rl_orbis_thread *rl_orbis_threads_lock(void)
{
    pthread_mutex_lock(&g_lock);
    return g_threads;
}

void rl_orbis_threads_unlock(void) { pthread_mutex_unlock(&g_lock); }

int64_t rl_orbis_signal_thread(uint64_t id, int32_t sig)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find_guest_thread(id);
    int result = t ? rl_orbis_signal_post(t, sig, true) : RL_ORBIS_ESRCH;
    pthread_mutex_unlock(&g_lock);
    return -result;
}

int64_t rl_orbis_signal_peers(int32_t sig)
{
    if (sig < 0 || sig > 128)
        return -RL_ORBIS_EINVAL;
    int result = RL_ORBIS_ESRCH;
    pthread_mutex_lock(&g_lock);
    for (rl_orbis_thread *t = g_threads; t; t = t->next) {
        if (t == t_self || t->finished)
            continue;
        result = sig ? rl_orbis_signal_post(t, sig, true) : 0;
        if (!sig || result)
            break;
    }
    pthread_mutex_unlock(&g_lock);
    return -result;
}

static void unlink_thread(rl_orbis_thread *t)
{
    rl_orbis_thread **p = &g_threads;
    while (*p != t)
        p = &(*p)->next;
    *p = t->next;
}

static void dispose_thread(rl_orbis_thread *t)
{
    if (t->spawned)
        rl_thread_join(t->rt);
    if (t->stack && !t->raw_thread)
        rl_orbis_stack_free_guarded(t->stack, t->stack_len, t->stack_guard);
    if (t->block)
        rl_orbis_release(t->block, t->block_len);
    rl_thread_free(t->rt);
    free(t);
}

static void reap_detached(void)
{
    rl_orbis_thread *retired = NULL;
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread **p = &g_threads;
    while (*p) {
        rl_orbis_thread *t = *p;
        if (t->spawned && t->finished && t->detached) {
            *p = t->next;
            t->next = retired;
            retired = t;
        } else {
            p = &t->next;
        }
    }
    pthread_mutex_unlock(&g_lock);
    while (retired) {
        rl_orbis_thread *t = retired;
        retired = t->next;
        dispose_thread(t);
    }
}

static void run_thread(struct rl_thread *rt)
{
    rl_orbis_thread *t = rt->guest;
    t_self = t;
    pthread_mutex_lock(&g_lock);
    priority_hint(rt, t->sched.priority);
    pthread_mutex_unlock(&g_lock);
    uint64_t result = 0;
    if (t->raw_thread) {
        if (rl_x64_start_guest(t->ctx, rl_orbis_mem(), t->start) == RL_OK)
            rl_orbis_stop("orbis-syscall", "thr_new: raw entry returned without thr_exit");
    } else {
        result = rl_orbis_call_guest(t->ctx, t->start, t->arg, 0, 0);
    }
    rl_pending *pending = &rl_common(t->ctx)->pend;
    if (pending->kind == RL_PEND_EXIT_THREAD)
        pending->kind = RL_PEND_NONE;
    if (!t->raw_thread && !rl_orbis_pending(t->ctx))
        rl_orbis_run_thread_dtor(t->ctx);
    if (!t->raw_thread && !rl_orbis_pending(t->ctx))
        rl_orbis_run_key_destructors(t->ctx, t);
    if (pending->kind == RL_PEND_EXIT_PROCESS)
        rl_orbis_exit((int)pending->code);
    if (pending->kind == RL_PEND_EXIT_THREAD)
        pending->kind = RL_PEND_NONE;
    pthread_mutex_lock(&g_lock);
    t->result = result;
    t->finished = true;
    pthread_cond_broadcast(&g_ended);
    pthread_mutex_unlock(&g_lock);
    t_self = NULL;
}

/** @brief FreeBSD eec2228f sys/thr.h thr_param, kern_thr.c create_thread
 * and amd64 vm_machdep.c cpu_set_upcall_kse. Stack and TLS remain caller-owned.
 */
int64_t rl_orbis_sys_thr_new(const rl_orbis_call *k)
{
    uint64_t p[13] = { 0 };
    uint32_t size = (uint32_t)k->a[1];
    if (size > sizeof p)
        return -RL_ORBIS_EINVAL;
    if (size && (!rl_orbis_guest_accessible(k->a[0], size, RL_VM_R) || !rl_orbis_read(k->a[0], p, size)))
        return -RL_ORBIS_EFAULT;
    if ((uint32_t)p[8] || p[9] || p[10] || p[11] || p[12])
        rl_orbis_stop("orbis-syscall", "thr_new: unsupported flags, priority or extensions");
    if (!t_self || !rl_orbis_guest_accessible(p[0], 1, RL_VM_X) ||
        (!rl_dispatch_find_ctx(k->c, p[0]) && !rl_orbis_image_entry(p[0])))
        rl_orbis_stop("orbis-syscall", "thr_new: missing lifted entry");
    if (p[3] < 24 || p[2] > UINT64_MAX - p[3] || !rl_orbis_guest_accessible(p[2], p[3], RL_VM_RW) ||
        !p[4] || !rl_orbis_guest_accessible(p[4], RL_ORBIS_TCB_SIZE, RL_VM_RW))
        rl_orbis_stop("orbis-syscall", "thr_new: expected a writable guest stack and TLS control block");
    reap_detached();
    rl_orbis_thread *t = calloc(1, sizeof *t);
    if (!t)
        return -RL_ORBIS_EAGAIN;
    t->rt = rl_thread_alloc();
    if (!t->rt) {
        free(t);
        return -RL_ORBIS_EAGAIN;
    }
    t->ctx = t->rt->ctx;
    t->rt->guest = t;
    t->rt->entry = t->start = p[0];
    t->ctx->r[RL_X64_RDI] = t->arg = p[1];
    t->stack = p[2];
    t->stack_len = p[3];
    t->ctx->r[RL_X64_RSP] = ((p[2] + p[3]) & ~UINT64_C(15)) - 8;
    t->ctx->fs_base = t->tp = p[4];
    t->raw_thread = t->detached = true;
    t->inherit = RL_ORBIS_SCHED_INHERIT;
    memcpy(t->mask, t_self->mask, sizeof t->mask);
    pthread_mutex_lock(&g_lock);
    t->sched = t_self->sched;
    int ec = 0;
    if (g_last_guest_tid == INT32_MAX) {
        ec = RL_ORBIS_EAGAIN;
    } else {
        const uint64_t id = t->guest_tid = ++g_last_guest_tid;
        for (unsigned i = 6; i <= 7 && !ec; ++i)
            if (p[i] && (!rl_orbis_guest_accessible(p[i], sizeof id, RL_VM_W) || !rl_orbis_write(p[i], &id, sizeof id)))
                ec = RL_ORBIS_EFAULT;
    }
    if (!ec && rl_thread_spawn(t->rt, run_thread) != 0)
        ec = RL_ORBIS_EAGAIN;
    if (!ec) {
        t->spawned = true;
        t->next = g_threads;
        g_threads = t;
    }
    pthread_mutex_unlock(&g_lock);
    if (ec)
        dispose_thread(t);
    return -ec;
}

/** @brief FreeBSD kern_thr.c sys_thr_exit publishes a native long and wakes all waiters. */
int rl_orbis_sys_thr_exit(rl_orbis_call *k)
{
    if (!t_self || !t_self->raw_thread)
        rl_orbis_stop("orbis-syscall", "thr_exit: expected a thr_new worker");
    uint64_t addr = k->a[0];
    pthread_mutex_lock(&g_lock);
    if (addr) {
        rl_vm *vm = rl_orbis_vm();
        pthread_mutex_lock(&vm->lock);
        bool published = false;
        if (!(addr % 8) && addr <= vm->size - 8) {
            rl_vm_block b = rl_vm_query(vm, addr);
            if (b.tag && (b.perm & RL_VM_W)) {
                t_self->raw_exiting = true;
                __atomic_store_n((uint64_t *)(vm->base + addr), 1, __ATOMIC_RELEASE);
                published = true;
            }
        }
        pthread_mutex_unlock(&vm->lock);
        if (!published) {
            pthread_mutex_unlock(&g_lock);
            rl_orbis_stop("orbis-syscall", "thr_exit: expected an aligned writable state word");
        }
    } else {
        t_self->raw_exiting = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (addr)
        rl_orbis_word_wake(addr, INT32_MAX);
    return rl_pend_exit_thread(k->c);
}

int rl_orbis_thread_spawn(rl_orbis_call *k, rl_orbis_thread_attrs attrs, const char *name)
{
    if (!k->a[0] || !k->a[2])
        return RL_ORBIS_EINVAL;
    if (!rl_orbis_mapped(k->a[0], 8))
        return RL_ORBIS_EFAULT;
    reap_detached();
    rl_orbis_thread *t = calloc(1, sizeof *t);
    if (!t)
        return RL_ORBIS_EAGAIN;
    t->rt = rl_thread_alloc();
    if (!t->rt) {
        free(t);
        return RL_ORBIS_EAGAIN;
    }
    t->ctx = t->rt->ctx;
    t->rt->guest = t;
    t->rt->entry = t->start = k->a[2];
    t->arg = k->a[3];
    t->stack_len = attrs.stack_size;
    t->stack_guard = attrs.guard_size;
    t->sched = attrs.sched;
    t->inherit = attrs.inherit;
    t->detached = attrs.detached != 0;
    if (t_self)
        memcpy(t->mask, t_self->mask, sizeof t->mask);
    memcpy(t->name, name, strlen(name) + 1);
    t->stack = rl_orbis_stack_alloc_guarded(t->stack_len, t->stack_guard);
    if (!t->stack || !rl_orbis_thread_block(t)) {
        t->block = 0;
        dispose_thread(t);
        return RL_ORBIS_EAGAIN;
    }
    t->ctx->r[RL_X64_RSP] = (t->stack + t->stack_len) & ~15ull;
    pthread_mutex_lock(&g_lock);
    int ec = 0;
    if (!rl_orbis_write(k->a[0], &t->tp, sizeof t->tp)) {
        ec = RL_ORBIS_EFAULT;
    } else if (rl_thread_spawn(t->rt, run_thread) != 0) {
        const uint64_t zero = 0;
        (void)rl_orbis_write(k->a[0], &zero, sizeof zero);
        ec = RL_ORBIS_EAGAIN;
    } else {
        t->spawned = true;
        t->next = g_threads;
        g_threads = t;
    }
    pthread_mutex_unlock(&g_lock);
    if (ec)
        dispose_thread(t);
    return ec;
}

int rl_orbis_thread_attrs_get(uint64_t handle, rl_orbis_thread_attrs *out)
{
    if (!handle)
        return RL_ORBIS_EINVAL;
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(handle);
    bool live = t && !t->finished;
    if (live)
        *out = (rl_orbis_thread_attrs){ t->sched, t->stack, t->stack_len, t->stack_guard, t->inherit, t->detached ? 1u : 0u };
    pthread_mutex_unlock(&g_lock);
    return live ? 0 : RL_ORBIS_ESRCH;
}

static rl_orbis_thread *proc_sched_target(bool caller)
{
    rl_orbis_thread *t = t_self;
    if (!caller) {
        t = g_threads;
        while (t && !t->is_main)
            t = t->next;
    }
    return t && !t->finished ? t : NULL;
}

bool rl_orbis_proc_sched(bool caller, rl_orbis_sched *out)
{
    pthread_mutex_lock(&g_lock);
    const rl_orbis_thread *t = proc_sched_target(caller);
    const bool live = t != NULL;
    if (t)
        *out = t->sched;
    pthread_mutex_unlock(&g_lock);
    return live;
}

int rl_orbis_proc_setprio(bool caller, int32_t priority)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = proc_sched_target(caller);
    int error = RL_ORBIS_ESRCH;
    if (t) {
        if (priority < RL_ORBIS_PRIO_MIN || priority > RL_ORBIS_PRIO_MAX) {
            error = t->sched.policy == 2 ? RL_ORBIS_EINVAL : RL_ORBIS_EPERM;
        } else {
            t->sched.priority = priority;
            priority_hint(t->rt, priority);
            error = 0;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return error;
}

int rl_orbis_thread_sched_get(uint64_t handle, rl_orbis_sched *out)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(handle);
    if (t)
        *out = t->sched;
    bool found = t != NULL;
    pthread_mutex_unlock(&g_lock);
    return found ? 0 : RL_ORBIS_ESRCH;
}

int rl_orbis_thread_sched_set(uint64_t handle, uint32_t policy, int32_t priority)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(handle);
    int error = !t || t->finished ? RL_ORBIS_ESRCH : priority < RL_ORBIS_PRIO_MIN || priority > RL_ORBIS_PRIO_MAX ? RL_ORBIS_EINVAL : 0;
    if (!error) {
        if (policy)
            t->sched.policy = policy;
        t->sched.priority = priority;
        priority_hint(t->rt, priority);
    }
    pthread_mutex_unlock(&g_lock);
    return error;
}

int rl_orbis_thread_sched_setprio(uint64_t handle, int32_t priority)
{
    return rl_orbis_thread_sched_set(handle, 0, priority);
}

int rl_orbis_thread_sched_setaffinity(uint64_t handle, uint64_t mask)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(handle);
    int error = !t || t->finished ? RL_ORBIS_ESRCH : !mask || (mask & ~RL_ORBIS_CPUMASK) ? RL_ORBIS_EINVAL : 0;
    if (!error)
        t->sched.affinity = mask;
    pthread_mutex_unlock(&g_lock);
    return error;
}

int rl_orbis_thread_getname(uint64_t handle, uint64_t addr)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(handle);
    int ec = !t ? RL_ORBIS_ESRCH : rl_orbis_write(addr, t->name, strlen(t->name) + 1) ? 0 : RL_ORBIS_EFAULT;
    pthread_mutex_unlock(&g_lock);
    return ec;
}

uint64_t h_pthread_join(rl_orbis_call *k)
{
    rl_orbis_thread *me = rl_orbis_self();
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(k->a[0]);
    bool retire = false;
    int rc = 0;
    if (!t)
        rc = RL_ORBIS_ESRCH;
    else if (t == me)
        rc = RL_ORBIS_EDEADLK;
    else if (t->detached || t->is_main)
        rc = RL_ORBIS_EINVAL;
    else if (t->joining)
        rc = RL_ORBIS_EOPNOTSUPP;
    else {
        t->joining = true;
        if (!t->finished) {
            rl_orbis_wait_begin("join", k->a[0]);
            while (!t->finished)
                pthread_cond_wait(&g_ended, &g_lock);
            rl_orbis_wait_end();
        }
        if (k->a[1] && !rl_orbis_write(k->a[1], &t->result, sizeof t->result))
            rc = RL_ORBIS_EFAULT;
        t->joining = false;
        if (rc == 0) {
            unlink_thread(t);
            retire = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (retire)
        dispose_thread(t);
    return (uint64_t)rc;
}

uint64_t h_pthread_detach(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_lock);
    rl_orbis_thread *t = find(k->a[0]);
    int rc = !t ? RL_ORBIS_ESRCH : (t->detached || t->joining) ? RL_ORBIS_EINVAL : 0;
    if (!rc)
        t->detached = true;
    pthread_mutex_unlock(&g_lock);
    if (!rc)
        reap_detached();
    return (uint64_t)rc;
}
