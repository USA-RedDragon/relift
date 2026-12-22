#ifndef RELIFT_HOST_CODE_PARK_H
#define RELIFT_HOST_CODE_PARK_H

#define RL_PATCH_PEERS 4096
#if defined(__linux__)
#include <fcntl.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <time.h>

#include <limits.h>
#include <pthread.h>
#include "code_threads.h"
#include "code_lock.h"
#include "code_failure.h"

static int admission, slots[RL_PATCH_PEERS], park_signal;
static _Thread_local int *my_slot;
static _Thread_local int detached;
static uint64_t foreign_target;
static int foreign_ids[RL_PATCH_PEERS];
static unsigned foreign_epoch;
static pthread_key_t guest_key;
static pthread_once_t key_once = PTHREAD_ONCE_INIT;

static void patch_fork_child(void)
{
    int saved = errno;
    for (unsigned i = 0; i < RL_PATCH_PEERS; i++)
        slots[i] = 0;
    if (my_slot) {
        int tid = (int)syscall(SYS_gettid);
        if (detached)
            detached = tid;
        *my_slot = detached ? -tid : tid;
    }
    admission = 0;
    foreign_target = 0;
    foreign_epoch = 0;
    patch_unlock();
    errno = saved;
}

__attribute__((constructor)) static void patch_fork_init(void)
{
    if (pthread_atfork(patch_lock, patch_unlock, patch_fork_child)) {
        static const char msg[] = "relift: cannot register code patch fork handlers\n";
        code_failed(patch_diagnostic(), msg, sizeof msg - 1);
    }
}

static void await_resume(void)
{
    while (__atomic_load_n(&admission, __ATOMIC_SEQ_CST) < 0)
        syscall(SYS_futex, &admission, FUTEX_WAIT_PRIVATE, -1, NULL, NULL, 0);
}

int rl_code_wait_begin(void)
{
    if (!my_slot)
        return 0;
    int tid = __atomic_load_n(my_slot, __ATOMIC_SEQ_CST);
    if (tid <= 0)
        return 0;
    __atomic_store_n(my_slot, -tid, __ATOMIC_SEQ_CST);
    return tid;
}

void rl_code_wait_end(int tid)
{
    if (!tid)
        return;
    int saved = errno;
    for (;;) {
        await_resume();
        __atomic_store_n(my_slot, tid, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&admission, __ATOMIC_SEQ_CST) >= 0)
            break;
        __atomic_store_n(my_slot, -tid, __ATOMIC_SEQ_CST);
    }
    errno = saved;
}

