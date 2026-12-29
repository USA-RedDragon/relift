/**
 * @file sys_mem.c
 * @brief The memory calls mem.c does not make: page locks (mlock, mlock2,
 * munlock, mlockall, munlockall), residency (mincore), write-back (msync),
 * seals (mseal), remap_file_pages, the NUMA policy calls of a kernel with one
 * memory node (mbind, set_mempolicy, get_mempolicy, set_mempolicy_home_node,
 * migrate_pages, move_pages), membarrier, protection keys and shadow stacks
 * of a CPU without them, process_madvise, process_mrelease, and the file
 * advice calls (readahead, fadvise64, cachestat). The per-range state the
 * kernel keeps in its vmas (locks, seals, fork and dump advice, guard pages,
 * the shared file behind a mapping, the range's policy) lives in a sorted list
 * of ranges here, kept in step with mem.c by the lxmisc.h hooks under lx_big.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "hostmisc.h"
#include "lxmisc.h"

#include <stdlib.h>
#include <string.h>

enum {
    V_LOCKED = 1u << 0,
    V_ONFAULT = 1u << 1,
    V_DONTFORK = 1u << 2,
    V_WIPE = 1u << 3,
    V_SEALED = 1u << 4,
    V_DONTDUMP = 1u << 5,
    V_FILE = 1u << 6,
    V_SHARED = 1u << 7,
    V_GUARD = 1u << 8,
    V_POLICY = 1u << 9,
    V_AIO_RING = 1u << 10,
};

enum { MPOL_DEFAULT, MPOL_PREFERRED, MPOL_BIND, MPOL_INTERLEAVE, MPOL_LOCAL, MPOL_PREFERRED_MANY, MPOL_WEIGHTED_INTERLEAVE, MPOL_MAX };
enum { MPOL_F_STATIC_NODES = 1 << 15, MPOL_F_RELATIVE_NODES = 1 << 14, MPOL_F_NUMA_BALANCING = 1 << 13 };
enum { MPOL_MODE_FLAGS = MPOL_F_STATIC_NODES | MPOL_F_RELATIVE_NODES | MPOL_F_NUMA_BALANCING };
enum { MPOL_F_NODE = 1, MPOL_F_ADDR = 2, MPOL_F_MEMS_ALLOWED = 4 };
enum { MPOL_MF_STRICT = 1, MPOL_MF_MOVE = 2, MPOL_MF_MOVE_ALL = 4, MPOL_MF_VALID = 7 };
/** @brief MAX_NUMNODES of the kernel the guest sees: NODES_SHIFT 10, as distribution kernels build it. */
#define MAX_NUMNODES 1024u
/** @brief 64-bit words of a node mask. */
#define NODE_WORDS (MAX_NUMNODES / 64)
/** @brief NUMA_NO_NODE. */
#define NO_NODE 0xffffu

/** @brief A memory policy: the mode with its flags and the nodes (bit n for node n; only node 0 exists). */
typedef struct mpol {
    uint16_t mode, flags;
    uint16_t home;
    uint64_t nodes[NODE_WORDS];
} mpol;

/** @brief A range of guest pages with the same state; the list keeps only ranges whose state is not the default. */
typedef struct vseg {
    uint64_t lo, hi;
    uint32_t flags;
    /** @brief The guest permission (RL_VM_*) a guard page had before MADV_GUARD_INSTALL, kept for MADV_GUARD_REMOVE. */
    uint32_t gperm;
    /** @brief Index in g_files of the shared file mapped here, or -1. */
    int file;
    /** @brief The file offset of lo. */
    uint64_t off;
    /** @brief The range's policy (mbind) when V_POLICY. */
    mpol pol;
} vseg;

/** @brief A mapping's pinned file and original mount, shared by all surviving slices. */
typedef struct vfile {
    int host;
    int refs;
    uint64_t mount_id;
} vfile;

static vseg *g_seg;
static size_t g_nseg;
static vfile *g_files;
static size_t g_nfiles;
/** @brief mlockall(MCL_FUTURE): V_LOCKED and V_ONFAULT for new mappings. */
static uint32_t g_future;

/** @brief A change to the state of every page of a range. */
typedef struct vop {
    uint64_t lo;
    uint32_t set, clear;
    bool set_file;
    int file;
    uint64_t off;
    bool set_gperm;
    uint32_t gperm;
    bool set_pol;
    mpol pol;
} vop;

static bool pol_eq(const mpol *a, const mpol *b) { return memcmp(a, b, sizeof *a) == 0; }

static bool nodes_empty(const uint64_t *n)
{
    for (unsigned i = 0; i < NODE_WORDS; i++)
        if (n[i])
            return false;
    return true;
}

static bool seg_plain(const vseg *s) { return (s->flags & ~(uint32_t)(V_FILE | V_SHARED)) == 0 && s->file < 0; }

static bool seg_joins(const vseg *a, const vseg *b)
{
    return a->hi == b->lo && a->flags == b->flags && a->gperm == b->gperm && a->file == b->file && pol_eq(&a->pol, &b->pol) &&
           (a->file < 0 || a->off + (a->hi - a->lo) == b->off);
}

static bool emit(vseg **out, size_t *n, size_t *cap, vseg s, bool keep_kind)
{
    if (s.lo >= s.hi || (!keep_kind && seg_plain(&s)) || (s.flags == 0 && s.file < 0))
        return true;
    if (*n && seg_joins(&(*out)[*n - 1], &s)) {
        (*out)[*n - 1].hi = s.hi;
        return true;
    }
    if (*n == *cap) {
        size_t c = *cap ? *cap * 2 : 16;
        vseg *g = realloc(*out, c * sizeof *g);
        if (!g)
            return false;
        *out = g;
        *cap = c;
    }
    (*out)[(*n)++] = s;
    return true;
}

static vseg slice(vseg s, uint64_t lo, uint64_t hi)
{
    if (s.file >= 0)
        s.off += lo - s.lo;
    s.lo = lo;
    s.hi = hi;
    return s;
}

static vseg changed(vseg s, const vop *op)
{
    s.flags = (s.flags & ~op->clear) | op->set;
    if (op->set_file) {
        s.file = op->file;
        s.off = op->file >= 0 ? op->off + (s.lo - op->lo) : 0;
    }
    if (op->set_gperm)
        s.gperm = op->gperm;
    if (op->set_pol)
        s.pol = op->pol;
    if (!(s.flags & V_GUARD))
        s.gperm = 0;
    if (!(s.flags & V_POLICY))
        memset(&s.pol, 0, sizeof s.pol);
    return s;
}

/** @brief Applies op to every page of [lo, hi): 0, or -ENOMEM with the list unchanged. */
static int64_t vapply(uint64_t lo, uint64_t hi, const vop *op)
{
    if (lo >= hi)
        return 0;
    vseg *out = NULL;
    size_t n = 0, cap = 0;
    uint64_t cur = lo;
    bool ok = true;
    const vseg plain = { .file = -1 };
    for (size_t i = 0; i < g_nseg && ok; i++) {
        vseg s = g_seg[i];
        if (s.hi <= lo) {
            ok = emit(&out, &n, &cap, s, true);
            continue;
        }
        if (s.lo >= hi) {
            if (cur < hi) {
                ok = emit(&out, &n, &cap, changed(slice(plain, cur, hi), op), true);
                cur = hi;
            }
            ok = ok && emit(&out, &n, &cap, s, true);
            continue;
        }
        if (s.lo < lo)
            ok = emit(&out, &n, &cap, slice(s, s.lo, lo), true);
        if (cur < s.lo)
            ok = ok && emit(&out, &n, &cap, changed(slice(plain, cur, s.lo), op), true);
        uint64_t a = s.lo > lo ? s.lo : lo, b = s.hi < hi ? s.hi : hi;
        ok = ok && emit(&out, &n, &cap, changed(slice(s, a, b), op), true);
        cur = b;
        if (s.hi > hi)
            ok = ok && emit(&out, &n, &cap, slice(s, hi, s.hi), true);
    }
    if (ok && cur < hi)
        ok = emit(&out, &n, &cap, changed(slice(plain, cur, hi), op), true);
    if (!ok) {
        free(out);
        return -L_ENOMEM;
    }
    for (size_t i = 0; i < n; i++)
        if (out[i].file >= 0)
            g_files[out[i].file].refs++;
    for (size_t i = 0; i < g_nseg; i++)
        if (g_seg[i].file >= 0)
            g_files[g_seg[i].file].refs--;
    for (size_t i = 0; i < g_nfiles; i++)
        if (g_files[i].host >= 0 && g_files[i].refs <= 0) {
            hio_close(g_files[i].host);
            g_files[i].host = -1;
            g_files[i].refs = 0;
        }
    free(g_seg);
    g_seg = out;
    g_nseg = n;
    return 0;
}

/** @brief The state of the page at a (a copy of its range, or the default). */
static vseg seg_at(uint64_t a)
{
    for (size_t i = 0; i < g_nseg; i++)
        if (g_seg[i].lo <= a && a < g_seg[i].hi)
            return g_seg[i];
    vseg d = { .lo = a, .hi = a + L_PAGE, .file = -1 };
    return d;
}

