#include <errno.h>
#include <fcntl.h>
#include <linux/mount.h>
#include <linux/stat.h>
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
    if (CALL(geteuid, 0, 0, 0, 0, 0) != 0 || CALL(mkdir, "ramfs", 0700, 0, 0, 0))
        return 80;
    long fs = CALL(fsopen, "ramfs", FSOPEN_CLOEXEC, 0, 0, 0);
    if (fs < 0)
        return 81;
    if (CALL(fsconfig, fs, FSCONFIG_SET_STRING, "mode", "0751", 0) ||
        CALL(fsconfig, fs, FSCONFIG_CMD_CREATE, 0, 0, 0))
        return 82;
    long tree = CALL(fsmount, fs, FSMOUNT_CLOEXEC, 0, 0, 0);
    if (tree < 0 || CALL(move_mount, tree, "", AT_FDCWD, "ramfs", MOVE_MOUNT_F_EMPTY_PATH))
        return 83;
    if (CALL(close, tree, 0, 0, 0, 0) || CALL(close, fs, 0, 0, 0, 0))
        return 84;
    struct statx info;
    if (CALL(statx, AT_FDCWD, "ramfs", 0, STATX_MODE, &info) ||
        !(info.stx_mask & STATX_MODE) || (info.stx_mode & 0777) != 0751)
        return 85;
    long fd = CALL(openat, AT_FDCWD, "ramfs/file", O_CREAT | O_WRONLY, 0600, 0);
    if (fd < 0 || CALL(close, fd, 0, 0, 0, 0))
        return 86;
    fs = CALL(fspick, AT_FDCWD, "ramfs", FSPICK_CLOEXEC, 0, 0);
    if (fs < 0 || CALL(fsconfig, fs, FSCONFIG_SET_FLAG, "ro", 0, 0) ||
        CALL(fsconfig, fs, FSCONFIG_CMD_RECONFIGURE, 0, 0, 0))
        return 87;
    if (CALL(close, fs, 0, 0, 0, 0) ||
        CALL(openat, AT_FDCWD, "ramfs/read-only", O_CREAT | O_WRONLY, 0600, 0) != -EROFS)
        return 88;
    if (CALL(umount2, "ramfs", 0, 0, 0, 0))
        return 89;
    static const char done[] = "ramfs contexts: ok\n";
    return CALL(write, 1, done, sizeof done - 1, 0, 0) == sizeof done - 1 ? 0 : 90;
}

__attribute__((noreturn, force_align_arg_pointer)) void _start(void)
{
    CALL(exit, run(), 0, 0, 0, 0);
    __builtin_unreachable();
}
