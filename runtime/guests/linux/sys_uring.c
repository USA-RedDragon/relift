#include "linux_priv.h"

#if defined(RELIFT_LINUX_IO_URING_TEST_BUILD) && RELIFT_LINUX_IO_URING_TEST_BUILD == 1
#include "arch.h"
#include "gorder.h"
#include "hostfs2.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    UR_SQ, UR_CQ, UR_SQES, UR_AREAS,
    UR_HEAD = 0, UR_TAIL = 4, UR_MASK = 8, UR_ENTRIES = 12,
    UR_CQ_OVERFLOW = 16, UR_SQ_DROPPED = 20, UR_DATA = 64,
    UR_SQE_SIZE = 64, UR_CQE_SIZE = 16, UR_GETEVENTS = 1,
    UR_REGISTER_PROBE = 8, UR_OP_SUPPORTED = 1, UR_MAX_ENTRIES = 32768
};

typedef struct uring_state {
    uint32_t sq_head, cq_tail, sq_dropped, cq_overflow;
} uring_state;

typedef struct lx_uring {
    rl_shm area[UR_AREAS];
    rl_shm private;
    uint64_t area_len[UR_AREAS];
    uint32_t sq_entries, cq_entries;
    uring_state *state;
} lx_uring;

static bool uring_enabled;

void lx_uring_init(void)
{
#if !defined(_WIN32) && !defined(__wasi__)
    const char *value = getenv(LX_URING_TEST_ENV);
    uring_enabled = value && !strcmp(value, "1") &&
                    (!strcmp(lx_arch_name, "x86_64") || !strcmp(lx_arch_name, "aarch64"));
#endif
    hio_unsetenv(LX_URING_TEST_ENV);
}

static uint32_t ring_load(uint8_t *p, unsigned at, memory_order order)
{
    return lx_g32(atomic_load_explicit((_Atomic uint32_t *)(void *)(p + at), order));
}

static void ring_store(uint8_t *p, unsigned at, uint32_t v, memory_order order)
{
    atomic_store_explicit((_Atomic uint32_t *)(void *)(p + at), lx_g32(v), order);
}

static void ring_destroy(void *data)
{
    lx_uring *ring = data;
    for (unsigned i = 0; i < UR_AREAS; ++i)
        if (ring->area[i].host)
            rl_shm_destroy(&ring->area[i]);
    if (ring->state)
        rl_shm_destroy(&ring->private);
    free(ring);
}

static lx_uring *ring_create(uint32_t entries)
{
    lx_uring *ring = calloc(1, sizeof *ring);
    if (!ring)
        return NULL;
    if (rl_shm_create(&ring->private, sizeof *ring->state) != 0) {
        ring_destroy(ring);
        return NULL;
    }
    ring->state = (void *)ring->private.host;
    *ring->state = (uring_state){0};
    uint32_t cq = entries * 2;
    uint32_t sizes[UR_AREAS] = {UR_DATA + entries * 4, UR_DATA + cq * UR_CQE_SIZE, entries * UR_SQE_SIZE};
    for (unsigned i = 0; i < UR_AREAS; ++i) {
        ring->area_len[i] = lx_page_up(sizes[i]);
        if (rl_shm_create(&ring->area[i], ring->area_len[i]) != 0) {
            ring_destroy(ring);
            return NULL;
        }
    }
    ring->sq_entries = entries;
    ring->cq_entries = cq;
    ring_store(ring->area[UR_SQ].host, UR_ENTRIES, entries, memory_order_relaxed);
    ring_store(ring->area[UR_CQ].host, UR_ENTRIES, cq, memory_order_relaxed);
    ring_store(ring->area[UR_SQ].host, UR_MASK, entries - 1, memory_order_relaxed);
    ring_store(ring->area[UR_CQ].host, UR_MASK, cq - 1, memory_order_relaxed);
    return ring;
}