/** @brief The end of the run of pages from a (below hi) whose state matches the page at a in the bits of mask. */
static uint64_t run_end(uint64_t a, uint64_t hi, uint32_t mask)
{
    uint32_t want = seg_at(a).flags & mask;
    uint64_t at = a;
    while (at < hi) {
        vseg s = seg_at(at);
        if ((s.flags & mask) != want)
            break;
        uint64_t next = s.hi;
        if (s.flags == 0 && s.file < 0) {
            next = hi;
            for (size_t i = 0; i < g_nseg; i++)
                if (g_seg[i].lo > at && g_seg[i].lo < next)
                    next = g_seg[i].lo;
        }
        at = next < hi ? next : hi;
    }
    return at;
}

static bool any_flag(uint64_t lo, uint64_t hi, uint32_t flag)
{
    for (size_t i = 0; i < g_nseg; i++)
        if (g_seg[i].lo < hi && g_seg[i].hi > lo && (g_seg[i].flags & flag))
            return true;
    return false;
}

/** @brief Bytes of [lo, hi) whose ranges have flag. */
static uint64_t count_flag(uint64_t lo, uint64_t hi, uint32_t flag)
{
    uint64_t n = 0;
    for (size_t i = 0; i < g_nseg; i++) {
        const vseg *s = &g_seg[i];
        if (!(s->flags & flag) || s->hi <= lo || s->lo >= hi)
            continue;
        uint64_t a = s->lo > lo ? s->lo : lo, b = s->hi < hi ? s->hi : hi;
        n += b - a;
    }
    return n;
}

/** @brief Guest permission bits as the L_PROT_* protection lx_code_protect takes. */
static uint32_t prot_of(uint32_t perm)
{
    uint32_t p = 0;
    if (perm & RL_VM_R)
        p |= L_PROT_READ;
    if (perm & RL_VM_W)
        p |= L_PROT_WRITE;
    if (perm & RL_VM_X)
        p |= L_PROT_EXEC;
    return p;
}

/** @brief The mapped block at or after a (its first address in *lo, its end in *hi): false when no page from a up is mapped. */
static bool next_mapped(uint64_t a, uint64_t *lo, uint64_t *hi, uint32_t *perm)
{
    while (a < lx.vm.size) {
        rl_vm_block b = rl_vm_query(&lx.vm, a);
        if (b.tag != 0) {
            *lo = a;
            *hi = b.addr + b.size;
            if (perm)
                *perm = b.perm;
            return true;
        }
        a = b.addr + b.size;
    }
    return false;
}

/** @brief Whether every page of [lo, hi) is mapped (an empty range is). */
static bool all_mapped(uint64_t lo, uint64_t hi)
{
    if (lo >= hi)
        return true;
    if (!rl_vm_contains(&lx.vm, lo, hi - lo))
        return false;
    return lx_mapped(lo, hi - lo);
}

void lx_vma_zero(uint64_t addr, uint64_t size, uint32_t perm)
{
    rl_vm_set(&lx.vm, addr, size, RL_VM_NONE, 1, RL_VM_DISCARD);
    rl_vm_set(&lx.vm, addr, size, perm, 1, RL_VM_KEEP);
}

static uint64_t host_page(void) { return lx.vm.host_page ? lx.vm.host_page : L_PAGE; }

/**
 * @brief Locks or unlocks the host pages under [lo, hi), where the guest can
 * read them. An unlock keeps a host page locked while another guest page in it
 * still is.
 */
static int64_t host_lock(uint64_t lo, uint64_t hi, bool on)
{
    uint64_t hp = host_page();
    uint64_t a = lo & ~(hp - 1), b = (hi + hp - 1) & ~(hp - 1);
    if (!on) {
        if (a < lo && any_flag(a, lo, V_LOCKED))
            a += hp;
        if (b > hi && any_flag(hi, b, V_LOCKED))
            b -= hp;
    }
    int64_t err = 0;
    for (uint64_t at = a; at < b;) {
        rl_vm_block blk = rl_vm_query(&lx.vm, at);
        uint64_t end = blk.addr + blk.size < b ? blk.addr + blk.size : b;
        uint64_t s = at & ~(hp - 1), e = (end + hp - 1) & ~(hp - 1);
        if (blk.tag != 0 && (blk.perm & RL_VM_R)) {
            int64_t r = hmx_lock(rl_mem_base() + s, (size_t)(e - s), on);
            if (r < 0 && on && !err)
                err = r;
        }
        at = end;
    }
    return err;
}

static uint64_t lock_limit_pages(void)
{
    uint64_t l = lx.rlim[L_RLIMIT_MEMLOCK][0];
    return l == L_RLIM_INFINITY ? UINT64_MAX : l / L_PAGE;
}

static uint64_t locked_pages(void) { return count_flag(0, UINT64_MAX, V_LOCKED) / L_PAGE; }

/** @brief apply_vma_lock_flags: sets the lock state flags (V_LOCKED, V_ONFAULT or none) over [start, start + len). */
static int64_t apply_lock(uint64_t start, uint64_t len, uint32_t flags)
{
    uint64_t end = lx_guest_ulong(start + len);
    if (end < start)
        return -L_EINVAL;
    if (end == start)
        return 0;
    if (!rl_vm_contains(&lx.vm, start, 1) || rl_vm_query(&lx.vm, start).tag == 0)
        return -L_ENOMEM;
    uint64_t at = start;
    int64_t r = 0;
    while (at < end) {
        uint64_t lo, hi;
        if (!next_mapped(at, &lo, &hi, NULL) || lo != at)
            return -L_ENOMEM;
        if (hi > end)
            hi = end;
        bool was = any_flag(lo, hi, V_LOCKED);
        vop op = { .set = flags, .clear = V_LOCKED | V_ONFAULT };
        if ((r = vapply(lo, hi, &op)) < 0)
            return r;
        if (!(flags & V_LOCKED) && was)
            host_lock(lo, hi, false);
        at = hi;
    }
    return 0;
}

static int64_t do_mlock(uint64_t start, uint64_t len, uint32_t flags)
{
    if (lx.rlim[L_RLIMIT_MEMLOCK][0] == 0)
        return -L_EPERM;
    uint64_t off = start & (L_PAGE - 1);
    len = lx_guest_ulong(lx_page_up(len + off));
    start -= off;
    uint64_t limit = lock_limit_pages();
    uint64_t end = lx_guest_ulong(start + len);
    uint64_t locked = len / L_PAGE + locked_pages();
    if (locked > limit)
        locked -= count_flag(start, end, V_LOCKED) / L_PAGE;
    if (locked > limit)
        return -L_ENOMEM;
    if (end < start)
        return -L_EINVAL;
    if (!len)
        return 0;
    if (!all_mapped(start, end))
        return -L_ENOMEM;
    int64_t r = host_lock(start, end, true);
    if (r == -L_ENOMEM || r == -L_EAGAIN || r == -L_EPERM)
        r = -L_EAGAIN;
    if (!r) {
        vop op = { .set = flags, .clear = V_LOCKED | V_ONFAULT };
        r = vapply(start, end, &op);
    }
    if (r < 0) {
        for (uint64_t at = start; at < end;) {
            uint64_t next = run_end(at, end, V_LOCKED);
            if (!(seg_at(at).flags & V_LOCKED))
                host_lock(at, next, false);
            at = next;
        }
    }
    return r;
}

static int64_t sys_mlock(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_mlock(a[0], a[1], V_LOCKED);
}

static int64_t sys_mlock2(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[2] & ~1u)
        return -L_EINVAL;
    return do_mlock(a[0], a[1], V_LOCKED | ((uint32_t)a[2] & 1u ? V_ONFAULT : 0));
}

static int64_t sys_munlock(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t off = a[0] & (L_PAGE - 1);
    return apply_lock(a[0] - off, lx_guest_ulong(lx_page_up(a[1] + off)), 0);
}

enum { MCL_CURRENT = 1, MCL_FUTURE = 2, MCL_ONFAULT = 4 };

static int64_t sys_mlockall(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int flags = (int)a[0];
    if (!flags || (flags & ~(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT)) || flags == MCL_ONFAULT)
        return -L_EINVAL;
    if (lx.rlim[L_RLIMIT_MEMLOCK][0] == 0)
        return -L_EPERM;
    uint64_t total = 0, lo, hi, at = 0;
    while (next_mapped(at, &lo, &hi, NULL)) {
        total += hi - lo;
        at = hi;
    }
    if ((flags & MCL_CURRENT) && total / L_PAGE > lock_limit_pages())
        return -L_ENOMEM;
    uint32_t lockf = V_LOCKED | (flags & MCL_ONFAULT ? V_ONFAULT : 0);
    g_future = flags & MCL_FUTURE ? lockf : 0;
    if (!(flags & MCL_CURRENT))
        return 0;
    for (at = 0; next_mapped(at, &lo, &hi, NULL); at = hi) {
        vop op = { .set = lockf, .clear = V_LOCKED | V_ONFAULT };
        vapply(lo, hi, &op);
        host_lock(lo, hi, true);
    }
    return 0;
}

