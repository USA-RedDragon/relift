#include <errno.h>
#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
#include <stdint.h>
#include <sys/syscall.h>

static long call5(long nr, long a, long b, long c, long d, long e)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return nr;
}

#define CALL(n, a, b, c, d, e) call5(SYS_##n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))

static int run(void)
{
    if (CALL(geteuid, 0, 0, 0, 0, 0) || CALL(mkdir, "target", 0700, 0, 0, 0) ||
        CALL(mount, "none", "target", "tmpfs", 0, "mode=0700"))
        return 80;
    struct statx info;
    if (CALL(statx, AT_FDCWD, "target", 0, STATX_MNT_ID_UNIQUE, &info) ||
        !(info.stx_mask & STATX_MNT_ID_UNIQUE))
        return 81;
    struct statmount out;
    struct mnt_id_req req = { .size = sizeof req, .mnt_id = info.stx_mnt_id, .param = STATMOUNT_MNT_BASIC | STATMOUNT_MNT_NS_ID };
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) ||
        !(out.mask & STATMOUNT_MNT_NS_ID) || !out.mnt_ns_id || out.mnt_id != info.stx_mnt_id)
        return 82;
    uint64_t ns = out.mnt_ns_id;
    req.mnt_ns_id = ns;
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) || out.mnt_ns_id != ns)
        return 83;
    static uint64_t ids[1024];
    req.mnt_id = UINT64_MAX;
    req.param = 0;
    long count = CALL(listmount, &req, ids, sizeof ids / sizeof *ids, 0, 0);
    if (count <= 0 || count > (long)(sizeof ids / sizeof *ids))
        return 84;
    long pos = 0;
    while (pos < count && ids[pos] != info.stx_mnt_id)
        pos++;
    if (pos == count)
        return 85;
    req.mnt_ns_id = UINT64_MAX;
    if (CALL(listmount, &req, ids, sizeof ids / sizeof *ids, 0, 0) != -ENOENT)
        return 86;
    long nsfd = CALL(openat, AT_FDCWD, "/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC, 0, 0);
    if (nsfd <= 0)
        return 91;
    req.mnt_ns_id = 0;
    req.mnt_ns_fd = (unsigned int)nsfd;
    count = CALL(listmount, &req, ids, sizeof ids / sizeof *ids, 0, 0);
    if (count <= 0 || count > (long)(sizeof ids / sizeof *ids))
        return 92;
    pos = 0;
    while (pos < count && ids[pos] != info.stx_mnt_id)
        pos++;
    if (pos == count)
        return 93;
    req.mnt_id = info.stx_mnt_id;
    req.param = STATMOUNT_MNT_BASIC | STATMOUNT_MNT_NS_ID;
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) || out.mnt_id != info.stx_mnt_id || out.mnt_ns_id != ns)
        return 94;
    req.mnt_ns_id = ns;
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) != -EINVAL)
        return 95;
    uint64_t old_mount = info.stx_mnt_id;
    req.mnt_id = UINT64_MAX;
    req.param = 0;
    if (CALL(listmount, &req, ids, sizeof ids / sizeof *ids, 0, 0) != -EINVAL)
        return 96;
    req.mnt_ns_fd = 0;
    if (CALL(unshare, 0x20000, 0, 0, 0, 0) ||
        CALL(statx, AT_FDCWD, "target", 0, STATX_MNT_ID_UNIQUE, &info))
        return 89;
    req.mnt_id = info.stx_mnt_id;
    req.param = STATMOUNT_MNT_NS_ID;
    req.mnt_ns_id = 0;
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) ||
        !(out.mask & STATMOUNT_MNT_NS_ID) || !out.mnt_ns_id || out.mnt_ns_id == ns)
        return 90;
    req.mnt_id = old_mount;
    req.mnt_ns_fd = (unsigned int)nsfd;
    req.param = STATMOUNT_MNT_BASIC | STATMOUNT_MNT_NS_ID;
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) || out.mnt_id != old_mount || out.mnt_ns_id != ns)
        return 97;
    req.mnt_id = UINT64_MAX;
    req.param = 0;
    count = CALL(listmount, &req, ids, sizeof ids / sizeof *ids, 0, 0);
    if (count <= 0 || count > (long)(sizeof ids / sizeof *ids))
        return 98;
    pos = 0;
    while (pos < count && ids[pos] != old_mount)
        pos++;
    if (pos == count)
        return 99;
    req.mnt_ns_fd = 0;
    req.mnt_ns_id = ns;
    req.mnt_id = old_mount;
    req.param = STATMOUNT_MNT_NS_ID;
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) || out.mnt_ns_id != ns)
        return 100;
    if (CALL(close, nsfd, 0, 0, 0, 0))
        return 101;
    req.mnt_ns_id = 0;
    req.mnt_ns_fd = (unsigned int)nsfd;
    if (CALL(statmount, &req, &out, sizeof out, 0, 0) != -EBADF)
        return 102;
    if (CALL(umount2, "target", 0, 0, 0, 0))
        return 87;
    static const char done[] = "own mount namespace metadata: ok\n";
    return CALL(write, 1, done, sizeof done - 1, 0, 0) == sizeof done - 1 ? 0 : 88;
}

__attribute__((noreturn, force_align_arg_pointer)) void _start(void)
{
    CALL(exit, run(), 0, 0, 0, 0);
    __builtin_unreachable();
}
