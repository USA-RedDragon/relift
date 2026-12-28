#include <errno.h>
#include <fcntl.h>
#include <linux/mount.h>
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
    if (CALL(geteuid, 0, 0, 0, 0, 0) != 0)
        return 80;
    if (CALL(mkdir, "source", 0700, 0, 0, 0) || CALL(mkdir, "target", 0700, 0, 0, 0) || CALL(symlink, "target", "link", 0, 0, 0))
        return 81;
    if (CALL(mount, "none", "source", "tmpfs", 0, "mode=0700"))
        return 82;
    long fd = CALL(openat, AT_FDCWD, "source/marker", O_CREAT | O_WRONLY, 0600, 0);
    if (fd < 0 || CALL(write, fd, "X", 1, 0, 0) != 1 || CALL(close, fd, 0, 0, 0, 0))
        return 83;
    long tree = CALL(open_tree, AT_FDCWD, "source", OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC, 0, 0);
    if (tree < 0)
        return 84;
    long nofollow = CALL(move_mount, tree, "", AT_FDCWD, "link", MOVE_MOUNT_F_EMPTY_PATH);
    if (nofollow != -EINVAL)
        return 85;
    if (CALL(move_mount, tree, "", AT_FDCWD, "link", MOVE_MOUNT_F_EMPTY_PATH | MOVE_MOUNT_T_SYMLINKS))
        return 86;
    if (CALL(close, tree, 0, 0, 0, 0))
        return 87;
    fd = CALL(openat, AT_FDCWD, "target/marker", O_RDONLY, 0, 0);
    char byte = 0;
    if (fd < 0 || CALL(read, fd, &byte, 1, 0, 0) != 1 || byte != 'X' || CALL(close, fd, 0, 0, 0, 0))
        return 88;
    if (CALL(umount2, "target", 0, 0, 0, 0) || CALL(umount2, "source", 0, 0, 0, 0))
        return 89;
    static const char done[] = "detached move through target symlink: ok\n";
    return CALL(write, 1, done, sizeof done - 1, 0, 0) == sizeof done - 1 ? 0 : 90;
}

__attribute__((noreturn, force_align_arg_pointer)) void _start(void)
{
    CALL(exit, run(), 0, 0, 0, 0);
    __builtin_unreachable();
}
