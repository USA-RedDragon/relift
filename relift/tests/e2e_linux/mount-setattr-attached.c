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
    if (CALL(geteuid, 0, 0, 0, 0, 0) || CALL(mkdir, "source", 0700, 0, 0, 0) || CALL(mkdir, "target", 0700, 0, 0, 0))
        return 80;
    if (CALL(mount, "none", "source", "tmpfs", 0, "mode=0700"))
        return 81;
    long root = CALL(openat, AT_FDCWD, "source", O_DIRECTORY, 0, 0);
    long fd = CALL(openat, AT_FDCWD, "source/inner", O_CREAT | O_WRONLY, 0600, 0);
    if (root < 0 || fd < 0)
        return 82;
    long alias = CALL(dup, root, 0, 0, 0, 0);
    if (alias < 0 || CALL(close, root, 0, 0, 0, 0))
        return 83;
    struct mount_attr attr = { .attr_set = MOUNT_ATTR_RDONLY };
    if (CALL(mount_setattr, fd, "", 0x1000, &attr, sizeof attr) != -EINVAL || CALL(close, fd, 0, 0, 0, 0))
        return 84;
    if (CALL(move_mount, AT_FDCWD, "source", AT_FDCWD, "target", 0))
        return 85;
    if (CALL(mount_setattr, alias, "", 0x1000, &attr, sizeof attr))
        return 86;
    fd = CALL(openat, AT_FDCWD, "source/writable", O_CREAT | O_WRONLY, 0600, 0);
    if (fd < 0 || CALL(close, fd, 0, 0, 0, 0))
        return 87;
    if (CALL(openat, AT_FDCWD, "target/read-only", O_CREAT | O_WRONLY, 0600, 0) != -EROFS)
        return 88;
    if (CALL(close, alias, 0, 0, 0, 0) || CALL(umount2, "target", 0, 0, 0, 0))
        return 89;
    static const char done[] = "attached mount descriptor: ok\n";
    return CALL(write, 1, done, sizeof done - 1, 0, 0) == sizeof done - 1 ? 0 : 90;
}

__attribute__((noreturn, force_align_arg_pointer)) void _start(void)
{
    CALL(exit, run(), 0, 0, 0, 0);
    __builtin_unreachable();
}