static int64_t sys_munlockall(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    g_future = 0;
    for (size_t i = 0; i < g_nseg;) {
        vseg s = g_seg[i];
        if (!(s.flags & V_LOCKED)) {
            i++;
            continue;
        }
        vop op = { .clear = V_LOCKED | V_ONFAULT };
        if (vapply(s.lo, s.hi, &op) < 0)
            return -L_ENOMEM;
        host_lock(s.lo, s.hi, false);
        i = 0;
    }
    return 0;
}

enum { MS_ASYNC = 1, MS_INVALIDATE = 2, MS_SYNC = 4 };

static int64_t sys_msync(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t start = a[0], len = a[1];
    int flags = (int)a[2];
    if (flags & ~(MS_ASYNC | MS_INVALIDATE | MS_SYNC))
        return -L_EINVAL;
    if (start & (L_PAGE - 1))
        return -L_EINVAL;
    if ((flags & MS_ASYNC) && (flags & MS_SYNC))
        return -L_EINVAL;
    len = lx_guest_ulong(lx_page_up(len));
    uint64_t end = lx_guest_ulong(start + len);
    if (end < start)
        return -L_ENOMEM;
    if (end == start)
        return 0;
    int64_t unmapped = 0;
    for (;;) {
        uint64_t lo, hi;
        if (!next_mapped(start, &lo, &hi, NULL))
            return -L_ENOMEM;
        if (start < lo) {
            if (flags == MS_ASYNC)
                return -L_ENOMEM;
            start = lo;
            if (start >= end)
                return -L_ENOMEM;
            unmapped = -L_ENOMEM;
        }
        uint64_t stop = hi < end ? hi : end;
        if ((flags & MS_INVALIDATE) && any_flag(start, stop, V_LOCKED))
            return -L_EBUSY;
        if (flags & MS_SYNC) {
            for (uint64_t at = start; at < stop;) {
                vseg s = seg_at(at);
                uint64_t e = run_end(at, stop, V_SHARED);
                if (s.file >= 0) {
                    uint64_t hp = host_page();
                    uint64_t x = at & ~(hp - 1), y = (e + hp - 1) & ~(hp - 1);
                    int64_t r = hmx_sync(rl_mem_base() + x, (size_t)(y - x), true);
                    if (r < 0)
                        return r;
                }
                at = e;
            }
        }
        start = stop;
        if (start >= end)
            return unmapped;
    }
}

static int64_t sys_mincore(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t start = a[0], len = a[1], vec = a[2];
    if (start & (L_PAGE - 1))
        return -L_EINVAL;
    if (start + len < start || start + len > lx.vm.size)
        return -L_ENOMEM;
    uint64_t pages = len / L_PAGE + ((len & (L_PAGE - 1)) != 0);
    if (vec + pages < vec || vec + pages > lx.vm.size)
        return -L_EFAULT;
    uint64_t hp = host_page();
    uint8_t buf[256];
    uint8_t hres[256];
    while (pages) {
        if (rl_vm_query(&lx.vm, start).tag == 0)
            return -L_ENOMEM;
        rl_vm_block b = rl_vm_query(&lx.vm, start);
        uint64_t n = (b.addr + b.size - start) / L_PAGE;
        if (n > pages)
            n = pages;
        if (n > sizeof buf)
            n = sizeof buf;
        uint64_t x = start & ~(hp - 1), y = (start + n * L_PAGE + hp - 1) & ~(hp - 1);
        uint64_t hn = (y - x) / hp;
        if (hn > sizeof hres) {
            hn = sizeof hres;
            uint64_t cap = (x + hn * hp - start) / L_PAGE;
            if (n > cap)
                n = cap;
        }
        int64_t r = hmx_resident(rl_mem_base() + x, (size_t)(hn * hp), hres);
        for (uint64_t i = 0; i < n; i++)
            buf[i] = r < 0 ? 0 : hres[(start + i * L_PAGE - x) / hp] & 1;
        if (!lx_put(vec, buf, n))
            return -L_EFAULT;
        pages -= n;
        vec += n;
        start += n * L_PAGE;
    }
    return 0;
}

static int64_t sys_mseal(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t start = a[0], len_in = a[1];
    if (a[2])
        return -L_EINVAL;
    if (start & (L_PAGE - 1))
        return -L_EINVAL;
    uint64_t len = lx_page_up(len_in);
    if (len_in && !len)
        return -L_EINVAL;
    uint64_t end = start + len;
    if (end < start)
        return -L_EINVAL;
    if (end == start)
        return 0;
    if (!all_mapped(start, end))
        return -L_ENOMEM;
    vop op = { .set = V_SEALED };
    return vapply(start, end, &op);
}

static int64_t sys_remap_file_pages(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t start = a[0] & ~(L_PAGE - 1), size = a[1] & ~(L_PAGE - 1), prot = a[2], pgoff = a[3];
    if (prot)
        return -L_EINVAL;
    if (start + size <= start)
        return -L_EINVAL;
    if (pgoff + size / L_PAGE < pgoff)
        return -L_EINVAL;
    if (!rl_vm_contains(&lx.vm, start, size))
        return -L_EINVAL;
    vseg s = seg_at(start);
    if (rl_vm_query(&lx.vm, start).tag == 0 || !(s.flags & V_SHARED) || s.file < 0)
        return -L_EINVAL;
    for (uint64_t at = start; at < start + size;) {
        vseg t = seg_at(at);
        if (rl_vm_query(&lx.vm, at).tag == 0 || t.file != s.file)
            return -L_EINVAL;
        at = t.hi;
    }
    if (any_flag(start, start + size, V_SEALED))
        return -L_EPERM;
    uint64_t hp = host_page();
    uint64_t foff = pgoff * L_PAGE;
    if ((start | size | foff) & (hp - 1))
        return -L_EINVAL;
    uint32_t perm = rl_vm_query(&lx.vm, start).perm;
    int file = s.file;
    if (rl_vm_map_fd(&lx.vm, start, size, g_files[file].host, foff) != 0)
        return -L_ENOMEM;
    rl_vm_set(&lx.vm, start, size, perm, 1, RL_VM_KEEP);
    vop op = { .lo = start, .set_file = true, .file = file, .off = foff };
    vapply(start, start + size, &op);
    if (any_flag(start, start + size, V_LOCKED))
        host_lock(start, start + size, true);
    return 0;
}

enum {
    MB_QUERY = 0,
    MB_GLOBAL = 1,
    MB_GLOBAL_EXPEDITED = 2,
    MB_REGISTER_GLOBAL_EXPEDITED = 4,
    MB_PRIVATE_EXPEDITED = 8,
    MB_REGISTER_PRIVATE_EXPEDITED = 16,
    MB_PRIVATE_EXPEDITED_SYNC_CORE = 32,
    MB_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE = 64,
    MB_PRIVATE_EXPEDITED_RSEQ = 128,
    MB_REGISTER_PRIVATE_EXPEDITED_RSEQ = 256,
    MB_GET_REGISTRATIONS = 512,
    MB_FLAG_CPU = 1,
};

/** @brief The REGISTER_ commands this process made (membarrier's GET_REGISTRATIONS answer). */
static int g_mb_reg;

/** @brief The commands the guest's kernel has: no RSEQ ones (rseq is ENOSYS), and MEMBARRIER_CMD_GLOBAL only where the host can serve it, as on a nohz_full kernel. */
static int mb_cmds(void)
{
    int m = MB_GLOBAL_EXPEDITED | MB_REGISTER_GLOBAL_EXPEDITED | MB_PRIVATE_EXPEDITED | MB_REGISTER_PRIVATE_EXPEDITED |
            MB_PRIVATE_EXPEDITED_SYNC_CORE | MB_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE | MB_GET_REGISTRATIONS;
    if (hmx_has_system())
        m |= MB_GLOBAL;
    return m;
}

static int64_t barrier_threads(void)
{
    int live;
    lx_mutex_lock(&lx_big);
    live = lx.live;
    lx_mutex_unlock(&lx_big);
    if (live <= 1)
        return 0;
    int64_t r = hmx_barrier();
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return r < 0 ? 0 : 0;
}

