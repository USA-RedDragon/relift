/** @file umtx.c
 * @brief FreeBSD eec2228f kern_umtx.c do_wait and kern_umtx_wake.
 * In a single private address space, all simple waits key on the guest address.
 */
#include "orbis_int.h"

#include <relift/mutex.h>

typedef struct word_wait {
    uint64_t addr;
    rl_cond changed;
    bool ready;
    struct word_wait *next;
} word_wait;

static rl_mutex lock = RL_MUTEX_INIT;
static word_wait *head;

void rl_orbis_word_wake(uint64_t addr, int count)
{
    rl_mutex_lock(&lock);
    for (word_wait *w = head; w; w = w->next) {
        if (!w->ready && w->addr == addr) {
            w->ready = true;
            rl_cond_signal(&w->changed);
            if (count <= 1)
                break;
            count--;
        }
    }
    rl_mutex_unlock(&lock);
}

static int wait_budget(uint64_t addr, uint64_t *budget)
{
    int64_t ts[2];
    if (!rl_orbis_guest_accessible(addr, sizeof ts, RL_VM_R) || !rl_orbis_read(addr, ts, sizeof ts))
        return RL_ORBIS_EFAULT;
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
        return RL_ORBIS_EINVAL;
    if ((uint64_t)ts[0] > (UINT64_MAX - (uint64_t)ts[1]) / 1000000000)
        return RL_ORBIS_EINVAL;
    *budget = (uint64_t)ts[0] * 1000000000 + (uint64_t)ts[1];
    return 0;
}

static int wait_word(uint64_t addr, size_t width, uint64_t expected, bool timed, uint64_t budget)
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
    rl_cond_init(&waiter.changed);
    *p = &waiter;
    uint64_t start = timed ? rl_clock_ns() : 0;
    while (!waiter.ready) {
        uint64_t elapsed = timed ? rl_clock_ns() - start : 0;
        if (timed && elapsed >= budget)
            break;
        uint64_t remaining = budget - elapsed;
        int64_t wait = remaining > 1000000000 ? 1000000000 : (int64_t)remaining;
        (void)rl_cond_wait(&waiter.changed, &lock, timed ? wait : -1);
    }
    rl_cond_destroy(&waiter.changed);
    p = &head;
    while (*p != &waiter)
        p = &(*p)->next;
    *p = waiter.next;
    return waiter.ready ? 0 : RL_ORBIS_ETIMEDOUT;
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
    uint64_t budget = 0;
    int ec = k->a[4] ? wait_budget(k->a[4], &budget) : 0;
    if (ec)
        return -ec;
    rl_mutex_lock(&lock);
    ec = wait_word(k->a[0], op == 2 ? 8 : 4, k->a[2], k->a[4] != 0, budget);
    rl_mutex_unlock(&lock);
    return -ec;
}
