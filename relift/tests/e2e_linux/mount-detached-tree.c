#define _GNU_SOURCE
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

static int marker(long at, const char *name, char value, int create)
{
    long fd = CALL(openat, at, name, create ? O_CREAT | O_WRONLY : O_RDONLY, 0600, 0);
    if (fd < 0)
        return 0;
    char got = 0;
    long n = create ? CALL(write, fd, &value, 1, 0, 0) : CALL(read, fd, &got, 1, 0, 0);
    return CALL(close, fd, 0, 0, 0, 0) == 0 && n == 1 && (create || got == value);
}

static unsigned long long mount_id(long fd, const char *path, int flags)
{
    struct statx st;
    if (CALL(statx, fd, path, flags, 0x4000, &st) || !(st.stx_mask & 0x4000))
        return 0;
    return st.stx_mnt_id;
}

static int mount_by_fd(long fd, unsigned long long id, int readonly)
{
    union {
        struct statmount info;
        unsigned char bytes[1024];
    } out;
    const unsigned int fields = STATMOUNT_MNT_BASIC | STATMOUNT_FS_TYPE;
    struct mnt_id_req req = { .size = sizeof req, .mnt_fd = (unsigned int)fd, .param = fields };
    if (!id || CALL(statmount, &req, &out, sizeof out, STATMOUNT_BY_FD, 0) || (out.info.mask & fields) != fields ||
        out.info.mnt_id != id || ((out.info.mnt_attr & MOUNT_ATTR_RDONLY) != 0) != readonly ||
        out.info.size < sizeof out.info + 6 || out.info.size > sizeof out ||
        out.info.fs_type > out.info.size - sizeof out.info - 6)
        return 0;
    const char *type = (const char *)out.bytes + sizeof out.info + out.info.fs_type;
    return type[0] == 't' && type[1] == 'm' && type[2] == 'p' && type[3] == 'f' && type[4] == 's' && !type[5];
}