static int64_t sys_membarrier(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int cmd = (int)a[0];
    uint32_t flags = (uint32_t)a[1];
    if (cmd == MB_PRIVATE_EXPEDITED_RSEQ) {
        if (flags && flags != MB_FLAG_CPU)
            return -L_EINVAL;
    } else if (flags) {
        return -L_EINVAL;
    }
    int reg = __atomic_load_n(&g_mb_reg, __ATOMIC_ACQUIRE);
    switch (cmd) {
    case MB_QUERY: return mb_cmds();
    case MB_GLOBAL:
        if (!hmx_has_system())
            return -L_EINVAL;
        barrier_threads();
        hmx_barrier_system();
        return 0;
    case MB_GLOBAL_EXPEDITED:
        if (reg & MB_REGISTER_GLOBAL_EXPEDITED)
            barrier_threads();
        if (hmx_has_global())
            hmx_barrier_global(false);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return 0;
    case MB_REGISTER_GLOBAL_EXPEDITED:
        if (hmx_has_global())
            hmx_barrier_global(true);
        __atomic_fetch_or(&g_mb_reg, MB_REGISTER_GLOBAL_EXPEDITED, __ATOMIC_ACQ_REL);
        return 0;
    case MB_PRIVATE_EXPEDITED:
        if (!(reg & MB_REGISTER_PRIVATE_EXPEDITED))
            return -L_EPERM;
        return barrier_threads();
    case MB_REGISTER_PRIVATE_EXPEDITED:
        __atomic_fetch_or(&g_mb_reg, MB_REGISTER_PRIVATE_EXPEDITED, __ATOMIC_ACQ_REL);
        return 0;
    case MB_PRIVATE_EXPEDITED_SYNC_CORE:
        if (!(reg & MB_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE))
            return -L_EPERM;
        return barrier_threads();
    case MB_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE:
        __atomic_fetch_or(&g_mb_reg, MB_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE, __ATOMIC_ACQ_REL);
        return 0;
    case MB_PRIVATE_EXPEDITED_RSEQ:
    case MB_REGISTER_PRIVATE_EXPEDITED_RSEQ: return -L_EINVAL;
    case MB_GET_REGISTRATIONS: return reg;
    default: return -L_EINVAL;
    }
}

/** @brief The protection keys allocated (bit n for key n); an x86 CPU without OSPKE starts with none, arm64 with key 0. */
static uint32_t g_pkeys;
static bool g_pkeys_init;

static bool arch_x86(void) { return lx_arch_name[0] != 'a'; }

static uint32_t *pkeys(void)
{
    if (!g_pkeys_init) {
        g_pkeys = arch_x86() ? 0 : 1;
        g_pkeys_init = true;
    }
    return &g_pkeys;
}

/** @brief mm_pkey_is_allocated of a CPU without protection keys: x86 has one key, which is also its execute-only key (0), so none; arm64 has eight. */
static bool pkey_allocated(int64_t pkey)
{
    if (pkey < 0)
        return false;
    if (arch_x86())
        return false;
    return pkey < 8 && (*pkeys() >> pkey & 1);
}

static int64_t sys_pkey_alloc(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if (a[0])
        return -L_EINVAL;
    if (a[1] & ~3ull)
        return -L_EINVAL;
    return arch_x86() ? -L_EINVAL : -L_ENOSPC;
}

static int64_t sys_pkey_free(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t pkey = (int32_t)a[0];
    if (!pkey_allocated(pkey))
        return -L_EINVAL;
    *pkeys() &= ~(1u << pkey);
    return 0;
}

static int64_t sys_pkey_mprotect(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    uint64_t start = a[0], len = a[1];
    uint32_t prot = (uint32_t)a[2];
    int64_t pkey = (int32_t)a[3];
    const uint32_t grows = 0x01000000u | 0x02000000u;
    if ((prot & grows) == grows)
        return -L_EINVAL;
    if (start & (L_PAGE - 1))
        return -L_EINVAL;
    if (!len)
        return 0;
    uint64_t end = lx_guest_ulong(start + lx_page_up(len));
    if (end <= start)
        return -L_ENOMEM;
    if ((prot & ~grows) & ~(uint32_t)(L_PROT_READ | L_PROT_WRITE | L_PROT_EXEC | L_PROT_BTI))
        return -L_EINVAL;
    if (pkey != -1 && !pkey_allocated(pkey))
        return -L_EINVAL;
    uint64_t b[6] = { start, len, prot & ~grows, 0, 0, 0 };
    return lx_sys_mprotect(c, mem, b);
}

static int64_t sys_map_shadow_stack(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_ENOTSUP;
}

/** @brief PIDFD_SELF_THREAD and PIDFD_SELF_THREAD_GROUP. */
static bool pidfd_self(int32_t fd) { return fd == -10000 || fd == -10001; }

/**
 * @brief pidfd_get_task and mm_access for process_madvise and
 * process_mrelease: 0 when pidfd names this process (PIDFD_SELF, a pidfd of
 * it or of one of its threads), its host pid when it names another live
 * process of the same user, -EBADF for a descriptor that is not a pidfd,
 * -ESRCH for a process that has ended, -EACCES (only when access) for one of
 * another user.
 */
static int64_t pidfd_task(int32_t fd, bool access)
{
    if (pidfd_self(fd))
        return 0;
    int32_t pid = lx_pidfd_pid(fd);
    if (pid < 0)
        return -L_EBADF;
    if (lx_pidfd_is_thread(fd)) {
        bool own = false;
        lx_mutex_lock(&lx_big);
        for (lx_thread *t = lx.threads; t && !own; t = t->next)
            own = t->tid == pid;
        lx_mutex_unlock(&lx_big);
        if (own)
            return 0;
    }
    if (pid == lx.pid)
        return 0;
    int64_t r = hmx_proc_peer(pid);
    if (r == -L_EACCES && !access)
        return pid;
    return r < 0 ? r : pid;
}

/** @brief The advice process_madvise takes for another process (process_madvise_remote_valid). */
static bool remote_valid(int b) { return b == 20 || b == 21 || b == 3 || b == 25; }

bool lx_madvise_valid(int b)
{
    switch (b) {
    case 0: case 1: case 2: case 3: case 4: case 8: case 9: case 10: case 11: case 12: case 13: case 14: case 15: case 16: case 17:
    case 18: case 19: case 20: case 21: case 22: case 23: case 24: case 25: case 100: case 101: case 102: case 103: return true;
    default: return false;
    }
}

static int64_t sys_process_madvise(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    int32_t pidfd = (int32_t)a[0];
    uint64_t vec = a[1], vlen = a[2];
    int behavior = (int)a[3];
    if ((uint32_t)a[4])
        return -L_EINVAL;
    if (vlen > 1024)
        return -L_EINVAL;
    uint64_t (*iov)[2] = calloc(vlen ? vlen : 1, sizeof *iov);
    if (!iov)
        return -L_ENOMEM;
    uint64_t total = 0;
    for (uint64_t i = 0; i < vlen; i++) {
        if (!lx_get_iov(vec, i, iov[i])) {
            free(iov);
            return -L_EFAULT;
        }
        if ((int64_t)iov[i][1] < 0) {
            free(iov);
            return -L_EINVAL;
        }
        if (iov[i][1] > 0x7ffff000ull - total)
            iov[i][1] = 0x7ffff000ull - total;
        total += iov[i][1];
        if (iov[i][1] && (iov[i][0] + iov[i][1] < iov[i][0] || iov[i][0] + iov[i][1] > lx.vm.size)) {
            free(iov);
            return -L_EFAULT;
        }
    }
    int64_t r = pidfd_task(pidfd, true);
    if (r > 0)
        r = remote_valid(behavior) ? -L_EPERM : -L_EINVAL;
    if (r < 0) {
        free(iov);
        return r;
    }
    uint64_t done = 0;
    r = 0;
    for (uint64_t i = 0; i < vlen; i++) {
        uint64_t start = iov[i][0], len = iov[i][1];
        if (!lx_madvise_valid(behavior) || (start & (L_PAGE - 1))) {
            r = -L_EINVAL;
            break;
        }
        if (lx_page_up(len)) {
            uint64_t b[6] = { start, len, (uint64_t)behavior, 0, 0, 0 };
            lx_mutex_lock(&lx_big);
            r = lx_sys_madvise(c, mem, b);
            lx_mutex_unlock(&lx_big);
            if (r < 0)
                break;
        }
        done += len;
    }
    free(iov);
    return done ? (int64_t)done : r;
}

static int64_t sys_process_mrelease(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    if ((uint32_t)a[1])
        return -L_EINVAL;
    int64_t r = pidfd_task((int32_t)a[0], false);
    return r < 0 ? r : -L_EINVAL;
}

/** @brief The calling thread's policy (set_mempolicy), keyed by its lx_thread. */
typedef struct tpol {
    const lx_thread *t;
    mpol pol;
} tpol;

static tpol *g_tpol;
static size_t g_ntpol;

static mpol *thread_pol(const lx_thread *t, bool make)
{
    for (size_t i = 0; i < g_ntpol; i++)
        if (g_tpol[i].t == t)
            return &g_tpol[i].pol;
    if (!make)
        return NULL;
    tpol *g = realloc(g_tpol, (g_ntpol + 1) * sizeof *g);
    if (!g)
        return NULL;
    g_tpol = g;
    memset(&g_tpol[g_ntpol], 0, sizeof g_tpol[g_ntpol]);
    g_tpol[g_ntpol].t = t;
    return &g_tpol[g_ntpol++].pol;
}

static unsigned guest_long_bits(void) { return lx_arch_word * 8; }