int64_t lx_uring_setup(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!uring_enabled)
        return -L_ENOSYS;
    uint32_t n = (uint32_t)a[0], params[30];
    if (!n || n > UR_MAX_ENTRIES)
        return -L_EINVAL;
    if (!lx_get_u32s(a[1], params, 30) || !lx_ok(a[1], sizeof params, RL_VM_W))
        return -L_EFAULT;
    if (params[2] || params[7] || params[8] || params[9])
        return -L_EINVAL;
    uint32_t entries = 1;
    while (entries < n)
        entries <<= 1;
    lx_uring *ring = ring_create(entries);
    if (!ring)
        return -L_ENOMEM;
    const uint32_t out[30] = {
        [0] = entries, [1] = entries * 2,
        [10] = UR_HEAD, [11] = UR_TAIL, [12] = UR_MASK, [13] = UR_ENTRIES,
        [14] = 16, [15] = UR_SQ_DROPPED, [16] = UR_DATA,
        [20] = UR_HEAD, [21] = UR_TAIL, [22] = UR_MASK, [23] = UR_ENTRIES,
        [24] = UR_CQ_OVERFLOW, [25] = UR_DATA, [26] = 20,
    };
    if (!lx_put_u32s(a[1], out, 30)) {
        ring_destroy(ring);
        return -L_EFAULT;
    }
    return lx_fd_install_object(LX_FD_IO_URING, ring, ring_destroy, true, -1, 0);
}

static void ring_complete(lx_uring *ring, uint64_t data, int32_t result)
{
    uint8_t *cq = ring->area[UR_CQ].host;
    uint32_t head = ring_load(cq, UR_HEAD, memory_order_acquire);
    uring_state *state = ring->state;
    if (state->cq_tail - head >= ring->cq_entries) {
        ring_store(cq, UR_CQ_OVERFLOW, ++state->cq_overflow, memory_order_relaxed);
        return;
    }
    uint8_t *cqe = cq + UR_DATA + (state->cq_tail & (ring->cq_entries - 1)) * UR_CQE_SIZE;
    uint32_t res = lx_g32((uint32_t)result);
    uint32_t flags = 0;
    memcpy(cqe, &data, sizeof data);
    memcpy(cqe + 8, &res, sizeof res);
    memcpy(cqe + 12, &flags, sizeof flags);
    ring_store(cq, UR_TAIL, ++state->cq_tail, memory_order_release);
}

int64_t lx_uring_enter(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!uring_enabled)
        return -L_ENOSYS;
    uint32_t flags = (uint32_t)a[3];
    if (flags & ~(uint32_t)UR_GETEVENTS)
        return -L_EINVAL;
    void *data;
    int64_t rc = lx_fd_get_object((int32_t)a[0], LX_FD_IO_URING, &data);
    if (rc)
        return rc;
    if ((flags & UR_GETEVENTS) && a[4])
        return -L_ENOTSUP;
    lx_uring *ring = data;
#if defined(__linux__)
    rc = hio_uring_lock(ring->private.fd, true);
    if (rc < 0)
        return rc;
#endif
    uring_state *state = ring->state;
    uint8_t *sq = ring->area[UR_SQ].host;
    uint8_t *cq = ring->area[UR_CQ].host;
    uint32_t available = ring_load(sq, UR_TAIL, memory_order_acquire) - state->sq_head;
    if (available > ring->sq_entries)
        available = ring->sq_entries;
    uint32_t submit = (uint32_t)a[1];
    if (submit > available)
        submit = available;
    uint32_t done = 0;
    for (; done < submit; ++done) {
        uint32_t slot = state->sq_head++ & (ring->sq_entries - 1);
        uint32_t idx = ring_load(sq, UR_DATA + slot * 4, memory_order_relaxed);
        if (idx >= ring->sq_entries) {
            ring_store(sq, UR_SQ_DROPPED, ++state->sq_dropped, memory_order_relaxed);
            break;
        }
        uint8_t sqe[UR_SQE_SIZE];
        memcpy(sqe, ring->area[UR_SQES].host + idx * UR_SQE_SIZE, sizeof sqe);
        uint64_t user_data;
        memcpy(&user_data, sqe + 32, sizeof user_data);
        uint32_t nop_flags;
        memcpy(&nop_flags, sqe + 28, sizeof nop_flags);
        int32_t result = sqe[0] || sqe[1] || nop_flags ? -L_EINVAL : 0;
        ring_complete(ring, user_data, result);
    }
    ring_store(sq, UR_HEAD, state->sq_head, memory_order_release);
    uint32_t ready = state->cq_tail - ring_load(cq, UR_HEAD, memory_order_acquire);
