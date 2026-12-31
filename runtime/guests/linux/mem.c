/**
 * @file mem.c
 * @brief Guest memory: access checks and copies for system call arguments,
 * and brk, mmap, munmap, mprotect, mremap and madvise over the core's guest
 * address map (rl_vm). A page is mapped when its block's tag is 1; the
 * unmapped space has tag 0 and no permissions.
 */
#include "arch.h"
#include "hostio.h"
#include "linux_priv.h"
#include "lxmisc.h"
#include "mnt.h"

#include <errno.h>
#include <string.h>

enum { TAG_FREE = 0, TAG_MAPPED = 1 };

static bool in_space(uint64_t a, uint64_t n) { return rl_vm_contains(&lx.vm, a, n); }

bool lx_ok(uint64_t a, uint64_t n, uint32_t perm)
{
    if (n == 0)
        return true;
    a = lx_arch_untag(a);
    if (!in_space(a, n))
        return false;
    uint64_t start = a, end = a + n;
    while (a < end) {
        rl_vm_block b = rl_vm_query(&lx.vm, a);
        if ((b.perm & perm) != perm)
            return false;
        a = b.addr + b.size;
    }
    if (perm & RL_VM_W)
        rl_cw_will_write(start, n);
    return true;
}

bool lx_get(void *dst, uint64_t a, uint64_t n)
{
    if (!lx_ok(a, n, RL_VM_R))
        return false;
    if (n)
        memcpy(dst, rl_mem_base() + lx_arch_untag(a), n);
    return true;
}

bool lx_put(uint64_t a, const void *src, uint64_t n)
{
    if (!lx_ok(a, n, RL_VM_W))
        return false;
    if (n)
        memcpy(rl_mem_base() + lx_arch_untag(a), src, n);
    return true;
}

int64_t lx_cstr(uint64_t a, char *dst, size_t cap)
{
    a = lx_arch_untag(a);
    for (size_t i = 0; i < cap; i++) {
        if (!lx_ok(a + i, 1, RL_VM_R))
            return -L_EFAULT;
        char ch = (char)rl_mem_base()[a + i];
        dst[i] = ch;
        if (ch == 0)
            return (int64_t)i;
    }
    return -L_ENAMETOOLONG;
}

static uint32_t vm_perm(uint32_t prot)
{
    uint32_t p = 0;
    if (prot & L_PROT_READ)
        p |= RL_VM_R;
    if (prot & L_PROT_WRITE)
        p |= RL_VM_R | RL_VM_W;
    if (prot & L_PROT_EXEC)
        p |= RL_VM_R | RL_VM_X;
    return p;
}

/**
 * @brief A request for executable memory in a build with direct returns and
 * no run-time code engine: the build only proves direct returns safe for code
 * that is in the file, so a program that makes executable memory stops with a
 * report. With the engine, code written at run time calls lifted code as
 * nested host calls (docs/abi.md section 6.1) and direct returns stay safe.
 */
static int64_t exec_refused(rl_ctx *c, uint32_t prot)
{
    if (!(prot & L_PROT_EXEC) || lx_arch_trampoline() || rl_rtcode_engine())
        return 0;
    rl_guest_fatal(c, "linux",
                   "the program maps executable memory (protection 0x%x), which a build with direct returns does not take: "
                   "rebuild with emit.trampoline = true",
                   prot);
    return LX_PENDING;
}

int lx_map(uint64_t addr, uint64_t size, uint32_t prot)
{
    return rl_vm_set(&lx.vm, addr, size, vm_perm(prot), TAG_MAPPED, RL_VM_FRESH);
}

bool lx_mapped(uint64_t addr, uint64_t size)
{
    if (!in_space(addr, size))
        return false;
    uint64_t end = addr + size;
    while (addr < end) {
        rl_vm_block b = rl_vm_query(&lx.vm, addr);
        if (b.tag != TAG_MAPPED)
            return false;
        addr = b.addr + b.size;
    }
    return true;
}