/** @brief get_nodes: reads the node mask of maxnode - 1 bits at nmask (guest longs). */
static int64_t get_nodes(uint64_t nmask, uint64_t maxnode, uint64_t *nodes)
{
    memset(nodes, 0, NODE_WORDS * 8);
    maxnode--;
    if (maxnode == 0 || !nmask)
        return 0;
    if (maxnode > L_PAGE * 8)
        return -L_EINVAL;
    unsigned bpl = guest_long_bits();
    while (maxnode > MAX_NUMNODES) {
        uint64_t bits = maxnode < bpl ? maxnode : bpl;
        uint64_t idx = (maxnode - 1) / bpl;
        uint64_t t = 0;
        if (!lx_get_bitmap(nmask + idx * (bpl / 8), &t, bpl / 8))
            return -L_EFAULT;
        uint64_t keep = (maxnode - 1) % bpl + 1;
        if (keep < 64)
            t &= (1ull << keep) - 1;
        if (maxnode - bits >= MAX_NUMNODES)
            maxnode -= bits;
        else
            maxnode = MAX_NUMNODES;
        if (t)
            return -L_EINVAL;
    }
    uint64_t bytes = (maxnode + bpl - 1) / bpl * (bpl / 8);
    if (!lx_get_bitmap(nmask, nodes, bytes))
        return -L_EFAULT;
    for (uint64_t bit = maxnode; bit < MAX_NUMNODES; bit++)
        nodes[bit / 64] &= ~(1ull << (bit % 64));
    return 0;
}

static int64_t sanitize(int64_t *mode, uint16_t *flags)
{
    uint64_t m = (uint64_t)*mode;
    *flags = (uint16_t)(m & MPOL_MODE_FLAGS);
    m &= ~(uint64_t)MPOL_MODE_FLAGS;
    *mode = (int64_t)m;
    if ((uint32_t)m >= MPOL_MAX || m >> 32)
        return -L_EINVAL;
    if ((*flags & MPOL_F_STATIC_NODES) && (*flags & MPOL_F_RELATIVE_NODES))
        return -L_EINVAL;
    if (*flags & MPOL_F_NUMA_BALANCING) {
        if (*mode != MPOL_BIND && *mode != MPOL_PREFERRED_MANY)
            return -L_EINVAL;
    }
    return 0;
}

/** @brief mpol_new and mpol_set_nodemask with node 0 the only node: the policy, or -EINVAL. */
static int64_t make_pol(int64_t mode, uint16_t flags, const uint64_t *nodes, mpol *out)
{
    memset(out, 0, sizeof *out);
    out->home = NO_NODE;
    bool empty = nodes_empty(nodes);
    if (mode == MPOL_DEFAULT)
        return empty ? 0 : -L_EINVAL;
    if (mode == MPOL_PREFERRED) {
        if (empty) {
            if (flags & (MPOL_F_STATIC_NODES | MPOL_F_RELATIVE_NODES))
                return -L_EINVAL;
            mode = MPOL_LOCAL;
        }
    } else if (mode == MPOL_LOCAL) {
        if (!empty || (flags & (MPOL_F_STATIC_NODES | MPOL_F_RELATIVE_NODES)))
            return -L_EINVAL;
    } else if (empty) {
        return -L_EINVAL;
    }
    out->mode = (uint16_t)mode;
    out->flags = flags;
    if (mode == MPOL_LOCAL)
        return 0;
    bool eff = (flags & MPOL_F_RELATIVE_NODES) ? true : (nodes[0] & 1) != 0;
    if (!eff)
        return -L_EINVAL;
    if (flags & MPOL_MODE_FLAGS)
        memcpy(out->nodes, nodes, sizeof out->nodes);
    else
        out->nodes[0] = 1;
    return 0;
}

static int64_t sys_set_mempolicy(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int64_t mode = (int32_t)a[0];
    uint16_t flags;
    int64_t r = sanitize(&mode, &flags);
    if (r < 0)
        return r;
    uint64_t nodes[NODE_WORDS];
    if ((r = get_nodes(a[1], a[2], nodes)) < 0)
        return r;
    mpol p;
    if ((r = make_pol(mode, flags, nodes, &p)) < 0)
        return r;
    lx_mutex_lock(&lx_big);
    mpol *t = thread_pol(lx_cur(), true);
    if (t)
        *t = p;
    lx_mutex_unlock(&lx_big);
    return t ? 0 : -L_ENOMEM;
}

static int64_t sys_mbind(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t start = a[0], len = a[1];
    int64_t mode = (int64_t)a[2];
    uint32_t flags = (uint32_t)a[5];
    uint16_t mflags;
    int64_t r = sanitize(&mode, &mflags);
    if (r < 0)
        return r;
    uint64_t nodes[NODE_WORDS];
    if ((r = get_nodes(a[3], a[4], nodes)) < 0)
        return r;
    if (flags & ~(uint32_t)MPOL_MF_VALID)
        return -L_EINVAL;
    if (flags & MPOL_MF_MOVE_ALL)
        return -L_EPERM;
    if (start & (L_PAGE - 1))
        return -L_EINVAL;
    len = lx_guest_ulong(lx_page_up(len));
    uint64_t end = lx_guest_ulong(start + len);
    if (end < start)
        return -L_EINVAL;
    if (end == start)
        return 0;
    mpol p;
    if ((r = make_pol(mode, mflags, nodes, &p)) < 0)
        return r;
    lx_mutex_lock(&lx_big);
    if (!all_mapped(start, end)) {
        uint64_t lo, hi;
        bool any = next_mapped(start, &lo, &hi, NULL) && lo < end;
        lx_mutex_unlock(&lx_big);
        (void)any;
        return -L_EFAULT;
    }
    vop op = { .set = mode == MPOL_DEFAULT ? 0 : V_POLICY, .clear = V_POLICY, .set_pol = true, .pol = p };
    r = vapply(start, end, &op);
    lx_mutex_unlock(&lx_big);
    return r;
}

static int64_t sys_set_mempolicy_home_node(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t start = a[0], len = a[1], home = a[2];
    if (start & (L_PAGE - 1))
        return -L_EINVAL;
    if (a[3])
        return -L_EINVAL;
    if (home >= MAX_NUMNODES || home != 0)
        return -L_EINVAL;
    len = lx_guest_ulong(lx_page_up(len));
    uint64_t end = lx_guest_ulong(start + len);
    if (end < start)
        return -L_EINVAL;
    if (end == start)
        return 0;
    lx_mutex_lock(&lx_big);
    int64_t r = -L_ENOENT;
    uint64_t at = start, lo, hi;
    while (at < end && next_mapped(at, &lo, &hi, NULL) && lo < end) {
        if (hi > end)
            hi = end;
        for (uint64_t p = lo; p < hi;) {
            uint64_t e = run_end(p, hi, V_POLICY);
            vseg s = seg_at(p);
            if (!(s.flags & V_POLICY)) {
                p = e;
                continue;
            }
            if (s.pol.mode != MPOL_BIND && s.pol.mode != MPOL_PREFERRED_MANY) {
                lx_mutex_unlock(&lx_big);
                return -L_ENOTSUP;
            }
            for (uint64_t q = p; q < e;) {
                vseg t = seg_at(q);
                uint64_t te = t.hi < e ? t.hi : e;
                mpol np = t.pol;
                np.home = (uint16_t)home;
                vop op = { .set = V_POLICY, .set_pol = true, .pol = np };
                if ((r = vapply(q, te, &op)) < 0) {
                    lx_mutex_unlock(&lx_big);
                    return r;
                }
                q = te;
            }
            r = 0;
            p = e;
        }
        at = hi;
    }
    lx_mutex_unlock(&lx_big);
    return r;
}

/** @brief Writes the node mask for get_mempolicy (copy_nodes_to_user with nr_node_ids 1). */
static int64_t put_nodes(uint64_t mask, uint64_t maxnode, const uint64_t *nodes)
{
    unsigned bpl = guest_long_bits();
    uint64_t copy = ((maxnode - 1 + 63) & ~63ull) / 8;
    uint64_t nbytes = bpl / 8;
    if (copy > nbytes) {
        if (copy > L_PAGE)
            return -L_EINVAL;
        static const uint8_t z[L_PAGE];
        if (!lx_put(mask + nbytes, z, copy - nbytes))
            return -L_EFAULT;
        copy = nbytes;
        maxnode = 1;
    }
    if (bpl == 32) {
        uint64_t bytes = (maxnode + 31) / 32 * 4;
        return bytes == 0 || lx_put_bitmap(mask, nodes, bytes) ? 0 : -L_EFAULT;
    }
    return copy == 0 || lx_put_bitmap(mask, nodes, copy) ? 0 : -L_EFAULT;
}