static void admit(int shares)
{
    int tid = rl_code_wait_begin();
    for (;;) {
        await_resume();
        int n = __atomic_load_n(&admission, __ATOMIC_SEQ_CST);
        if (n >= 0 && __atomic_compare_exchange_n(&admission, &n, n + shares, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
    }
    rl_code_wait_end(tid);
}

static void unregister_guest(void *slot)
{
    my_slot = NULL;
    detached = 0;
    __atomic_store_n((int *)slot, 0, __ATOMIC_SEQ_CST);
}

static _Noreturn void registration_failed(void)
{
    static const char msg[] = "relift: cannot register thread for translated code; refusing entry\n";
    code_failed(patch_diagnostic(), msg, sizeof msg - 1);
}

static void make_key(void)
{
    if (pthread_key_create(&guest_key, unregister_guest))
        registration_failed();
}

static void register_guest(void)
{
    pthread_once(&key_once, make_key);
    int tid = (int)syscall(SYS_gettid);
    for (int i = 0; i < RL_PATCH_PEERS; i++) {
        int empty = 0;
        if (!__atomic_compare_exchange_n(&slots[i], &empty, tid, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            continue;
        my_slot = &slots[i];
        if (!pthread_setspecific(guest_key, my_slot))
            return;
        break;
    }
    registration_failed();
}

void rl_code_create_begin(void) { admit(2); }
void rl_code_create_end(int failed) { __atomic_sub_fetch(&admission, failed ? 2 : 1, __ATOMIC_SEQ_CST); }
void rl_code_created(void)
{
    register_guest();
    rl_code_create_end(0);
}

void rl_code_bind(int bound)
{
    if (bound && !my_slot) {
        admit(1);
        rl_code_created();
    } else if (bound && detached) {
        rl_code_wait_end(detached);
        detached = 0;
    } else if (!bound && my_slot && !detached) {

        detached = rl_code_wait_begin();
    }
}

static void park_peer(int sig)
{
    (void)sig;
    if (my_slot) {
        rl_code_wait_end(rl_code_wait_begin());
        return;
    }
    int saved = errno;
    unsigned epoch = __atomic_load_n(&foreign_epoch, __ATOMIC_SEQ_CST);
    uint64_t request = (uint64_t)epoch << 32 | (unsigned)syscall(SYS_gettid);
    if (__atomic_compare_exchange_n(&foreign_target, &request, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        while (__atomic_load_n(&foreign_epoch, __ATOMIC_SEQ_CST) == epoch)
            syscall(SYS_futex, &foreign_epoch, FUTEX_WAIT_PRIVATE, epoch, NULL, NULL, 0);
    }
    errno = saved;
}

static int park_init(void)
{
    if (park_signal)
        return 1;
    struct sigaction old, action = { 0 };
    int sig = SIGRTMAX;
    if (sigaction(sig, NULL, &old) || old.sa_handler != SIG_DFL)
        return 0;
    sigfillset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    action.sa_handler = park_peer;
    if (sigaction(sig, &action, NULL))
        return 0;
    park_signal = sig;
    return 1;
}

static int rl_host_unpark(void)
{
    __atomic_store_n(&foreign_target, 0, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&foreign_epoch, 1, __ATOMIC_SEQ_CST);
    if (syscall(SYS_futex, &foreign_epoch, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0) < 0)
        return 0;
    __atomic_store_n(&admission, 0, __ATOMIC_SEQ_CST);
    return syscall(SYS_futex, &admission, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0) >= 0;
}

static int expired(struct timespec start)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
        return 1;
    return now.tv_sec - start.tv_sec > 2 || (now.tv_sec - start.tv_sec == 2 && now.tv_nsec >= start.tv_nsec);
}

struct task_entry {
    uint64_t ino;
    int64_t off;
    unsigned short len;
    unsigned char type;
    char name[];
};

static int known_task(int tid, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        if (foreign_ids[i] == tid)
            return 1;
    for (unsigned i = 0; i < RL_PATCH_PEERS; i++) {
        int owner = __atomic_load_n(&slots[i], __ATOMIC_SEQ_CST);
        if (owner == tid || owner == -tid)
            return 1;
    }
    return 0;
}

static int park_foreign(int self, int pid, struct timespec start)
{
    unsigned count = 0, before;
    uint64_t epoch = __atomic_load_n(&foreign_epoch, __ATOMIC_SEQ_CST);
    do {
        before = count;
        int fd = open("/proc/self/task", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0)
            return 0;
        _Alignas(uint64_t) char buf[4096];
        long n;
        while ((n = syscall(SYS_getdents64, fd, buf, sizeof buf)) > 0) {
            for (long at = 0; at < n;) {
                struct task_entry *e = (void *)(buf + at);
                at += e->len;
                int tid = 0;
                for (const char *p = e->name; *p >= '0' && *p <= '9'; p++)
                    tid = 10 * tid + (*p - '0');
                if (!tid || tid == self || known_task(tid, count))
                    continue;
                if (count == RL_PATCH_PEERS || expired(start))
                    goto fail;
                uint64_t request = epoch << 32 | (unsigned)tid;
                __atomic_store_n(&foreign_target, request, __ATOMIC_SEQ_CST);
                if (syscall(SYS_tgkill, pid, tid, park_signal)) {
                    if (errno == ESRCH)
                        continue;
                    goto fail;
                }
                while (__atomic_load_n(&foreign_target, __ATOMIC_SEQ_CST) == request) {
                    if (syscall(SYS_tgkill, pid, tid, 0) && errno == ESRCH)
                        break;
                    if (expired(start))
                        goto fail;
                    syscall(SYS_sched_yield);
                }
                if (__atomic_load_n(&foreign_target, __ATOMIC_SEQ_CST) != request)
                    foreign_ids[count++] = tid;
            }
        }
        close(fd);
        if (n < 0)
            return 0;
        continue;
    fail:
        close(fd);
        return 0;
    } while (count != before);
    return 1;
}

static int rl_host_park(void)
{
    struct timespec start;
    if (!park_init() || clock_gettime(CLOCK_MONOTONIC, &start))
        return 0;
    for (;;) {
        int empty = 0;
        if (__atomic_compare_exchange_n(&admission, &empty, -1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
        if (expired(start))
            return 0;
        syscall(SYS_sched_yield);
    }
    int self = (int)syscall(SYS_gettid), pid = getpid();
    for (int i = 0; i < RL_PATCH_PEERS; i++) {
        int tid = __atomic_load_n(&slots[i], __ATOMIC_SEQ_CST);
        if (tid <= 0 || tid == self)
            continue;
        if (syscall(SYS_tgkill, pid, tid, park_signal) && __atomic_load_n(&slots[i], __ATOMIC_SEQ_CST) == tid)
            goto cancel;
        while (__atomic_load_n(&slots[i], __ATOMIC_SEQ_CST) == tid) {
            if (expired(start))
                goto cancel;
            syscall(SYS_sched_yield);
        }
    }
    if (!park_foreign(self, pid, start) || expired(start))
        goto cancel;
    return 1;
cancel:
    if (!rl_host_unpark()) {
        static const char msg[] = "relift: cannot resume threads after code patch cancellation\n";
        rl_signal_stop(msg, sizeof msg - 1);
    }
    return 0;
}
#elif defined(__APPLE__)
static thread_t parked[RL_PATCH_PEERS];
static unsigned parked_count;

static int rl_host_park(void)
{
    thread_t self = mach_thread_self();
    unsigned before;
    do {
        before = parked_count;
        thread_act_array_t threads;
        mach_msg_type_number_t n;
        if (task_threads(mach_task_self(), &threads, &n) != KERN_SUCCESS)
            return 0;
        for (unsigned i = 0; i < n; i++) {
            thread_t t = threads[i];
            unsigned k = 0;
            while (k < parked_count && parked[k] != t)
                k++;
            if (t == self || k < parked_count) {
                mach_port_deallocate(mach_task_self(), t);
                continue;
            }
            if (parked_count == RL_PATCH_PEERS || thread_suspend(t) != KERN_SUCCESS)
                return 0;
            parked[parked_count++] = t;
        }
        mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)threads, n * sizeof(*threads));
    } while (before != parked_count);
    mach_port_deallocate(mach_task_self(), self);
    return 1;
}

static int rl_host_unpark(void)
{
    while (parked_count) {
        thread_t t = parked[--parked_count];
        if (thread_resume(t) != KERN_SUCCESS)
            return 0;
        mach_port_deallocate(mach_task_self(), t);
    }
    return 1;
}
#endif
#endif