#if defined(__linux__)
    rc = hio_uring_lock(ring->private.fd, false);
    if (rc < 0)
        return rc;
#endif
    uint32_t min = (uint32_t)a[2];
    if (min > ring->cq_entries)
        min = ring->cq_entries;
    if (done == 0 && (flags & UR_GETEVENTS) && (ready > ring->cq_entries || ready < min))
        return -L_ENOTSUP;
    return done;
}

int64_t lx_uring_register(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (!uring_enabled)
        return -L_ENOSYS;
    void *object;
    int64_t rc = lx_fd_get_object((int32_t)a[0], LX_FD_IO_URING, &object);
    if (rc)
        return rc;
    if ((uint32_t)a[1] != UR_REGISTER_PROBE)
        return -L_EINVAL;
    uint32_t count = (uint32_t)a[3];
    if (count > 256)
        return -L_EINVAL;
    uint8_t probe[16 + 256 * 8];
    size_t size = 16 + count * 8;
    uint64_t at = lx_arch_untag(a[2]);
    if (!lx_ok(at, size, RL_VM_R | RL_VM_W))
        return -L_EFAULT;
    rl_vm_kernel_read(&lx.vm, probe, at, size);
    for (size_t i = 0; i < size; ++i)
        if (probe[i])
            return -L_EINVAL;
    if (count) {
        probe[1] = 1;
        probe[18] = UR_OP_SUPPORTED;
    }
    return rl_vm_kernel_write_checked(&lx.vm, at, probe, size) == 0 ? 0 : -L_EFAULT;
}

int64_t lx_uring_mmap_locked(rl_ctx *c, uint8_t *mem, const uint64_t a[6], const void *data)
{
    const lx_uring *ring = data;
    uint64_t flags = a[3];
    uint64_t allowed = L_MAP_SHARED | L_MAP_POPULATE;
    uint64_t prot = a[2];
    if (a[0] || (flags & ~allowed) || !(flags & L_MAP_SHARED) || (prot & ~(uint64_t)(L_PROT_READ | L_PROT_WRITE)))
        return -L_EINVAL;
    unsigned area;
    switch (a[5]) {
    case 0: area = UR_SQ; break;
    case 0x08000000: area = UR_CQ; break;
    case 0x10000000: area = UR_SQES; break;
    default: return -L_EINVAL;
    }
    const rl_shm *backing = &ring->area[area];
    if (a[1] == 0 || a[1] > ring->area_len[area])
        return -L_EINVAL;
    uint64_t size = lx_page_up(a[1]);
    if (size & (lx.vm.host_page - 1))
        return -L_ENOTSUP;
    uint64_t at = lx_guest_share_locked(backing, size, 0);
    if (!at)
        return -L_ENOMEM;
    if (prot != (L_PROT_READ | L_PROT_WRITE)) {
        const uint64_t protect[6] = {at, size, prot};
        int64_t rc = lx_sys_mprotect(c, mem, protect);
        if (rc < 0) {
            lx_sys_munmap(c, mem, protect);
            return rc;
        }
    }
    return (int64_t)at;
}

bool lx_uring_fork_locked(void)
{
#if !defined(__linux__)
    for (int i = 0; i < LX_MAX_FDS; ++i) {
        void *object;
        if (lx_fd_get_object(i, LX_FD_IO_URING, &object) == 0) {
            rl_report_unknown(0x4c585552464f524bull, "linux", "io_uring: fork with a live ring is not implemented on this host");
            return false;
        }
    }
#endif
    return true;
}
#endif