static int64_t sys_get_mempolicy(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t policy = a[0], nmask = a[1], maxnode = a[2], addr = a[3], flags = a[4];
    if (nmask && maxnode < 1)
        return -L_EINVAL;
    if (flags & ~(uint64_t)(MPOL_F_NODE | MPOL_F_ADDR | MPOL_F_MEMS_ALLOWED))
        return -L_EINVAL;
    int32_t pval = 0;
    uint64_t nodes[NODE_WORDS] = { 0 };
    if (flags & MPOL_F_MEMS_ALLOWED) {
        if (flags & (MPOL_F_NODE | MPOL_F_ADDR))
            return -L_EINVAL;
        nodes[0] = 1;
    } else {
        mpol p = { .home = NO_NODE };
        lx_mutex_lock(&lx_big);
        if (flags & MPOL_F_ADDR) {
            if (!rl_vm_contains(&lx.vm, addr, 1) || rl_vm_query(&lx.vm, addr).tag == 0) {
                lx_mutex_unlock(&lx_big);
                return -L_EFAULT;
            }
            vseg s = seg_at(addr & ~(L_PAGE - 1));
            if (s.flags & V_POLICY)
                p = s.pol;
            else {
                mpol *t = thread_pol(lx_cur(), false);
                if (t)
                    p = *t;
            }
        } else if (addr) {
            lx_mutex_unlock(&lx_big);
            return -L_EINVAL;
        } else {
            mpol *t = thread_pol(lx_cur(), false);
            if (t)
                p = *t;
        }
        lx_mutex_unlock(&lx_big);
        if (flags & MPOL_F_NODE) {
            if (flags & MPOL_F_ADDR) {
                rl_vm_block b = rl_vm_query(&lx.vm, addr);
                if (!(b.perm & RL_VM_R))
                    return -L_EFAULT;
                pval = 0;
            } else if (p.mode == MPOL_INTERLEAVE || p.mode == MPOL_WEIGHTED_INTERLEAVE) {
                pval = 0;
            } else {
                return -L_EINVAL;
            }
        } else {
            pval = (int32_t)(p.mode | (p.flags & MPOL_MODE_FLAGS));
        }
        if (p.mode != MPOL_DEFAULT && p.mode != MPOL_LOCAL)
            memcpy(nodes, p.nodes, sizeof nodes);
    }
    if (policy && !lx_put_as(policy, &pval, "w"))
        return -L_EFAULT;
    if (nmask)
        return put_nodes(nmask, maxnode, nodes);
    return 0;
}

static int64_t sys_migrate_pages(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t pid = (int32_t)a[0];
    uint64_t oldn[NODE_WORDS], newn[NODE_WORDS];
    int64_t r = get_nodes(a[2], a[1], oldn);
    if (r < 0)
        return r;
    if ((r = get_nodes(a[3], a[1], newn)) < 0)
        return r;
    if (pid && pid != lx.pid) {
        if (pid < 0 || hio_kill(pid, 0) == -L_ESRCH)
            return -L_ESRCH;
    }
    newn[0] &= ~1ull;
    if (!nodes_empty(newn))
        return -L_EPERM;
    return 0;
}

static int64_t sys_move_pages(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int32_t pid = (int32_t)a[0];
    uint64_t nr = a[1], pages = a[2], nodes = a[3], status = a[4];
    int32_t flags = (int32_t)a[5];
    if (flags & ~(MPOL_MF_MOVE | MPOL_MF_MOVE_ALL))
        return -L_EINVAL;
    if (flags & MPOL_MF_MOVE_ALL)
        return -L_EPERM;
    if (pid && pid != lx.pid) {
        if (pid < 0 || hio_kill(pid, 0) == -L_ESRCH)
            return -L_ESRCH;
        return -L_EPERM;
    }
    unsigned w = lx_arch_word;
    for (uint64_t i = 0; i < nr; i++) {
        uint64_t p;
        if (w == 4) {
            uint32_t p32;
            if (!lx_get_as(&p32, pages + i * w, "w"))
                return -L_EFAULT;
            p = p32;
        } else if (!lx_get_as(&p, pages + i * w, "q")) {
            return -L_EFAULT;
        }
        int32_t node = 0;
        if (nodes) {
            if (!lx_get_as(&node, nodes + i * 4, "w"))
                return -L_EFAULT;
            if (node < 0 || (uint32_t)node >= MAX_NUMNODES || node != 0)
                return -L_ENODEV;
        }
        int32_t st;
        lx_mutex_lock(&lx_big);
        bool mapped = rl_vm_contains(&lx.vm, p, 1) && rl_vm_query(&lx.vm, p).tag != 0;
        uint32_t perm = mapped ? rl_vm_query(&lx.vm, p).perm : 0;
        lx_mutex_unlock(&lx_big);
        if (!mapped) {
            st = -L_EFAULT;
        } else {
            uint64_t hp = host_page();
            uint8_t res = 0;
            hmx_resident(rl_mem_base() + (p & ~(hp - 1)), (size_t)hp, &res);
            st = (res & 1) && (perm & RL_VM_R) ? 0 : -L_ENOENT;
        }
        if (!lx_put_as(status + i * 4, &st, "w"))
            return -L_EFAULT;
    }
    return 0;
}

static int64_t file_kind(int fd, int *host, uint32_t *mode, bool *virt)
{
    lx_fd *f = lx_io_fd(fd);
    if (!f || (f->host < 0 && !f->virt && !f->vdir))
        return -L_EBADF;
    *host = f->host;
    *virt = f->virt != NULL;
    if (f->vdir) {
        *mode = 0040000;
        return 0;
    }
    if (f->virt) {
        *mode = 0100000;
        return 0;
    }
    l_stat st;
    int64_t r = hio_fstat(f->host, &st);
    if (r < 0)
        return r;
    *mode = st.st_mode;
    return 0;
}

static bool mode_is(uint32_t mode, uint32_t type) { return (mode & 0170000) == type; }

static int64_t do_fadvise(int fd, int64_t off, int64_t len, int advice)
{
    int host;
    uint32_t mode;
    bool virt;
    int64_t r = file_kind(fd, &host, &mode, &virt);
    if (r < 0)
        return r;
    if (mode_is(mode, 0010000))
        return -L_ESPIPE;
    if (len < 0)
        return -L_EINVAL;
    if (advice < 0 || advice > 5)
        return -L_EINVAL;
    if (!virt && host >= 0 && mode_is(mode, 0100000))
        hmx_fadvise(host, off, len, advice);
    return 0;
}

static int64_t sys_fadvise64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return do_fadvise((int)a[0], (int64_t)a[1], (int64_t)a[2], (int)a[3]);
}

static int64_t sys_readahead(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int host;
    uint32_t mode;
    bool virt;
    int64_t r = file_kind((int)a[0], &host, &mode, &virt);
    if (r < 0)
        return r;
    if (!virt && host >= 0) {
        int64_t fl = hio_get_status_flags(host);
        if (fl >= 0 && (fl & L_O_ACCMODE) == L_O_WRONLY)
            return -L_EBADF;
    }
    if (!mode_is(mode, 0100000) && !mode_is(mode, 0060000))
        return -L_EINVAL;
    return do_fadvise((int)a[0], (int64_t)a[1], (int64_t)a[2], 3);
}

static int64_t sys_cachestat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    int host;
    uint32_t mode;
    bool virt;
    int64_t r = file_kind((int)a[0], &host, &mode, &virt);
    if (r < 0)
        return r;
    uint64_t range[2];
    if (!lx_get_as(range, a[1], "2q"))
        return -L_EFAULT;
    if (!virt && host >= 0) {
        int64_t fl = hio_get_status_flags(host);
        bool writable = fl >= 0 && (fl & L_O_ACCMODE) != L_O_RDONLY;
        l_stat st;
        if (!writable && hio_fstat(host, &st) == 0 && st.st_uid != hio_uid() && hio_uid() != 0)
            return -L_EPERM;
    }
    if ((uint32_t)a[3])
        return -L_EINVAL;
    uint64_t cs[5] = { 0 };
    if (virt) {
        const rl_linux_module *m = lx_virt_fd((int)a[0]);
        uint64_t pages = m ? (m->file_size + L_PAGE - 1) / L_PAGE : 0;
        uint64_t first = range[0] / L_PAGE;
        uint64_t last = range[1] == 0 ? UINT64_MAX : (range[0] + range[1] - 1) / L_PAGE;
        if (first < pages)
            cs[0] = (last < pages ? last + 1 : pages) - first;
    } else if (host >= 0 && (mode_is(mode, 0100000) || mode_is(mode, 0060000))) {
        if ((r = hmx_cachestat(host, range[0], range[1], L_PAGE, cs)) < 0)
            return r;
    }
    return lx_put_as(a[2], cs, "5q") ? 0 : -L_EFAULT;
}

/** @brief The guest's mappings of [lo, hi): whether [lo, hi) holds anonymous private memory only (no file, not shared). */
static bool anon_private(uint64_t lo, uint64_t hi) { return !any_flag(lo, hi, V_FILE | V_SHARED); }

uint64_t lx_vma_unsealed_prefix(uint64_t addr, uint64_t size)
{
    for (size_t i = 0; i < g_nseg; i++) {
        const vseg *s = &g_seg[i];
        if (s->lo >= addr + size)
            break;
        if (s->hi > addr && (s->flags & V_SEALED))
            return s->lo > addr ? s->lo - addr : 0;
    }
    return size;
}

int64_t lx_vma_check_sealed(uint64_t addr, uint64_t size) { return lx_vma_unsealed_prefix(addr, size) < size ? -L_EPERM : 0; }

/** @brief The range's locks, policies and flags end, without telling the IPC attaches (a move keeps them). */
static void vma_clear(uint64_t addr, uint64_t size)
{
    vop op = { .clear = ~0u, .set_file = true, .file = -1, .set_gperm = true, .set_pol = true };
    vapply(addr, addr + size, &op);
}