static bool range_free(uint64_t addr, uint64_t size)
{
    if (!in_space(addr, size))
        return false;
    uint64_t end = addr + size;
    while (addr < end) {
        rl_vm_block b = rl_vm_query(&lx.vm, addr);
        if (b.tag != TAG_FREE)
            return false;
        addr = b.addr + b.size;
    }
    return true;
}

uint64_t lx_find_free(uint64_t size)
{
    uint64_t top = lx.mmap_top;
    while (top > lx.mmap_floor && top - lx.mmap_floor >= size) {
        rl_vm_block b = rl_vm_query(&lx.vm, top - 1);
        uint64_t lo = b.addr > lx.mmap_floor ? b.addr : lx.mmap_floor;
        if (b.tag == TAG_FREE && top - lo >= size)
            return top - size;
        top = b.addr;
    }
    return 0;
}

int64_t lx_sys_brk(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t want = a[0];
    if (want < lx.brk_start || want > lx.brk_limit)
        return (int64_t)lx.brk;
    uint64_t need = lx_page_up(want);
    if (need > lx.brk_mapped) {
        if (lx_map(lx.brk_mapped, need - lx.brk_mapped, L_PROT_READ | L_PROT_WRITE) != 0)
            return (int64_t)lx.brk;
        lx_vma_mapped(lx.brk_mapped, need - lx.brk_mapped, 0);
    } else if (need < lx.brk_mapped) {
        if (lx_vma_check_sealed(need, lx.brk_mapped - need) < 0)
            return (int64_t)lx.brk;
        rl_vm_set(&lx.vm, need, lx.brk_mapped - need, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
        lx_vma_unmapped(need, lx.brk_mapped - need);
    }
    if (want < lx.brk) {
        uint64_t keep = lx_page_up(want);
        if (keep > want && keep <= lx.brk_mapped)
            memset(rl_mem_base() + want, 0, keep - want);
    }
    lx.brk_mapped = need;
    lx.brk = want;
    return (int64_t)want;
}

/**
 * @brief Whether an anonymous reservation of size bytes is the one the
 * interpreter makes before it maps a library whose segments ask for more than
 * page alignment: room for the library and its alignment, to align inside,
 * after which it maps the file at the aligned address inside it.
 */
static bool lib_reservation(const rl_linux_module *m, uint64_t size)
{
    if (m->role != RL_LINUX_LIBRARY || size < m->span || !range_free(m->base, size))
        return false;
    return size <= m->span + m->align || size <= 2 * m->align;
}

/** @brief Whether a fixed mapping may take [addr, addr + size): the mmap area, or the range the program's libraries load into. */
static bool fixed_ok(uint64_t addr, uint64_t size)
{
    if (!in_space(addr, size) || addr + size > lx.stack_lo)
        return false;
    return addr >= lx.mmap_floor || (lx.lib_hi && addr >= lx.lib_lo && addr + size <= lx.lib_hi);
}

/**
 * @brief Maps [at, at+size) shared: host file host from off, or for host -1
 * a new anonymous shared object (a memfd) the size of the range. The
 * address, size and offset must be host page multiples; -ENODEV when they
 * are not (the caller falls back to a private copy) or the host refuses.
 */
static int64_t map_shared(uint64_t at, uint64_t size, int host, uint64_t off, uint32_t prot, uint64_t mount_id)
{
    uint64_t hp = lx.vm.host_page;
    if ((at | size | off) & (hp - 1))
        return -L_ENODEV;
    int fd = host;
    if (host < 0) {
        int64_t m = hio_memfd("relift-shared", 0);
        if (m < 0)
            return -L_ENODEV;
        fd = (int)m;
        if (hio_ftruncate(fd, size) < 0) {
            hio_close(fd);
            return -L_ENOMEM;
        }
    }
    int rc = rl_vm_map_fd(&lx.vm, at, size, fd, off);
    int64_t pin = rc == 0 ? lx_vma_file(at, size, fd, off, mount_id) : 0;
    if (host < 0)
        hio_close(fd);
    if (rc != 0)
        return -L_ENODEV;
    if (pin < 0 || rl_vm_set(&lx.vm, at, size, vm_perm(prot), TAG_MAPPED, RL_VM_KEEP) != 0) {
        rl_vm_set(&lx.vm, at, size, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
        lx_vma_unmapped(at, size);
        return pin < 0 ? pin : -L_ENOMEM;
    }
    return (int64_t)at;
}

uint32_t lx_prot_implied(uint32_t prot)
{
    if (lx.prog && lx.prog->read_implies_exec && (prot & L_PROT_READ))
        prot |= L_PROT_EXEC;
    return prot;
}

int64_t lx_sys_mmap(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t addr = a[0], len = a[1], flags = a[3], off = a[5];
    uint32_t bti = (uint32_t)a[2] & L_PROT_BTI;
    uint32_t prot = lx_prot_implied((uint32_t)a[2] & ~(uint32_t)L_PROT_BTI);
    if (bti && !lx_arch_has_guarded_pages(lx.prog))
        return -L_EINVAL;
    int fd = (int)a[4];
#if defined(RELIFT_LINUX_IO_URING_TEST_BUILD) && RELIFT_LINUX_IO_URING_TEST_BUILD == 1
    void *ring;
    if (!(flags & L_MAP_ANONYMOUS) && lx_fd_get_object(fd, LX_FD_IO_URING, &ring) == 0)
        return lx_uring_mmap_locked(c, mem, a, ring);
#endif
    uint32_t type = (uint32_t)flags & L_MAP_TYPE;
    if (len == 0 || (off & (L_PAGE - 1)) != 0)
        return -L_EINVAL;
    if (type != L_MAP_SHARED && type != L_MAP_PRIVATE && type != L_MAP_SHARED_VALIDATE)
        return -L_EINVAL;
    if (prot & ~(uint32_t)(L_PROT_READ | L_PROT_WRITE | L_PROT_EXEC))
        return -L_EINVAL;
    uint64_t size = lx_guest_ulong(lx_page_up(len));
    if (!size || len > lx.vm.size)
        return -L_ENOMEM;
    lx_mnt_hit hit;
    if (!(flags & L_MAP_ANONYMOUS) && (prot & L_PROT_EXEC) && lx_mnt_fd_hit(lx_host_fd(fd), &hit) && (hit.flags & LX_MS_NOEXEC))
        return -L_EPERM;
    if (exec_refused(c, prot))
        return LX_PENDING;
    bool anon = (flags & L_MAP_ANONYMOUS) != 0;
    int host = -1;
    const rl_linux_module *vm = anon ? NULL : lx_virt_fd(fd);
    bool shared = type != L_MAP_PRIVATE;
    if (!anon) {
        host = lx_host_fd(fd);
        if (host < 0 && !vm)
            return -L_EBADF;
        if (shared && vm && (prot & L_PROT_WRITE))
            return -L_EACCES;
        if (shared && host >= 0) {
            int64_t fl = hio_get_status_flags(host);
            if (fl >= 0 && (prot & L_PROT_WRITE) && (fl & L_O_ACCMODE) != L_O_RDWR)
                return -L_EACCES;
        }
    }
    if ((lx_mdwe() & 1) && (prot & L_PROT_EXEC) && (prot & L_PROT_WRITE))
        return -L_EACCES;
    uint64_t at;
    if (flags & (L_MAP_FIXED | L_MAP_FIXED_NOREPLACE)) {
        if ((addr & (L_PAGE - 1)) != 0 || !fixed_ok(addr, size))
            return -L_EINVAL;
        if ((flags & L_MAP_FIXED_NOREPLACE) && !(flags & L_MAP_FIXED) && !range_free(addr, size))
            return -L_EEXIST;
        at = addr;
    } else {
        at = 0;
        if (addr && (addr & (L_PAGE - 1)) == 0 && addr >= lx.mmap_floor && addr + size <= lx.mmap_top && range_free(addr, size))
            at = addr;
        if (!at && vm && vm->role == RL_LINUX_LIBRARY && off == 0) {
            if (size > vm->span || !range_free(vm->base, size))
                return -L_ENOMEM;
            at = vm->base;
        }
        if (!at && anon && lx.pending_lib && prot == L_PROT_NONE && lib_reservation(lx.pending_lib, size))
            at = lx.pending_lib->base;
        if (!at)
            at = lx_find_free(size);
        if (!at)
            return -L_ENOMEM;
    }
    if ((flags & L_MAP_FIXED) && !range_free(at, size)) {
        if (lx_vma_check_sealed(at, size) < 0)
            return -L_EPERM;
        if (rl_vm_set(&lx.vm, at, size, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD) != 0)
            return -L_ENOMEM;
        lx_code_unmapped(at, size);
    }
    uint64_t mount_id = host >= 0 ? lx.fds[fd].mount_id : 0;
    lx_vma_mapped(at, size, (anon ? 0 : LX_MAP_FILE) | (shared ? LX_MAP_SHARED : 0));
    if (shared && !vm) {
        /* Shared with the file (and, for an anonymous one, with every
         * process forked after): the host maps the same pages. */
        int64_t r = map_shared(at, size, anon ? -1 : host, off, prot, mount_id);
        if (r >= 0)
            lx_vma_locked_refresh(at, size);
        if (r != -L_ENODEV)
            return r;
        if (!anon && (prot & L_PROT_WRITE))
            return -L_ENODEV;
    }
    if (lx_map(at, size, anon ? prot : (L_PROT_READ | L_PROT_WRITE)) != 0)
        return -L_ENOMEM;
    if (vm) {
        if (off < vm->file_size) {
            uint64_t n = vm->file_size - off < len ? vm->file_size - off : len;
            memcpy(rl_mem_base() + at, vm->file + off, n);
        }
        if (prot != (L_PROT_READ | L_PROT_WRITE))
            rl_vm_set(&lx.vm, at, size, vm_perm(prot), TAG_MAPPED, RL_VM_KEEP);
    } else if (!anon) {
        int64_t rc = lx_fill_from_file(host, at, len, off);
        if (rc == 0)
            rc = lx_vma_file(at, size, host, off, mount_id);
        if (rc < 0) {
            rl_vm_set(&lx.vm, at, size, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
            lx_vma_unmapped(at, size);
            return rc;
        }
        if (prot != (L_PROT_READ | L_PROT_WRITE))
            rl_vm_set(&lx.vm, at, size, vm_perm(prot), TAG_MAPPED, RL_VM_KEEP);
    }
    lx_code_mapped(at, size, prot, vm, off);
    lx_arch_set_guarded(at, size, bti != 0);
    lx_vma_locked_refresh(at, size);
    return (int64_t)at;
}

uint64_t lx_guest_share_locked(const rl_shm *pages, uint64_t size, uint32_t kind)
{
    uint64_t mask = lx.vm.host_page - 1;
    uint64_t at = lx_find_free(size + mask);
    if (at) {
        at = (at + mask) & ~mask;
        if (rl_vm_map_shm(&lx.vm, at, size, pages) != 0)
            at = 0;
        else if (rl_vm_set(&lx.vm, at, size, RL_VM_R | RL_VM_W, TAG_MAPPED, RL_VM_KEEP) != 0) {
            rl_vm_set(&lx.vm, at, size, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
            at = 0;
        } else {
            lx_vma_mapped(at, size, LX_MAP_SHARED | kind);
            lx_vma_locked_refresh(at, size);
        }
    }
    return at;
}

uint64_t lx_guest_share(const rl_shm *pages, uint64_t size, uint32_t kind)
{
    lx_mutex_lock(&lx_big);
    uint64_t at = lx_guest_share_locked(pages, size, kind);
    lx_mutex_unlock(&lx_big);
    return at;
}

void lx_guest_unshare(uint64_t addr, uint64_t size)
{
    lx_mutex_lock(&lx_big);
    lx_sys_munmap(NULL, NULL, (uint64_t[6]){ addr, size });
    lx_mutex_unlock(&lx_big);
}

uint64_t lx_guest_alloc(uint64_t size)
{
    uint64_t len = lx_page_up(size);
    if (len == 0)
        return 0;
    lx_mutex_lock(&lx_big);
    uint64_t at = lx_find_free(len);
    if (at && lx_map(at, len, L_PROT_READ | L_PROT_WRITE) != 0)
        at = 0;
    lx_mutex_unlock(&lx_big);
    return at;
}

void lx_guest_free(uint64_t addr, uint64_t size)
{
    uint64_t len = lx_page_up(size);
    lx_mutex_lock(&lx_big);
    rl_vm_set(&lx.vm, addr, len, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
    lx_mutex_unlock(&lx_big);
}

int64_t lx_sys_munmap(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t addr = a[0], len = a[1];
    if ((addr & (L_PAGE - 1)) != 0 || len == 0)
        return -L_EINVAL;
    uint64_t size = lx_page_up(len);
    if (!size || !in_space(addr, size))
        return -L_EINVAL;
    size = lx_ipc_unmap_size(addr, size);
    if (lx_vma_check_sealed(addr, size) < 0)
        return -L_EPERM;
    if (rl_vm_set(&lx.vm, addr, size, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD) != 0)
        return -L_ENOMEM;
    lx_code_unmapped(addr, size);
    lx_arch_set_guarded(addr, size, false);
    lx_vma_unmapped(addr, size);
    return 0;
}

int64_t lx_sys_mprotect(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)mem;
    uint64_t addr = a[0], len = a[1];
    uint32_t bti = (uint32_t)a[2] & L_PROT_BTI;
    uint32_t prot = lx_prot_implied((uint32_t)a[2] & ~(uint32_t)L_PROT_BTI);
    const uint32_t grows = 0x03000000u;
    if ((addr & (L_PAGE - 1)) != 0 || ((uint32_t)a[2] & grows) == grows)
        return -L_EINVAL;
    const uint64_t original = lx_guest_ulong(lx_page_up(len));
    if (len && lx_guest_ulong(addr + original) <= addr)
        return -L_ENOMEM;
    if (prot & ~(uint32_t)(L_PROT_READ | L_PROT_WRITE | L_PROT_EXEC) || (bti && !lx_arch_has_guarded_pages(lx.prog)))
        return -L_EINVAL;
    if (len == 0)
        return 0;
    if (!lx_mapped(addr, L_PAGE))
        return -L_ENOMEM;
    uint64_t size = lx_vma_unsealed_prefix(addr, original);
    if (!size)
        return -L_EPERM;
    if (!lx_mapped(addr, size))
        return -L_ENOMEM;
    if (exec_refused(c, prot))
        return LX_PENDING;
    int64_t rc = size < original ? -L_EPERM : 0;
    if ((lx_mdwe() & 1) && (prot & L_PROT_EXEC)) {
        uint64_t ok = addr;
        while (ok < addr + size) {
            rl_vm_block b = rl_vm_query(&lx.vm, ok);
            if ((prot & L_PROT_WRITE) || !(b.perm & RL_VM_X))
                break;
            ok = b.addr + b.size < addr + size ? b.addr + b.size : addr + size;
        }
        if (ok < addr + size) {
            rc = -L_EACCES;
            size = ok - addr;
            if (!size)
                return rc;
        }
    }
    if (rl_vm_set(&lx.vm, addr, size, vm_perm(prot), TAG_MAPPED, RL_VM_KEEP) != 0)
        return -L_ENOMEM;
    lx_code_protect(addr, size, prot);
    lx_arch_set_guarded(addr, size, bti != 0);
    lx_vma_protected(addr, size, vm_perm(prot));
    return rc;
}

/** @brief Moves the pages of [old, old + osz) to a new range at of nsz bytes (nsz >= osz), unmapping the old range unless keep. */
static int64_t remap_move(uint64_t old, uint64_t osz, uint64_t at, uint64_t nsz, bool keep)
{
    rl_vm_block b = rl_vm_query(&lx.vm, old);
    uint32_t perm = b.perm;
    uint64_t move = osz < nsz ? osz : nsz;
    if (rl_vm_set(&lx.vm, at, nsz, RL_VM_RW, TAG_MAPPED, RL_VM_FRESH) != 0)
        return -L_ENOMEM;
    int aio = !keep && osz == nsz ? lx_aio_remap_ring(old, at, move) : 0;
    if (aio < 0) {
        rl_vm_set(&lx.vm, at, nsz, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
        return aio;
    }
    if (!aio)
        rl_vm_kernel_copy(&lx.vm, at, old, move);
    rl_vm_set(&lx.vm, at, nsz, perm, TAG_MAPPED, RL_VM_KEEP);
    lx_code_protect(at, nsz, perm & RL_VM_X ? L_PROT_EXEC : 0);
    lx_arch_copy_guarded(at, old, move);
    if (nsz > move)
        lx_arch_set_guarded(at + move, nsz - move, false);
    lx_vma_moved(old, at, move);
    if (nsz > move)
        lx_vma_extend(at + move, nsz - move, at, true);
    if (keep) {
        lx_vma_zero(old, osz, perm);
        lx_vma_extend(old, osz, at, false);
    } else {
        rl_vm_set(&lx.vm, old, osz, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
        lx_code_unmapped(old, osz);
        lx_arch_set_guarded(old, osz, false);
    }
    lx_vma_locked_refresh(at, nsz);
    return (int64_t)at;
}

int64_t lx_sys_mremap(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t old = a[0], old_len = a[1], new_len = a[2], flags = a[3], new_addr = a[4];
    if ((flags & ~(uint64_t)(L_MREMAP_MAYMOVE | L_MREMAP_FIXED | LX_MREMAP_DONTUNMAP)) != 0 || (old & (L_PAGE - 1)) != 0)
        return -L_EINVAL;
    uint64_t osz = lx_guest_ulong(lx_page_up(old_len)), nsz = lx_guest_ulong(lx_page_up(new_len));
    if (new_len == 0 || nsz == 0 || nsz > lx.vm.size)
        return -L_EINVAL;
    bool fixed = (flags & L_MREMAP_FIXED) != 0, dontunmap = (flags & LX_MREMAP_DONTUNMAP) != 0;
    if (fixed || dontunmap) {
        if (fixed && (new_addr > lx.vm.size - nsz || (new_addr & (L_PAGE - 1))))
            return -L_EINVAL;
        if (!(flags & L_MREMAP_MAYMOVE))
            return -L_EINVAL;
        if (dontunmap && osz != nsz)
            return -L_EINVAL;
        if (fixed && new_addr < old + osz && old < new_addr + nsz)
            return -L_EINVAL;
    }
    uint64_t source_size = osz ? osz : L_PAGE;
    if (!lx_mapped(old, source_size))
        return -L_EFAULT;
    if (lx_vma_check_sealed(old, source_size) < 0)
        return -L_EPERM;
    bool aio_ring = lx_vma_aio_ring(old, 1);
    if (aio_ring && dontunmap)
        return -L_EINVAL;
    if (aio_ring && osz && nsz > osz)
        return -L_EFAULT;
    if (!osz) {
        if (fixed && !fixed_ok(new_addr, nsz))
            return -L_EINVAL;
        return lx_vma_duplicate(old, fixed ? new_addr : 0, nsz, (flags & L_MREMAP_MAYMOVE) != 0);
    }
    if (fixed) {
        if (!fixed_ok(new_addr, nsz))
            return -L_EINVAL;
        if (lx_vma_check_sealed(new_addr, nsz) < 0)
            return -L_EPERM;
        if (!range_free(new_addr, nsz)) {
            rl_vm_set(&lx.vm, new_addr, nsz, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
            lx_code_unmapped(new_addr, nsz);
            lx_arch_set_guarded(new_addr, nsz, false);
            lx_vma_unmapped(new_addr, nsz);
        }
        if (nsz < osz) {
            rl_vm_set(&lx.vm, old + nsz, osz - nsz, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
            lx_code_unmapped(old + nsz, osz - nsz);
            lx_arch_set_guarded(old + nsz, osz - nsz, false);
            lx_vma_unmapped(old + nsz, osz - nsz);
            osz = nsz;
        }
        return remap_move(old, osz, new_addr, nsz, dontunmap);
    }
    if (dontunmap) {
        uint64_t at = lx_find_free(nsz);
        if (!at)
            return -L_ENOMEM;
        return remap_move(old, osz, at, nsz, true);
    }
    if (nsz == osz)
        return (int64_t)old;
    if (nsz < osz) {
        rl_vm_set(&lx.vm, old + nsz, osz - nsz, RL_VM_NONE, TAG_FREE, RL_VM_DISCARD);
        lx_code_unmapped(old + nsz, osz - nsz);
        lx_arch_set_guarded(old + nsz, osz - nsz, false);
        lx_vma_unmapped(old + nsz, osz - nsz);
        return (int64_t)old;
    }
    rl_vm_block b = rl_vm_query(&lx.vm, old);
    uint32_t perm = b.perm;
    if (range_free(old + osz, nsz - osz) && old + nsz <= lx.mmap_top) {
        if (rl_vm_set(&lx.vm, old + osz, nsz - osz, perm, TAG_MAPPED, RL_VM_FRESH) != 0)
            return -L_ENOMEM;
        lx_code_protect(old + osz, nsz - osz, perm & RL_VM_X ? L_PROT_EXEC : 0);
        lx_arch_set_guarded(old + osz, nsz - osz, false);
        lx_vma_extend(old + osz, nsz - osz, old + osz - L_PAGE, true);
        lx_vma_locked_refresh(old + osz, nsz - osz);
        return (int64_t)old;
    }
    if (!(flags & L_MREMAP_MAYMOVE))
        return -L_ENOMEM;
    uint64_t at = lx_find_free(nsz);
    if (!at)
        return -L_ENOMEM;
    return remap_move(old, osz, at, nsz, false);
}

int64_t lx_sys_madvise(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t addr = a[0], len = a[1];
    int advice = (int)a[2];
    if (!lx_madvise_valid(advice))
        return -L_EINVAL;
    if ((addr & (L_PAGE - 1)) != 0)
        return -L_EINVAL;
    uint64_t size = lx_page_up(len);
    if (lx_arch_word == 4)
        size = (uint32_t)size;
    uint64_t end = addr + size;
    if ((len && !size) || end < addr || (lx_arch_word == 4 && end > UINT32_MAX))
        return -L_EINVAL;
    if (advice == 100 || advice == 101)
        return -L_EPERM;
    if (size == 0)
        return 0;
    uint64_t at = addr;
    int64_t unmapped = 0;
    while (at < end) {
        if (!in_space(at, 1))
            return -L_ENOMEM;
        rl_vm_block b = rl_vm_query(&lx.vm, at);
        uint64_t stop = b.addr + b.size < end ? b.addr + b.size : end;
        if (b.tag != TAG_MAPPED) {
            unmapped = -L_ENOMEM;
            at = stop;
            continue;
        }
        stop = lx_vma_advice_end(at, stop, advice);
        int64_t r = lx_vma_advise(at, stop - at, advice, b.perm);
        if (r < 0)
            return r;
        at = stop;
    }
    return unmapped;
}
