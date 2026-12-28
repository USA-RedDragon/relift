/** @file umtx.c
 * @brief FreeBSD eec2228f kern_umtx.c do_wait and kern_umtx_wake.
 * In a single private address space, all simple waits key on the guest address.
 */
#include "orbis_int.h"

#include <errno.h>
#include <time.h>

typedef struct word_wait {
    uint64_t addr;
    bool ready;
    struct word_wait *next;
} word_wait;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static word_wait *head;

void rl_orbis_word_wake(uint64_t addr, int count)
{
    pthread_mutex_lock(&lock);
    bool notify = false;
    for (word_wait *w = head; w; w = w->next) {
        if (!w->ready && w->addr == addr) {
            notify = w->ready = true;
            if (count <= 1)
                break;
            count--;
        }
    }
    if (notify)
        pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

static int deadline(uint64_t addr, struct timespec *until)
{
    int64_t ts[2];
    if (!rl_orbis_guest_accessible(addr, sizeof ts, RL_VM_R) || !rl_orbis_read(addr, ts, sizeof ts))
        return RL_ORBIS_EFAULT;
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000 || !timespec_get(until, TIME_UTC))
        return RL_ORBIS_EINVAL;
    long ns = until->tv_nsec + (long)ts[1];
    if (ts[0] > INT64_MAX - until->tv_sec - 1)
        return RL_ORBIS_EINVAL;
    until->tv_sec += ts[0] + ns / 1000000000;
    until->tv_nsec = ns % 1000000000;
    return 0;
}

static int wait_word(uint64_t addr, size_t width, uint64_t expected, const struct timespec *until)
{
    if (addr % width || !rl_orbis_guest_accessible(addr, width, RL_VM_R))
        return RL_ORBIS_EFAULT;
    rl_vm *vm = rl_orbis_vm();
    pthread_mutex_lock(&vm->lock);
    rl_vm_block b = rl_vm_query(vm, addr);
    if (!b.tag || !(b.perm & RL_VM_R)) {
        pthread_mutex_unlock(&vm->lock);
        return RL_ORBIS_EFAULT;
    }
    uint64_t value = width == 8 ? __atomic_load_n((uint64_t *)(vm->base + addr), __ATOMIC_ACQUIRE)
                                : __atomic_load_n((uint32_t *)(vm->base + addr), __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&vm->lock);
    if (value != expected)
        return 0;
    word_wait waiter = { .addr = addr };
    word_wait **p = &head;
    while (*p)
        p = &(*p)->next;
    *p = &waiter;
    int rc = 0;
    while (!waiter.ready && !rc)
        rc = until ? pthread_cond_timedwait(&changed, &lock, until) : pthread_cond_wait(&changed, &lock);
    p = &head;
    while (*p != &waiter)
        p = &(*p)->next;
    *p = waiter.next;
    return waiter.ready ? 0 : rc == ETIMEDOUT ? RL_ORBIS_ETIMEDOUT : RL_ORBIS_EINVAL;
}

int64_t rl_orbis_sys_umtx(const rl_orbis_call *k)
{
    uint32_t op = (uint32_t)k->a[1];
    if (op == 3 || op == 16) {
        rl_orbis_word_wake(k->a[0], (int32_t)k->a[2]);
        return 0;
    }
    if (op != 2 && op != 11 && op != 15)
        rl_orbis_stop("orbis-syscall", "unsupported _umtx_op operation %u", op);
    struct timespec until;
    int ec = k->a[4] ? deadline(k->a[4], &until) : 0;
    if (ec)
        return -ec;
    pthread_mutex_lock(&lock);
    ec = wait_word(k->a[0], op == 2 ? 8 : 4, k->a[2], k->a[4] ? &until : NULL);
    pthread_mutex_unlock(&lock);
    return -ec;
}