void lx_vma_unmapped(uint64_t addr, uint64_t size)
{
    lx_ipc_vma_unmapped(addr, size);
    vma_clear(addr, size);
}

void lx_vma_mapped(uint64_t addr, uint64_t size, uint32_t kind)
{
    lx_ipc_vma_unmapped(addr, size);
    uint32_t set = g_future;
    if (kind & LX_MAP_FILE)
        set |= V_FILE;
    if (kind & LX_MAP_SHARED)
        set |= V_SHARED;
    if (kind & LX_MAP_DONTFORK)
        set |= V_DONTFORK;
    if (kind & LX_MAP_AIO_RING)
        set |= V_AIO_RING;
    vop op = { .set = set, .clear = ~0u, .set_file = true, .file = -1, .set_gperm = true, .set_pol = true };
    vapply(addr, addr + size, &op);
}

bool lx_vma_aio_ring(uint64_t addr, uint64_t size)
{
    return (seg_at(addr).flags & V_AIO_RING) && run_end(addr, addr + size, V_AIO_RING) == addr + size;
}

void lx_vma_extend(uint64_t addr, uint64_t size, uint64_t from, bool keep_lock)
{
    vseg s = seg_at(from);
    uint32_t set = s.flags & ~(uint32_t)V_GUARD;
    if (!keep_lock)
        set &= ~(uint32_t)(V_LOCKED | V_ONFAULT);
    uint64_t offset = s.off + ((keep_lock ? addr : from) - s.lo);
    vop op = { .lo = addr, .set = set, .clear = ~0u, .set_file = true, .file = s.file, .off = offset,
               .set_gperm = true, .set_pol = true, .pol = s.pol };
    vapply(addr, addr + size, &op);
}

void lx_vma_locked_refresh(uint64_t addr, uint64_t size)
{
    uint64_t end = addr + size;
    for (uint64_t at = addr; at < end;) {
        uint64_t e = run_end(at, end, V_LOCKED);
        if (seg_at(at).flags & V_LOCKED)
            host_lock(at, e, true);
        at = e;
    }
}

int64_t lx_vma_duplicate(uint64_t old, uint64_t at, uint64_t size, bool maymove)
{
    vseg s = seg_at(old);
    if (!(s.flags & V_SHARED))
        return -L_EINVAL;
    if (!maymove)
        return -L_ENOMEM;
    if (s.file < 0)
        return -L_ENODEV;
    if ((s.flags & V_LOCKED) && locked_pages() + size / L_PAGE > lock_limit_pages())
        return -L_EAGAIN;
    if (at) {
        const uint64_t args[6] = {at, size};
        int64_t rc = lx_sys_munmap(NULL, NULL, args);
        if (rc < 0)
            return rc;
        if (!lx_mapped(old, L_PAGE))
            return -L_EFAULT;
        s = seg_at(old);
    } else {
        at = lx_find_free(size);
        if (!at)
            return -L_ENOMEM;
    }
    uint64_t off = s.off + (old - s.lo);
    if ((at | size | off) & (host_page() - 1))
        return -L_ENODEV;
    uint32_t perm = (s.flags & V_GUARD) ? s.gperm : rl_vm_query(&lx.vm, old).perm;
    if (rl_vm_map_fd(&lx.vm, at, size, g_files[s.file].host, off) != 0)
        return -L_ENOMEM;
    int64_t rc = -L_ENOMEM;
    if (rl_vm_set(&lx.vm, at, size, perm, 1, RL_VM_KEEP) == 0) {
        vop op = { .lo = at, .set = s.flags & ~(uint32_t)V_GUARD, .clear = ~0u, .set_file = true, .file = s.file,
                   .off = off, .set_gperm = true, .set_pol = true, .pol = s.pol };
        rc = vapply(at, at + size, &op);
    }
    if (rc < 0) {
        rl_vm_set(&lx.vm, at, size, RL_VM_NONE, 0, RL_VM_DISCARD);
        return rc;
    }
    lx_code_protect(at, size, prot_of(perm));
    lx_arch_copy_guarded(at, old, L_PAGE);
    lx_vma_locked_refresh(at, size);
    return (int64_t)at;
}

void lx_vma_moved(uint64_t old, uint64_t at, uint64_t size)
{
    vseg *parts = NULL;
    size_t n = 0;
    for (size_t i = 0; i < g_nseg; i++) {
        const vseg *s = &g_seg[i];
        if (s->hi <= old || s->lo >= old + size)
            continue;
        vseg *g = realloc(parts, (n + 1) * sizeof *g);
        if (!g)
            break;
        parts = g;
        parts[n++] = slice(*s, s->lo > old ? s->lo : old, s->hi < old + size ? s->hi : old + size);
    }
    lx_ipc_vma_unmapped(at, size);
    vma_clear(at, size);
    for (size_t i = 0; i < n; i++) {
        vseg p = parts[i];
        uint64_t lo = p.lo - old + at, hi = p.hi - old + at;
        vop op = { .lo = lo, .set = p.flags, .clear = ~0u, .set_file = true, .file = p.file, .off = p.off, .set_gperm = true, .gperm = p.gperm, .set_pol = true, .pol = p.pol };
        vapply(lo, hi, &op);
        if (p.flags & V_LOCKED)
            host_lock(lo, hi, true);
    }
    free(parts);
    vma_clear(old, size);
    lx_ipc_vma_moved(old, at, size);
}

int lx_futex_key_at(uint64_t addr, lx_futex_key *key)
{
    if (!lx_ok(addr, 4, RL_VM_R))
        return -L_EFAULT;
    vseg s = seg_at(addr);
    if (!(s.flags & V_SHARED)) {
        *key = (lx_futex_key){.pid = lx.pid, .offset = addr};
        return 0;
    }
    l_stat st;
    if (s.file < 0 || hio_fstat(g_files[s.file].host, &st) < 0)
        return -L_ENOSYS;
    *key = (lx_futex_key){.dev = st.st_dev, .ino = st.st_ino, .offset = s.off + (addr - s.lo)};
    return 0;
}

bool lx_vma_mount_busy(uint64_t id, bool writers_only)
{
    for (size_t i = 0; i < g_nseg; i++) {
        const vseg *s = &g_seg[i];
        if (s->file < 0 || g_files[s->file].mount_id != id)
            continue;
        if (!writers_only)
            return true;
        if (s->flags & V_SHARED) {
            int64_t flags = hio_get_status_flags(g_files[s->file].host);
            if (flags < 0 || (flags & L_O_ACCMODE) != L_O_RDONLY)
                return true;
        }
    }
    return false;
}

static int64_t pin_file(uint64_t addr, uint64_t size, int host, uint64_t off, uint64_t mount_id, bool replace)
{
    int64_t d = hio_dup(host, 3);
    if (d < 0)
        return d;
    size_t i = 0;
    while (i < g_nfiles && g_files[i].host >= 0)
        i++;
    if (i == g_nfiles) {
        vfile *g = realloc(g_files, (g_nfiles + 1) * sizeof *g);
        if (!g) {
            hio_close((int)d);
            return -L_ENOMEM;
        }
        g_files = g;
        g_nfiles++;
    }
    g_files[i].host = (int)d;
    g_files[i].mount_id = mount_id;
    g_files[i].refs = 0;
    vop op = { .lo = addr, .set_file = true, .file = (int)i, .off = off };
    if (replace) {
        op.set = g_future | V_FILE | V_SHARED;
        op.clear = ~0u;
        op.set_gperm = true;
        op.set_pol = true;
    }
    int64_t rc = vapply(addr, addr + size, &op);
    if (g_files[i].refs == 0 && g_files[i].host >= 0) {
        hio_close(g_files[i].host);
        g_files[i].host = -1;
    }
    return rc;
}

int64_t lx_vma_file(uint64_t addr, uint64_t size, int host, uint64_t off, uint64_t mount_id)
{
    return pin_file(addr, size, host, off, mount_id, false);
}

int64_t lx_vma_shm(uint64_t addr, uint64_t size, int host)
{
    return pin_file(addr, size, host, 0, 0, true);
}

uint64_t lx_vma_advice_end(uint64_t addr, uint64_t end, int advice)
{
    switch (advice) {
    case 4: case 8: case 9: case 10: case 18: case 24: case 102:
        return run_end(addr, end, V_SEALED | V_FILE | V_SHARED | V_LOCKED);
    default: return end;
    }
}

/** @brief Discards private changes and reloads an eager file mapping from its pinned backing. */
static int64_t refill_private(const vseg *seg, uint64_t at, uint64_t size, uint32_t perm)
{
    if (rl_vm_set(&lx.vm, at, size, RL_VM_NONE, 1, RL_VM_DISCARD) ||
        rl_vm_set(&lx.vm, at, size, RL_VM_R | RL_VM_W, 1, RL_VM_KEEP))
        return -L_ENOMEM;
    int64_t rc = lx_fill_from_file(g_files[seg->file].host, at, size, seg->off + (at - seg->lo));
    if (rl_vm_set(&lx.vm, at, size, perm, 1, RL_VM_KEEP))
        return -L_ENOMEM;
    return rc;
}