static int run(void)
{
    if (CALL(geteuid, 0, 0, 0, 0, 0) != 0)
        return 80;
    if (CALL(mkdir, "moved", 0700, 0, 0, 0))
        return 106;
    if (CALL(mkdir, "source", 0700, 0, 0, 0) || CALL(mkdir, "target", 0700, 0, 0, 0) ||
        CALL(mount, "none", "source", "tmpfs", 0, "mode=0700") || !marker(AT_FDCWD, "source/root", 'A', 1))
        return 81;
    long tree = CALL(open_tree, AT_FDCWD, "source", OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC, 0, 0);
    if (tree < 0)
        return 82;
    if (!marker(tree, "root", 'A', 0))
        return 83;
    if (CALL(close, tree, 0, 0, 0, 0) || CALL(mkdir, "source/child", 0700, 0, 0, 0) ||
        CALL(mount, "none", "source/child", "tmpfs", 0, "mode=0700") || !marker(AT_FDCWD, "source/child/leaf", 'B', 1))
        return 84;
    tree = CALL(open_tree, AT_FDCWD, "source", OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC | 0x8000, 0, 0);
    if (tree < 0)
        return 85;
    if (!marker(tree, "root", 'A', 0) || !marker(tree, "child/leaf", 'B', 0))
        return 86;
    struct mount_attr attrs = { .attr_set = MOUNT_ATTR_RDONLY };
    if (CALL(mount_setattr, tree, "", AT_EMPTY_PATH | 0x8000, &attrs, sizeof attrs))
        return 124;
    if (CALL(openat, tree, "readonly", O_CREAT | O_WRONLY, 0600, 0) != -EROFS ||
        CALL(openat, tree, "child/readonly", O_CREAT | O_WRONLY, 0600, 0) != -EROFS ||
        !marker(AT_FDCWD, "source/child/native-writable", 'W', 1))
        return 125;
    if (!mount_by_fd(tree, mount_id(tree, "", AT_EMPTY_PATH), 1))
        return 127;
    attrs.attr_set = 0;
    attrs.attr_clr = MOUNT_ATTR_RDONLY;
    if (CALL(mount_setattr, tree, "", AT_EMPTY_PATH | 0x8000, &attrs, sizeof attrs) ||
        !marker(tree, "child/writable", 'W', 1))
        return 126;
    unsigned long long original = mount_id(AT_FDCWD, "source", 0);
    unsigned long long detached = mount_id(tree, "", AT_EMPTY_PATH);
    unsigned long long child = mount_id(tree, "child/leaf", 0);
    if (!original || !detached || !child || original == detached || detached == child ||
        child == mount_id(AT_FDCWD, "source/child", 0))
        return 97;
    if (CALL(move_mount, tree, "", AT_FDCWD, "target", MOVE_MOUNT_F_EMPTY_PATH))
        return 87;
    if (mount_id(AT_FDCWD, "target", 0) != detached || mount_id(AT_FDCWD, "target/child/leaf", 0) != child)
        return 98;
    if (!mount_by_fd(tree, detached, 0))
        return 128;
    long leaf = CALL(openat, AT_FDCWD, "target/child/leaf", O_PATH | O_CLOEXEC, 0, 0);
    if (leaf < 0)
        return 78;
    if (!mount_by_fd(leaf, child, 0) || CALL(close, leaf, 0, 0, 0, 0))
        return 79;
    long mv = CALL(move_mount, AT_FDCWD, "target", AT_FDCWD, "moved", 0);
    if (mv < 0)
        return -mv < 64 ? 128 - mv : 107;
    long over = CALL(mount, "none", "moved/child", "tmpfs", 0, "mode=0700");
    if (over < 0)
        return -over < 64 ? 192 - over : 108;
    if (!marker(AT_FDCWD, "moved/child/top", 'E', 1))
        return 109;
    if (!marker(tree, "child/top", 'E', 0) || CALL(close, tree, 0, 0, 0, 0))
        return 104;
    if (CALL(umount2, "moved/child", 0, 0, 0, 0) || CALL(move_mount, AT_FDCWD, "moved", AT_FDCWD, "target", 0))
        return 105;
    if (!marker(AT_FDCWD, "target/root", 'A', 0) || !marker(AT_FDCWD, "target/child/leaf", 'B', 0))
        return 88;
    if (CALL(umount2, "target/child", 0, 0, 0, 0) || CALL(umount2, "target", 0, 0, 0, 0) ||
        !marker(AT_FDCWD, "source/child/leaf", 'B', 0))
        return 89;
    long subdir = CALL(openat, AT_FDCWD, "source/child", O_PATH | O_DIRECTORY, 0, 0);
    if (subdir < 0)
        return 99;
    tree = CALL(open_tree, subdir, "", OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC | AT_EMPTY_PATH, 0, 0);
    if (tree < 0 || !marker(tree, "leaf", 'B', 0) || CALL(close, tree, 0, 0, 0, 0) || CALL(close, subdir, 0, 0, 0, 0))
        return 100;
    if (CALL(mkdir, "source/plain", 0700, 0, 0, 0) || !marker(AT_FDCWD, "source/plain/marker", 'D', 1))
        return 101;
    tree = CALL(open_tree, AT_FDCWD, "source/plain", OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC, 0, 0);
    if (tree < 0 || !marker(tree, "marker", 'D', 0) || CALL(openat, tree, "../root", O_RDONLY, 0, 0) != -ENOENT)
        return 102;
    if (CALL(close, tree, 0, 0, 0, 0) || CALL(umount2, "source/child", 0, 0, 0, 0) || CALL(umount2, "source", 0, 0, 0, 0))
        return 91;
    long ctx = CALL(fsopen, "tmpfs", FSOPEN_CLOEXEC, 0, 0, 0);
    if (ctx < 0 || CALL(fsconfig, ctx, FSCONFIG_CMD_CREATE, 0, 0, 0))
        return 92;
    tree = CALL(fsmount, ctx, FSMOUNT_CLOEXEC, 0, 0, 0);
    if (tree < 0 || CALL(close, ctx, 0, 0, 0, 0))
        return 93;
    if (!marker(tree, "unattached", 'C', 1) || CALL(openat, AT_FDCWD, "target/unattached", O_RDONLY, 0, 0) != -ENOENT)
        return 94;
    if (CALL(mkdirat, tree, "scratch", 0700, 0, 0))
        return 110;
    if (!marker(tree, "scratch/marker", 'F', 1))
        return 111;
    subdir = CALL(openat, tree, "scratch", O_PATH | O_DIRECTORY, 0, 0);
    if (subdir < 0)
        return 112;
    if (!marker(subdir, "marker", 'F', 0) || !marker(subdir, "../unattached", 'C', 0))
        return 113;
    if (CALL(openat, subdir, "../../target", O_PATH, 0, 0) != -ENOENT)
        return 114;
    if (CALL(move_mount, tree, "", AT_FDCWD, "target", MOVE_MOUNT_F_EMPTY_PATH) || CALL(close, tree, 0, 0, 0, 0))
        return 95;
    if (!marker(subdir, "marker", 'F', 0))
        return 115;
    if (CALL(renameat, AT_FDCWD, "target/scratch", AT_FDCWD, "target/renamed", 0) ||
        CALL(mkdirat, AT_FDCWD, "target/scratch", 0700, 0, 0) || !marker(AT_FDCWD, "target/scratch/marker", 'R', 1))
        return 116;
    if (!marker(subdir, "marker", 'F', 0) || CALL(unlinkat, subdir, "marker", 0, 0, 0) ||
        CALL(close, subdir, 0, 0, 0, 0) || CALL(unlinkat, AT_FDCWD, "target/renamed", AT_REMOVEDIR, 0, 0) ||
        !marker(AT_FDCWD, "target/scratch/marker", 'R', 0))
        return 117;
    if (!marker(AT_FDCWD, "target/unattached", 'C', 0) || CALL(umount2, "target", 0, 0, 0, 0))
        return 96;
    ctx = CALL(fsopen, "tmpfs", FSOPEN_CLOEXEC, 0, 0, 0);
    if (ctx < 0 || CALL(fsconfig, ctx, FSCONFIG_CMD_CREATE, 0, 0, 0))
        return 118;
    tree = CALL(fsmount, ctx, FSMOUNT_CLOEXEC, 0, 0, 0);
    if (tree < 0 || CALL(close, ctx, 0, 0, 0, 0) || CALL(mkdirat, tree, "held", 0700, 0, 0) ||
        !marker(tree, "held/marker", 'G', 1))
        return 119;
    subdir = CALL(openat, tree, "held", O_PATH | O_DIRECTORY | O_CLOEXEC, 0, 0);
    if (subdir < 0 || CALL(dup3, subdir, 200, 0, 0, 0) != 200 ||
        CALL(dup3, subdir, 201, O_CLOEXEC, 0, 0) != 201 || CALL(close, tree, 0, 0, 0, 0))
        return 120;
    char *args[] = { "mount-detached-tree", "after-exec", 0 };
    char *env[] = { 0 };
    CALL(execve, "/proc/self/exe", args, env, 0, 0);
    return 121;
}

static int after_exec(void)
{
    if (!marker(200, "marker", 'G', 0) || CALL(fcntl, 201, F_GETFD, 0, 0, 0) != -EBADF)
        return 122;
    if (CALL(openat, 200, "../../target", O_PATH, 0, 0) != -ENOENT || CALL(close, 200, 0, 0, 0, 0))
        return 123;
    static const char done[] = "detached tree paths and child mounts: ok\n";
    return CALL(write, 1, done, sizeof done - 1, 0, 0) == sizeof done - 1 ? 0 : 90;
}

__asm__(".globl _start\n.type _start,@function\n_start:\nmov (%rsp), %rdi\ncall run_entry\n.size _start, .-_start\n");

__attribute__((used, noreturn)) static void run_entry(unsigned long argc)
{
    CALL(exit, argc == 2 ? after_exec() : run(), 0, 0, 0, 0);
    __builtin_unreachable();
}