int64_t lx_vma_advise(uint64_t addr, uint64_t size, int advice, uint32_t perm)
{
    uint64_t end = addr + size;
    bool anon = anon_private(addr, end);
    bool locked = any_flag(addr, end, V_LOCKED);
    switch (advice) {
    case 4: case 8: case 9: case 10: case 18: case 24: case 102:
        if (!(perm & RL_VM_W) && anon && (seg_at(addr).flags & V_SEALED))
            return -L_EPERM;
        break;
    default: break;
    }
    vop op = { 0 };
    switch (advice) {
    case 4:
    case 24:
        if (advice == 4 && locked)
            return -L_EINVAL;
        for (uint64_t at = addr; at < end;) {
            vseg t = seg_at(at);
            uint64_t e = run_end(at, end, V_SHARED | V_GUARD);
            if (e > t.hi && t.file >= 0)
                e = t.hi;
            if (!(t.flags & V_SHARED)) {
                if ((t.flags & V_FILE) && t.file >= 0) {
                    int64_t rc = refill_private(&t, at, e - at, perm);
                    if (rc < 0)
                        return rc;
                } else {
                    lx_vma_zero(at, e - at, perm);
                }
            }
            at = e;
        }
        return 0;
    case 20:
    case 21:
        return locked ? -L_EINVAL : 0;
    case 8:
        if (locked || !anon)
            return -L_EINVAL;
        return 0;
    case 9: {
        if (locked)
            return -L_EINVAL;
        vseg s = seg_at(addr);
        if (!(s.flags & V_FILE))
            return -L_EINVAL;
        if (!(s.flags & V_SHARED) || s.file < 0)
            return -L_EACCES;
        int64_t fl = hio_get_status_flags(g_files[s.file].host);
        if (fl < 0 || (fl & L_O_ACCMODE) == L_O_RDONLY)
            return -L_EACCES;
        for (uint64_t at = addr; at < end;) {
            vseg t = seg_at(at);
            uint64_t e = t.hi < end ? t.hi : end;
            if (t.file >= 0) {
                int64_t r = hmx_punch(g_files[t.file].host, t.off + (at - t.lo), e - at);
                if (r < 0)
                    return r;
            }
            at = e;
        }
        return 0;
    }
    case 10: op.set = V_DONTFORK; break;
    case 11: op.clear = V_DONTFORK; break;
    case 16: op.set = V_DONTDUMP; break;
    case 17: op.clear = V_DONTDUMP; break;
    case 18:
        if (!anon)
            return -L_EINVAL;
        op.set = V_WIPE;
        break;
    case 19: op.clear = V_WIPE; break;
    case 22:
        return (perm & RL_VM_R) ? 0 : -L_EINVAL;
    case 23:
        return (perm & RL_VM_W) ? 0 : -L_EINVAL;
    case 102:
        if (locked)
            return -L_EINVAL;
        for (uint64_t at = addr; at < end;) {
            uint64_t e = run_end(at, end, V_GUARD);
            if (!(seg_at(at).flags & V_GUARD)) {
                vop g = { .set = V_GUARD, .set_gperm = true, .gperm = perm };
                int64_t r = vapply(at, e, &g);
                if (r < 0)
                    return r;
                lx_vma_zero(at, e - at, RL_VM_NONE);
                lx_code_protect(at, e - at, 0);
            }
            at = e;
        }
        return 0;
    case 103:
        for (uint64_t at = addr; at < end;) {
            uint64_t e = run_end(at, end, V_GUARD);
            vseg s = seg_at(at);
            if (s.flags & V_GUARD) {
                for (uint64_t q = at; q < e;) {
                    vseg t = seg_at(q);
                    uint64_t te = t.hi < e ? t.hi : e;
                    lx_vma_zero(q, te - q, t.gperm);
                    lx_code_protect(q, te - q, prot_of(t.gperm));
                    q = te;
                }
                vop g = { .clear = V_GUARD };
                int64_t r = vapply(at, e, &g);
                if (r < 0)
                    return r;
            }
            at = e;
        }
        return 0;
    default: return 0;
    }
    return vapply(addr, end, &op);
}

void lx_vma_protected(uint64_t addr, uint64_t size, uint32_t perm)
{
    uint64_t end = addr + size;
    for (uint64_t at = addr; at < end;) {
        uint64_t e = run_end(at, end, V_GUARD);
        if (seg_at(at).flags & V_GUARD) {
            vop g = { .set_gperm = true, .gperm = perm };
            vapply(at, e, &g);
            rl_vm_set(&lx.vm, at, e - at, RL_VM_NONE, 1, RL_VM_KEEP);
        }
        at = e;
    }
}

void lx_mem_fork_child(void)
{
    lx_ipc_fork_child();
    g_future = 0;
    __atomic_store_n(&g_mb_reg, 0, __ATOMIC_RELAXED);
    lx_mutex_lock(&lx_big);
    for (size_t i = 0; i < g_nseg;) {
        vseg s = g_seg[i];
        if (s.flags & V_DONTFORK) {
            rl_vm_set(&lx.vm, s.lo, s.hi - s.lo, RL_VM_NONE, 0, RL_VM_DISCARD);
            lx_code_unmapped(s.lo, s.hi - s.lo);
            lx_vma_unmapped(s.lo, s.hi - s.lo);
            i = 0;
            continue;
        }
        if (s.flags & V_WIPE) {
            for (uint64_t at = s.lo; at < s.hi;) {
                rl_vm_block b = rl_vm_query(&lx.vm, at);
                uint64_t e = b.addr + b.size < s.hi ? b.addr + b.size : s.hi;
                lx_vma_zero(at, e - at, b.perm);
                at = e;
            }
        }
        if (s.flags & (V_LOCKED | V_ONFAULT)) {
            vop op = { .clear = V_LOCKED | V_ONFAULT };
            vapply(s.lo, s.hi, &op);
            i = 0;
            continue;
        }
        i++;
    }
    lx_mutex_unlock(&lx_big);
}

void lx_mem_thread_clone(const lx_thread *parent, const lx_thread *child)
{
    lx_mutex_lock(&lx_big);
    mpol *p = thread_pol(parent, false);
    if (p) {
        mpol copy = *p;
        mpol *c = thread_pol(child, true);
        if (c)
            *c = copy;
    }
    lx_mutex_unlock(&lx_big);
}

void lx_mem_thread_end(const lx_thread *t)
{
    lx_mutex_lock(&lx_big);
    for (size_t i = 0; i < g_ntpol; i++)
        if (g_tpol[i].t == t) {
            g_tpol[i] = g_tpol[--g_ntpol];
            break;
        }
    lx_mutex_unlock(&lx_big);
}

static int64_t locked_call(lx_sys_fn *f, rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    lx_mutex_lock(&lx_big);
    int64_t r = f(c, mem, a);
    lx_mutex_unlock(&lx_big);
    return r;
}

#define LOCKED(name) \
    static int64_t name##_locked(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return locked_call(name, c, mem, a); }
LOCKED(sys_mlock)
LOCKED(sys_mlock2)
LOCKED(sys_munlock)
LOCKED(sys_mlockall)
LOCKED(sys_munlockall)
LOCKED(sys_msync)
LOCKED(sys_mincore)
LOCKED(sys_mseal)
LOCKED(sys_remap_file_pages)
LOCKED(sys_pkey_alloc)
LOCKED(sys_pkey_free)
LOCKED(sys_pkey_mprotect)
#undef LOCKED

lx_sys_fn *lx_mem_io_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_readahead: return sys_readahead;
    case NR_fadvise64: return sys_fadvise64;
    case NR_cachestat: return sys_cachestat;
    default: return NULL;
    }
    /// coverage:end
}

lx_sys_fn *lx_mem_call(uint32_t nr)
{
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_msync: return sys_msync_locked;
    case NR_mlock: return sys_mlock_locked;
    case NR_munlock: return sys_munlock_locked;
    case NR_mlockall: return sys_mlockall_locked;
    case NR_munlockall: return sys_munlockall_locked;
    case NR_mincore: return sys_mincore_locked;
    case NR_remap_file_pages: return sys_remap_file_pages_locked;
    case NR_mbind: return sys_mbind;
    case NR_get_mempolicy: return sys_get_mempolicy;
    case NR_set_mempolicy: return sys_set_mempolicy;
    case NR_migrate_pages: return sys_migrate_pages;
    case NR_move_pages: return sys_move_pages;
    case NR_membarrier: return sys_membarrier;
    case NR_mlock2: return sys_mlock2_locked;
    case NR_pkey_mprotect: return sys_pkey_mprotect_locked;
    case NR_pkey_alloc: return sys_pkey_alloc_locked;
    case NR_pkey_free: return sys_pkey_free_locked;
    case NR_process_madvise: return sys_process_madvise;
    case NR_process_mrelease: return sys_process_mrelease;
    case NR_set_mempolicy_home_node: return sys_set_mempolicy_home_node;
    case NR_map_shadow_stack: return sys_map_shadow_stack;
    case NR_mseal: return sys_mseal_locked;
    default: return NULL;
    }
    /// coverage:end
}
