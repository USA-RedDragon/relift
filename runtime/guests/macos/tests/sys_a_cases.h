/**
 * @file sys_a_cases.h
 * @brief Scenarios of BSD calls 0 to 249, written once and run two ways: natively on a Mac by
 * runtime/tools/macos/sysa_oracle.c, which prints sys_a_expect.h, and through the macOS layer by test_sys_a.c, which
 * checks it prints the same lines. The includer gives sc_sys (a call: its result, or minus the Darwin errno; the
 * second result register through r1), sc_at (the guest address of scratch byte off), sc_put and sc_get (scratch
 * bytes), sc_line (one line of output), sc_mkdir and sc_symlink (fixtures made by the host, not the calls under test) and runs each case in a fresh empty working directory with umask 022.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    SC_O_RDONLY = 0,
    SC_O_WRONLY = 1,
    SC_O_RDWR = 2,
    SC_O_CREAT = 0x200,
    SC_O_TRUNC = 0x400,
    SC_EPERM = 1,
    SC_ENOENT = 2,
    SC_ESRCH = 3,
    SC_EBADF = 9,
    SC_EACCES = 13,
    SC_EINVAL = 22,
    SC_EMFILE = 24,
    SC_ENOTSUP = 45,
    SC_EWOULDBLOCK = 35,
};

static uint64_t sc_r1;

static int64_t S(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    const uint64_t a[6] = { a0, a1, a2, a3, 0, 0 };
    sc_r1 = 0;
    return sc_sys(nr, a, &sc_r1);
}

static uint64_t sc_str(size_t off, const char *s)
{
    sc_put(off, s, strlen(s) + 1);
    return sc_at(off);
}

static int64_t sc_open(const char *path, uint64_t flags, uint64_t mode) { return S(5, sc_str(0x3f000, path), flags, mode, 0); }

static int64_t sc_size(int64_t fd)
{
    if (S(339, (uint64_t)fd, sc_at(0x3e000), 0, 0) != 0)
        return -1;
    int64_t size;
    sc_get(&size, 0x3e000 + 96, 8);
    return size;
}

static uint32_t sc_mode(const char *path)
{
    if (S(338, sc_str(0x3f000, path), sc_at(0x3e000), 0, 0) != 0)
        return 0;
    uint16_t mode;
    sc_get(&mode, 0x3e000 + 4, 2);
    return mode;
}

static void case_fds(void)
{
    sc_line("dup bad %lld", (long long)S(41, 1234, 0, 0, 0));
    int64_t fd = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0644);
    sc_line("open %lld", (long long)fd);
    int64_t d = S(41, (uint64_t)fd, 0, 0, 0);
    sc_line("dup %lld", (long long)d);
    sc_line("dup2 %lld", (long long)S(90, (uint64_t)fd, 20, 0, 0));
    sc_line("dup2 same %lld", (long long)S(90, (uint64_t)fd, (uint64_t)fd, 0, 0));
    sc_line("dup2 far %lld", (long long)S(90, (uint64_t)fd, 100000, 0, 0));
    sc_line("dup2 bad %lld", (long long)S(90, 999, 7, 0, 0));
    sc_put(0, "abcdef", 6);
    sc_line("write %lld", (long long)S(4, (uint64_t)fd, sc_at(0), 6, 0));
    sc_line("shared offset %lld %lld", (long long)S(199, (uint64_t)d, 0, 1, 0), (long long)S(199, 20, 0, 1, 0));
    sc_line("dup2 over %lld", (long long)S(90, (uint64_t)d, 20, 0, 0));
    sc_line("close %lld %lld %lld", (long long)S(6, 20, 0, 0, 0), (long long)S(6, (uint64_t)d, 0, 0, 0),
            (long long)S(6, 20, 0, 0, 0));
    uint64_t old[2];
    sc_line("getrlimit %lld", (long long)S(194, 8, sc_at(0x100), 0, 0));
    sc_get(old, 0x100, 16);
    uint64_t lim[2] = { 64, old[1] };
    sc_put(0x110, lim, 16);
    sc_line("setrlimit 64 %lld", (long long)S(195, 8, sc_at(0x110), 0, 0));
    sc_line("getdtablesize %lld", (long long)S(89, 0, 0, 0, 0));
    sc_line("dup2 at limit %lld below %lld", (long long)S(90, (uint64_t)fd, 64, 0, 0), (long long)S(90, (uint64_t)fd, 63, 0, 0));
    S(6, 63, 0, 0, 0);
    lim[0] = (uint64_t)fd + 2;
    sc_put(0x110, lim, 16);
    sc_line("setrlimit small %lld", (long long)S(195, 8, sc_at(0x110), 0, 0));
    int64_t e = S(41, (uint64_t)fd, 0, 0, 0);
    sc_line("dup to fill %lld", (long long)(e - fd));
    sc_line("dup past %lld", (long long)S(41, (uint64_t)fd, 0, 0, 0));
    sc_line("pipe past %lld", (long long)S(42, 0, 0, 0, 0));
    S(6, (uint64_t)e, 0, 0, 0);
    sc_put(0x110, old, 16);
    sc_line("restore %lld", (long long)S(195, 8, sc_at(0x110), 0, 0));
    S(6, (uint64_t)fd, 0, 0, 0);
}

static void case_pipe(void)
{
    int64_t r = S(42, 0, 0, 0, 0);
    int64_t w = (int64_t)sc_r1;
    sc_line("pipe %lld %lld", (long long)(r >= 3), (long long)(w - r));
    sc_put(0x1000, "hello world", 11);
    uint64_t iov[6] = { sc_at(0x1000), 5, sc_at(0x1005), 0, sc_at(0x1005), 6 };
    sc_put(0x100, iov, sizeof iov);
    sc_line("writev %lld", (long long)S(121, (uint64_t)w, sc_at(0x100), 3, 0));
    uint64_t riov[4] = { sc_at(0x2000), 3, sc_at(0x2010), 20 };
    sc_put(0x200, riov, sizeof riov);
    sc_line("readv %lld", (long long)S(120, (uint64_t)r, sc_at(0x200), 2, 0));
    char got[32] = { 0 };
    sc_get(got, 0x2000, 3);
    sc_get(got + 3, 0x2010, 8);
    sc_line("readv bytes %.11s", got);
    sc_line("readv zero %lld big %lld", (long long)S(120, (uint64_t)r, sc_at(0x200), 0, 0),
            (long long)S(120, (uint64_t)r, sc_at(0x200), 1025, 0));
    sc_line("readv bad fd %lld", (long long)S(120, 777, sc_at(0x200), 1, 0));
    sc_line("writev bad fd %lld", (long long)S(121, 777, sc_at(0x100), 1, 0));
    sc_line("fsync pipe %lld fdatasync %lld", (long long)S(95, (uint64_t)r, 0, 0, 0), (long long)S(187, (uint64_t)r, 0, 0, 0));
    sc_line("flock pipe %lld", (long long)S(131, (uint64_t)r, 2, 0, 0));
    sc_line("ftruncate pipe %lld", (long long)S(201, (uint64_t)w, 0, 0, 0));
    sc_line("fsync bad %lld", (long long)S(95, 777, 0, 0, 0));
    sc_line("close %lld %lld", (long long)S(6, (uint64_t)r, 0, 0, 0), (long long)S(6, (uint64_t)w, 0, 0, 0));
}

static void case_files(void)
{
    int64_t fd = sc_open("t", SC_O_CREAT | SC_O_RDWR, 0666);
    sc_line("mode %o", sc_mode("t"));
    sc_line("ftruncate %lld size %lld", (long long)S(201, (uint64_t)fd, 100, 0, 0), (long long)sc_size(fd));
    sc_line("truncate %lld size %lld", (long long)S(200, sc_str(0x100, "t"), 7, 0, 0), (long long)sc_size(fd));
    sc_line("truncate neg %lld ftruncate neg %lld", (long long)S(200, sc_str(0x100, "t"), (uint64_t)-1, 0, 0),
            (long long)S(201, (uint64_t)fd, (uint64_t)-1, 0, 0));
    sc_line("truncate missing %lld", (long long)S(200, sc_str(0x100, "nope"), 0, 0, 0));
    sc_line("ftruncate bad %lld", (long long)S(201, 777, 0, 0, 0));
    int64_t ro = sc_open("t", SC_O_RDONLY, 0);
    sc_line("ftruncate rdonly %lld", (long long)S(201, (uint64_t)ro, 0, 0, 0));
    sc_line("fsync %lld fdatasync %lld", (long long)S(95, (uint64_t)fd, 0, 0, 0), (long long)S(187, (uint64_t)ro, 0, 0, 0));
    sc_line("flock ex nb %lld", (long long)S(131, (uint64_t)fd, 2 | 4, 0, 0));
    sc_line("flock other %lld", (long long)S(131, (uint64_t)ro, 1 | 4, 0, 0));
    sc_line("flock none %lld", (long long)S(131, (uint64_t)fd, 0, 0, 0));
    sc_line("flock nb only %lld", (long long)S(131, (uint64_t)fd, 4, 0, 0));
    sc_line("flock un %lld", (long long)S(131, (uint64_t)fd, 8, 0, 0));
    sc_line("flock other sh %lld", (long long)S(131, (uint64_t)ro, 1 | 4, 0, 0));
    sc_line("flock un sh %lld", (long long)S(131, (uint64_t)ro, 8 | 1, 0, 0));
    sc_line("flock bad %lld", (long long)S(131, 777, 2, 0, 0));
    sc_line("umask %llo", (long long)S(60, 077, 0, 0, 0));
    int64_t u = sc_open("u", SC_O_CREAT | SC_O_RDWR, 0666);
    sc_line("umask again %llo", (long long)S(60, 0x7fff022, 0, 0, 0));
    sc_line("mode under 077 %o", sc_mode("u"));
    sc_line("umask now %llo", (long long)S(60, 022, 0, 0, 0));
    sc_line("sync %lld", (long long)S(36, 0, 0, 0, 0));
    S(6, (uint64_t)u, 0, 0, 0);
    S(6, (uint64_t)ro, 0, 0, 0);
    S(6, (uint64_t)fd, 0, 0, 0);
}

static void case_proc(void)
{
    int64_t g = S(81, 0, 0, 0, 0);
    sc_line("getpgrp is getpgid %d", g == S(151, 0, 0, 0, 0));
    sc_line("getpgid missing %lld", (long long)S(151, 0x7ffffff0, 0, 0, 0));
    int64_t neg = S(82, 0, (uint64_t)-1, 0, 0);
    sc_line("setpgid neg refused %d", neg == -SC_EPERM || neg == -SC_EINVAL);
    sc_line("setpgid missing %lld", (long long)S(82, 0x7ffffff0, 0, 0, 0));
    int64_t s = S(147, 0, 0, 0, 0);
    sc_line("setsid refused or leads %d", s == -SC_EPERM || s == S(20, 0, 0, 0, 0));
    int64_t n = S(100, 0, 0, 0, 0);
    sc_line("getpriority in range %d", n >= -20 && n <= 20);
    sc_line("setpriority same %lld", (long long)S(96, 0, 0, (uint64_t)n, 0));
    int64_t up = S(96, 0, 0, (uint64_t)(n - 1), 0);
    int64_t uid = S(25, 0, 0, 0, 0);
    sc_line("setpriority raise refused %d", uid == 0 ? up == 0 : up == -SC_EACCES);
    S(96, 0, 0, (uint64_t)n, 0);
    sc_line("getpriority who big %lld which bad %lld", (long long)S(100, 0, 0x80000000ull, 0, 0), (long long)S(100, 99, 0, 0, 0));
    sc_line("thread bg %lld", (long long)S(100, 3, 0, 0, 0));
    sc_line("thread bg set %lld get %lld", (long long)S(96, 3, 0, 0x1000, 0), (long long)S(100, 3, 0, 0, 0));
    sc_line("thread bg clear %lld get %lld", (long long)S(96, 3, 0, 0, 0), (long long)S(100, 3, 0, 0, 0));
    sc_line("thread who %lld", (long long)S(100, 3, 5, 0, 0));
    sc_line("process bg %lld", (long long)S(100, 4, 0, 0, 0));
    sc_line("process missing %lld", (long long)S(100, 4, 0x7ffffff0, 0, 0));
    sc_line("getrusage %lld", (long long)S(117, 0, sc_at(0x100), 0, 0));
    int64_t t[4];
    sc_get(&t[0], 0x100, 8);
    int32_t us;
    sc_get(&us, 0x108, 4);
    sc_line("rusage sane %d", t[0] >= 0 && us >= 0 && us < 1000000);
    sc_line("getrusage children %lld bad %lld", (long long)S(117, (uint64_t)-1, sc_at(0x100), 0, 0),
            (long long)S(117, 5, sc_at(0x100), 0, 0));
    sc_line("getrlimit bad %lld posix %lld", (long long)S(194, 9, sc_at(0x100), 0, 0), (long long)S(194, 0x1008, sc_at(0x100), 0, 0));
    uint64_t lim[2] = { 10, 5 };
    sc_put(0x200, lim, 16);
    sc_line("setrlimit soft above hard %lld bad %lld", (long long)S(195, 4, sc_at(0x200), 0, 0), (long long)S(195, 9, sc_at(0x200), 0, 0));
    lim[0] = 0;
    lim[1] = 0;
    sc_put(0x200, lim, 16);
    sc_line("core zero %lld", (long long)S(195, 4, sc_at(0x200), 0, 0));
    lim[1] = 4096;
    sc_put(0x200, lim, 16);
    int64_t e = S(195, 4, sc_at(0x200), 0, 0);
    sc_line("core raise refused %d", uid == 0 ? e == 0 : e == -SC_EPERM);
    S(194, 4, sc_at(0x200), 0, 0);
    sc_get(lim, 0x200, 16);
    sc_line("core now %llu %llu", (unsigned long long)lim[0], (unsigned long long)(uid == 0 ? 0 : lim[1]));
    int64_t ng = S(79, 0, 0, 0, 0);
    sc_line("getgroups count %d", ng >= 1 && ng <= 16);
    sc_line("getgroups all %d", S(79, (uint64_t)ng, sc_at(0x300), 0, 0) == ng);
    sc_line("getgroups short %d", ng == 1 || S(79, (uint64_t)(ng - 1), sc_at(0x300), 0, 0) == -SC_EINVAL);
    sc_put(0x400, "########", 8);
    sc_line("getlogin %lld", (long long)S(49, sc_at(0x400), 2, 0, 0));
    char b[8];
    sc_get(b, 0x400, 8);
    sc_line("getlogin short keeps %.6s", b + 2);
    sc_line("getlogin long %lld", (long long)S(49, sc_at(0x400), 1000, 0, 0));
}

static int64_t S6(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    const uint64_t a[6] = { a0, a1, a2, a3, a4, a5 };
    sc_r1 = 0;
    return sc_sys(nr, a, &sc_r1);
}

static void case_cred(void)
{
    uint64_t uid = (uint64_t)S(24, 0, 0, 0, 0), euid = (uint64_t)S(25, 0, 0, 0, 0);
    uint64_t gid = (uint64_t)S(47, 0, 0, 0, 0), egid = (uint64_t)S(43, 0, 0, 0, 0);
    bool root = euid == 0;
    sc_line("setuid self %lld seteuid self %lld", (long long)S(23, uid, 0, 0, 0), (long long)S(183, euid, 0, 0, 0));
    sc_line("setgid self %lld setegid self %lld", (long long)S(181, gid, 0, 0, 0), (long long)S(182, egid, 0, 0, 0));
    sc_line("setreuid keep %lld same %lld", (long long)S(126, 0xffffffffu, 0xffffffffu, 0, 0), (long long)S(126, uid, euid, 0, 0));
    sc_line("setregid keep %lld same %lld", (long long)S(127, 0xffffffffu, 0xffffffffu, 0, 0), (long long)S(127, gid, egid, 0, 0));
    sc_line("ids kept %d", (uint64_t)S(24, 0, 0, 0, 0) == uid && (uint64_t)S(25, 0, 0, 0, 0) == euid &&
                               (uint64_t)S(47, 0, 0, 0, 0) == gid && (uint64_t)S(43, 0, 0, 0, 0) == egid);
    sc_line("setuid other %d", root || S(23, 12345, 0, 0, 0) == -SC_EPERM);
    sc_line("seteuid other %d", root || S(183, 12345, 0, 0, 0) == -SC_EPERM);
    sc_line("setgid other %d", root || S(181, 12345, 0, 0, 0) == -SC_EPERM);
    sc_line("setegid other %d", root || S(182, 12345, 0, 0, 0) == -SC_EPERM);
    sc_line("setreuid other %d", root || S(126, 12345, 0xffffffffu, 0, 0) == -SC_EPERM);
    sc_line("setregid other %d", root || S(127, 0xffffffffu, 12345, 0, 0) == -SC_EPERM);
    uint32_t g[2] = { (uint32_t)gid, (uint32_t)gid };
    sc_put(0x100, g, sizeof g);
    sc_line("setgroups too many %lld", (long long)S(80, 17, sc_at(0x100), 0, 0));
    sc_line("initgroups too many %lld", (long long)S(243, 100, sc_at(0x100), uid, 0));
    sc_line("setgroups %d", root || S(80, 1, sc_at(0x100), 0, 0) == -SC_EPERM);
    sc_line("initgroups %d", root || S(243, 1, sc_at(0x100), uid, 0) == -SC_EPERM);
    sc_line("setlogin %d", root || S(50, sc_str(0x200, "nobody"), 0, 0, 0) == -SC_EPERM);
    sc_line("chroot %d", root || S(61, sc_str(0x200, "/"), 0, 0, 0) == -SC_EPERM);
    sc_line("chroot missing %d", root || S(61, sc_str(0x200, "/nonexistent-relift"), 0, 0, 0) == -SC_EPERM);
    sc_line("setprivexec %lld %lld %lld", (long long)S(152, 0, 0, 0, 0), (long long)S(152, 7, 0, 0, 0), (long long)S(152, 0, 0, 0, 0));
    int64_t ts[2] = { 1, 0 };
    sc_put(0x300, ts, sizeof ts);
    sc_put(0x400, "################", 16);
    int64_t u = S(142, sc_at(0x400), sc_at(0x300), 0, 0);
    uint8_t b[16];
    sc_get(b, 0x400, 16);
    int set = 0;
    for (int i = 0; i < 16; i++)
        set |= b[i] != '#';
    sc_line("gethostuuid %lld filled %d", (long long)u, set);
    sc_line("gethostuuid no timeout %lld", (long long)S(142, sc_at(0x400), 0, 0, 0));
}

static void case_sys(void)
{
    bool root = S(25, 0, 0, 0, 0) == 0;
    sc_line("swapon %lld", (long long)S(85, 0, 0, 0, 0));
    sc_line("reboot %d", root || S(55, 0, 0, 0, 0) == -SC_EPERM);
    sc_line("acct %d", root || S(51, 0, 0, 0, 0) == -SC_EPERM);
    sc_line("nfssvc %d getfh %d fhopen %d", root || S(155, 0, 0, 0, 0) == -SC_EPERM,
            root || S(161, sc_str(0x100, "."), sc_at(0x200), 0, 0) == -SC_EPERM, root || S(248, sc_at(0x200), 0, 0, 0) == -SC_EPERM);
    sc_line("oslog_coproc_reg %lld oslog_coproc %lld panic_with_data %lld", (long long)S(67, 0, 0, 0, 0), (long long)S(68, 0, 0, 0, 0),
            (long long)S6(185, 0, 0, 0, 0, 0, 0));
    int64_t tv[2] = { 0, 0 };
    sc_put(0x300, tv, sizeof tv);
    sc_line("settimeofday %d", root || S(122, sc_at(0x300), 0, 0, 0) == -SC_EPERM);
    sc_line("adjtime %d", root || S(140, sc_at(0x300), 0, 0, 0) == -SC_EPERM);
    sc_line("unmount missing %lld", (long long)S(159, sc_str(0x100, "nonexistent"), 0, 0, 0));
    sc_line("unmount not a mount %lld", (long long)S(159, sc_str(0x100, "."), 0, 0, 0));
    sc_line("unmount root %d", root || S(159, sc_str(0x100, "/"), 0, 0, 0) == -SC_EPERM);
    sc_line("funmount bad %lld", (long long)S(164, 999, 0, 0, 0));
    int64_t fd = S(5, sc_str(0x100, "."), 0x100000, 0, 0);
    sc_line("funmount not a mount %lld", (long long)S(164, (uint64_t)fd, 0, 0, 0));
    S(6, (uint64_t)fd, 0, 0, 0);
    int64_t p = S(42, 0, 0, 0, 0);
    sc_line("funmount pipe %lld", (long long)S(164, (uint64_t)p, 0, 0, 0));
    S(6, (uint64_t)p, 0, 0, 0);
    S(6, sc_r1, 0, 0, 0);
    sc_line("mount missing %lld", (long long)S(167, sc_str(0x100, "apfs"), sc_str(0x200, "nonexistent"), 0, 0));
    sc_line("mount unknown type %lld", (long long)S(167, sc_str(0x100, "nofs"), sc_str(0x200, "."), 0, 0));
    sc_line("mount long type %lld", (long long)S(167, sc_str(0x100, "abcdefghijklmnopq"), sc_str(0x200, "."), 0, 0));
    S(5, sc_str(0x100, "file"), SC_O_CREAT | SC_O_RDWR, 0644, 0);
    sc_line("mount on a file %lld", (long long)S(167, sc_str(0x100, "apfs"), sc_str(0x200, "file"), 0, 0));
    sc_line("mount apfs without arguments %lld", (long long)S(167, sc_str(0x100, "apfs"), sc_str(0x200, "."), 0, 0));
    sc_line("mount nullfs %d", root || S(167, sc_str(0x100, "nullfs"), sc_str(0x200, "."), 0, sc_at(0x300)) == -SC_EPERM);
    sc_line("quotactl %lld missing %lld", (long long)S(165, sc_str(0x100, "."), 0, 0, 0),
            (long long)S(165, sc_str(0x100, "nonexistent"), 0, 0, 0));
    sc_line("ptrace deny %lld trace_me %lld sigexc %lld", (long long)S(26, 31, 0, 0, 0), (long long)S(26, 0, 0, 0, 0),
            (long long)S(26, 12, 0, 0, 0));
    sc_line("ptrace init %lld missing %lld", (long long)S(26, 10, 1, 0, 0), (long long)S(26, 10, 0x7ffffff0, 0, 0));
    sc_line("ptrace quota %d", root || S(26, 30, 0, 0, 0) == -SC_EPERM);
    sc_line("typefilter null %lld %lld", (long long)S(177, 0, sc_at(0x100), 0, 0), (long long)S(177, sc_at(0x100), 0, 0, 0));
    sc_line("typefilter %lld", (long long)S(177, sc_at(0x500), sc_at(0x508), 0, 0));
    sc_line("kdebug_trace %lld trace64 %lld string %lld", (long long)S6(180, 0x12340000, 1, 2, 3, 4, 0),
            (long long)S6(179, 0x12340000, 1, 2, 3, 4, 0), (long long)S(178, 0x12340000, 0, sc_str(0x100, "x"), 0));
    sc_put(0x600, "################################################################", 64);
    sc_line("selfcounts bad %lld", (long long)S(186, 0, sc_at(0x600), 16, 0));
    sc_line("selfcounts cpi %lld short %lld", (long long)S(186, 1, sc_at(0x600), 16, 0), (long long)S(186, 1, sc_at(0x600), 8, 0));
    sc_put(0x600, "################################################################", 64);
    sc_line("selfcounts time %lld", (long long)S(186, 3, sc_at(0x600), 64, 0));
    char tail[33] = { 0 };
    sc_get(tail, 0x600 + 32, 32);
    sc_line("selfcounts time wrote 32: %.32s", tail);
    sc_line("selfcounts kinds 7 %lld", (long long)S(186, 7, sc_at(0x600), 16, 0));
}

static uint64_t rd64(size_t off)
{
    uint64_t v = 0;
    sc_get(&v, off, 8);
    return v;
}

static uint32_t rd32(size_t off)
{
    uint32_t v = 0;
    sc_get(&v, off, 4);
    return v;
}

static uint16_t rd16(size_t off)
{
    uint16_t v = 0;
    sc_get(&v, off, 2);
    return v;
}

static void case_oldfs(void)
{
    int64_t fd = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0640);
    sc_put(0x100, "0123456789", 10);
    S(4, (uint64_t)fd, sc_at(0x100), 10, 0);
    uint64_t name = sc_str(0x200, "f");
    sc_line("stat %lld stat64 %lld", (long long)S(188, name, sc_at(0x1000), 0, 0), (long long)S(338, name, sc_at(0x2000), 0, 0));
    int same = rd32(0x1000) == rd32(0x2000) && rd32(0x1004) == (uint32_t)rd64(0x2008) && rd16(0x1008) == rd16(0x2004) &&
               rd16(0x100a) == rd16(0x2006) && rd32(0x100c) == rd32(0x2010) && rd32(0x1010) == rd32(0x2014) &&
               rd64(0x1018) == rd64(0x2020) && rd64(0x1028) == rd64(0x2030) && rd64(0x1038) == rd64(0x2040) &&
               rd64(0x1048) == rd64(0x2060) && rd64(0x1050) == rd64(0x2068) && rd32(0x1058) == rd32(0x2070);
    sc_line("old stat agrees %d mode %o size %llu", same, rd16(0x1008), (unsigned long long)rd64(0x1048));
    sc_line("fstat %lld size %llu", (long long)S(189, (uint64_t)fd, sc_at(0x1000), 0, 0), (unsigned long long)rd64(0x1048));
    sc_line("fstat bad %lld", (long long)S(189, 999, sc_at(0x1000), 0, 0));
    sc_symlink("f", "l");
    sc_line("lstat %lld type %o", (long long)S(190, sc_str(0x200, "l"), sc_at(0x1000), 0, 0), rd16(0x1008) & 0170000);
    sc_line("stat link %lld mode %o", (long long)S(188, sc_str(0x200, "l"), sc_at(0x1000), 0, 0), rd16(0x1008));
    sc_line("stat missing %lld", (long long)S(188, sc_str(0x200, "nope"), sc_at(0x1000), 0, 0));
    sc_put(0x3000, "\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5\xa5", 48);
    sc_line("statfs %lld fstatfs64 %lld", (long long)S(157, sc_str(0x200, "."), sc_at(0x3000 - 300), 0, 0),
            (long long)S(346, (uint64_t)fd, sc_at(0x4000), 0, 0));
    size_t o = 0x3000 - 300;
    char t1[16] = { 0 }, t2[16] = { 0 }, m1[90] = { 0 }, m2[90] = { 0 };
    sc_get(t1, o + 104, 15);
    sc_get(t2, 0x4000 + 72, 15);
    sc_get(m1, o + 119, 89);
    sc_get(m2, 0x4000 + 88, 89);
    sc_line("statfs agrees %d %d %d %d %d", rd64(o + 8) == rd32(0x4000), rd64(o + 24) == rd64(0x4008),
            rd64(o + 64) == rd64(0x4030), strcmp(t1, t2) == 0, strcmp(m1, m2) == 0);
    sc_line("statfs leaves the tail %d", rd32(0x3000) == 0xa5a5a5a5u);
    sc_line("fstatfs %lld same %d", (long long)S(158, (uint64_t)fd, sc_at(0x5000), 0, 0), rd64(0x5000 + 24) == rd64(o + 24));
    sc_line("fstatfs bad %lld statfs missing %lld", (long long)S(158, 999, sc_at(0x5000), 0, 0),
            (long long)S(157, sc_str(0x200, "nope"), sc_at(0x5000), 0, 0));
    int64_t n = S(18, 0, 0, 1, 0), n64 = S(347, 0, 0, 1, 0);
    sc_line("getfsstat count agrees %d", n >= 1 && n == n64);
    sc_line("getfsstat one %lld", (long long)S(18, sc_at(0x6000), 336, 1, 0));
    sc_line("getfsstat short %lld", (long long)S(18, sc_at(0x6000), 335, 1, 0));
    int64_t pr = S(42, 0, 0, 0, 0);
    int64_t pw = (int64_t)sc_r1;
    sc_line("fpathconf pipe %lld %lld", (long long)S(192, (uint64_t)pr, 6, 0, 0), (long long)S(192, (uint64_t)pr, 4, 0, 0));
    S(6, (uint64_t)pr, 0, 0, 0);
    S(6, (uint64_t)pw, 0, 0, 0);
    static const int names[] = { 0, 2, 3, 5, 6, 7, 8, 9, 13, 14, 15, 16, 17, 19, 20, 21, 22, 23, 24, 25, 28, 99 };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        sc_line("pathconf %d %lld fpathconf %lld", names[i], (long long)S(191, sc_str(0x200, "."), (uint64_t)names[i], 0, 0),
                (long long)S(192, (uint64_t)fd, (uint64_t)names[i], 0, 0));
    sc_line("pathconf name max %d link max %d", S(191, sc_str(0x200, "."), 4, 0, 0) >= 255, S(191, sc_str(0x200, "."), 1, 0, 0) >= 1);
    sc_line("pathconf missing %lld fpathconf bad %lld", (long long)S(191, sc_str(0x200, "nope"), 4, 0, 0),
            (long long)S(192, 999, 4, 0, 0));
    S(6, (uint64_t)fd, 0, 0, 0);
}

static void case_olddir(void)
{
    sc_mkdir("d");
    S(6, (uint64_t)S(5, sc_str(0x200, "d/alpha"), SC_O_CREAT | SC_O_RDWR, 0644, 0), 0, 0, 0);
    sc_mkdir("d/beta");
    int64_t d = S(5, sc_str(0x200, "d"), 0x100000, 0, 0);
    int64_t base = 77;
    sc_put(0x100, &base, 8);
    int64_t n = S(196, (uint64_t)d, sc_at(0x1000), 4096, sc_at(0x100));
    sc_line("getdirentries %d base %lld", n > 0, (long long)(int64_t)rd64(0x100));
    int seen = 0, good = 1;
    for (int64_t at = 0; at < n;) {
        uint16_t rec = rd16(0x1000 + (size_t)at + 4);
        uint8_t type = 0, nl = 0;
        sc_get(&type, 0x1000 + (size_t)at + 6, 1);
        sc_get(&nl, 0x1000 + (size_t)at + 7, 1);
        char nm[256] = { 0 };
        sc_get(nm, 0x1000 + (size_t)at + 8, nl);
        good &= rec == ((8 + nl + 1 + 3) & ~3) && rd32(0x1000 + (size_t)at) != 0;
        if (!strcmp(nm, "alpha"))
            seen |= type == 8 ? 1 : 16;
        else if (!strcmp(nm, "beta"))
            seen |= type == 4 ? 2 : 16;
        else if (!strcmp(nm, "."))
            seen |= type == 4 ? 4 : 16;
        else if (!strcmp(nm, ".."))
            seen |= type == 4 ? 8 : 16;
        else
            seen |= 32;
        at += rec ? rec : n;
    }
    sc_line("entries %d records %d", seen, good);
    sc_line("again %lld", (long long)S(196, (uint64_t)d, sc_at(0x1000), 4096, sc_at(0x100)));
    sc_line("tiny %lld", (long long)S(199, (uint64_t)d, 0, 0, 0) >= 0 ? (long long)S(196, (uint64_t)d, sc_at(0x1000), 8, sc_at(0x100)) : -1);
    int64_t fd = S(5, sc_str(0x200, "d/alpha"), 0, 0, 0);
    sc_line("on a file %lld bad %lld", (long long)S(196, (uint64_t)fd, sc_at(0x1000), 4096, sc_at(0x100)),
            (long long)S(196, 999, sc_at(0x1000), 4096, sc_at(0x100)));
    S(6, (uint64_t)fd, 0, 0, 0);
    S(6, (uint64_t)d, 0, 0, 0);
}

static void case_mem(void)
{
    uint64_t pg = 0, want = 8;
    sc_put(0x108, &want, 8);
    S6(274, sc_str(0x120, "hw.pagesize"), 11, sc_at(0x110), sc_at(0x108), 0, 0);
    sc_get(&pg, 0x110, 8);
    uint64_t m = (uint64_t)S6(197, 0, pg * 4, 3, 0x1002, (uint64_t)-1, 0);
    sc_line("page %d mmap %d", pg == 4096 || pg == 16384, m != 0 && (m & (pg - 1)) == 0);
    sc_line("mincore vec null %lld", (long long)S(78, m, pg * 4, 0, 0));
    sc_line("mincore empty %lld", (long long)S(78, m, 0, sc_at(0x300), 0));
    sc_line("munmap unaligned %lld empty %lld wrap %lld", (long long)S(73, m + 1, pg, 0, 0), (long long)S(73, m, 0, 0, 0),
            (long long)S(73, (uint64_t)-4096, pg, 0, 0));
    sc_line("munmap last %lld again %lld", (long long)S(73, m + pg * 3, pg, 0, 0), (long long)S(73, m + pg * 3, pg, 0, 0));
    sc_put(0x300, "\xee\xee\xee\xee\xee", 5);
    sc_line("mincore %lld", (long long)S(78, m, pg * 4, sc_at(0x300), 0));
    uint8_t v[5];
    sc_get(v, 0x300, 5);
    sc_line("mincore anonymous %x %x %x last %x past %x", v[0] & 0x80, v[1] & 0x80, v[2] & 0x80, v[3], v[4]);
    sc_line("mincore unaligned %lld unmapped %lld", (long long)S(78, m + 1, pg, sc_at(0x300), 0), (long long)S(78, 0x10, pg, sc_at(0x300), 0));
    sc_get(v, 0x300, 1);
    sc_line("mincore unmapped byte %x", v[0]);
    sc_line("msync %lld %lld %lld both %lld", (long long)S(65, m, pg, 0, 0), (long long)S(65, m, pg, 1, 0), (long long)S(65, m, pg, 0x10, 0),
            (long long)S(65, m, pg, 0x11, 0));
    sc_line("msync unaligned %lld hole %lld empty %lld", (long long)S(65, m + 1, pg, 0, 0), (long long)S(65, m, pg * 4, 0, 0),
            (long long)S(65, m, 0, 0, 0));
    sc_line("msync flags %lld %lld %lld %lld", (long long)S(65, m, pg, 0x100, 0), (long long)S(65, m, pg, 2, 0), (long long)S(65, m, pg, 4, 0),
            (long long)S(65, m, pg, 8, 0));
    sc_line("mlock %lld munlock %lld unaligned %lld empty %lld", (long long)S(203, m, pg, 0, 0), (long long)S(204, m, pg, 0, 0),
            (long long)S(203, m + 1, pg, 0, 0), (long long)S(203, m, 0, 0, 0));
    sc_line("mlock hole %lld munlock hole %lld", (long long)S(203, m, pg * 4, 0, 0), (long long)S(204, m, pg * 4, 0, 0));
    S(204, m, pg * 3, 0, 0);
    for (int b = 0; b < 10; b++)
        sc_line("madvise %d %lld", b, (long long)S(75, m, pg, (uint64_t)b, 0));
    sc_line("madvise pageout %lld bad %lld", (long long)S(75, m, pg, 10, 0), (long long)S(75, m, pg, 12, 0));
    sc_line("madvise unaligned %lld hole %lld empty %lld", (long long)S(75, m + 1, pg, 0, 0), (long long)S(75, m, pg * 4, 0, 0),
            (long long)S(75, m, 0, 0, 0));
    int64_t z = S(75, m, pg, 11, 0);
    sc_line("madvise zero answered %d", z == 0 || z == -SC_ENOTSUP);
    sc_line("munmap all %lld", (long long)S(73, m, pg * 3, 0, 0));
    sc_line("msync gone %lld", (long long)S(65, m, pg, 0, 0));
}

static void case_xattr(void)
{
    int64_t fd = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0644);
    sc_symlink("f", "l");
    uint64_t f = sc_str(0x100, "f"), l = sc_str(0x110, "l"), nope = sc_str(0x120, "nope");
    uint64_t a = sc_str(0x200, "user.a"), b = sc_str(0x210, "user.b"), c = sc_str(0x220, "user.c"), d = sc_str(0x230, "user.d");
    uint64_t zz = sc_str(0x240, "user.zz"), s = sc_str(0x250, "user.s"), empty = sc_str(0x260, "");
    uint64_t rf = sc_str(0x270, "com.apple.ResourceFork"), fi = sc_str(0x2a0, "com.apple.FinderInfo");
    char big[200];
    memset(big, 'a', 199);
    big[199] = 0;
    uint64_t longn = sc_str(0x300, big);
    uint64_t hello = sc_str(0x400, "hello"), y = sc_str(0x410, "y"), x = sc_str(0x420, "x"), dd = sc_str(0x430, "dd");
    uint64_t buf = sc_at(0x1000);
    sc_line("set %lld create dup %lld replace missing %lld", (long long)S6(236, f, a, hello, 5, 0, 0), (long long)S6(236, f, a, x, 1, 0, 2),
            (long long)S6(236, f, b, y, 1, 0, 4));
    sc_line("replace %lld create %lld empty name %lld", (long long)S6(236, f, a, y, 1, 0, 4), (long long)S6(236, f, c, y, 1, 0, 2),
            (long long)S6(236, f, empty, y, 1, 0, 0));
    sc_line("both %lld nosecurity %lld nodefault %lld", (long long)S6(236, f, a, y, 1, 0, 6), (long long)S6(236, f, a, y, 1, 0, 8),
            (long long)S6(236, f, a, y, 1, 0, 0x10));
    sc_line("get %lld size %lld short %lld", (long long)S6(234, f, a, buf, 256, 0, 0), (long long)S6(234, f, a, 0, 0, 0, 0),
            (long long)S6(234, f, a, buf, 0, 0, 0));
    char got[8] = { 0 };
    sc_get(got, 0x1000, 1);
    sc_line("value %s", got);
    sc_line("missing attr %lld path %lld position %lld", (long long)S6(234, f, zz, buf, 256, 0, 0), (long long)S6(234, nope, a, buf, 256, 0, 0),
            (long long)S6(234, f, a, buf, 256, 1, 0));
    sc_line("fset %lld fget %lld bad fd %lld", (long long)S6(237, (uint64_t)fd, d, dd, 2, 0, 0), (long long)S6(235, (uint64_t)fd, d, buf, 256, 0, 0),
            (long long)S6(235, 99, d, buf, 256, 0, 0));
    sc_put(0x1000, "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 32);
    int64_t n = S6(240, f, buf, 256, 0, 0, 0);
    char names[64] = { 0 };
    sc_get(names, 0x1000, n > 0 && n < 64 ? (size_t)n : 0);
    int has = 0;
    for (int64_t i = 0; i < n;) {
        const char *nm = names + i;
        has |= !strcmp(nm, "user.a") ? 1 : !strcmp(nm, "user.c") ? 2 : !strcmp(nm, "user.d") ? 4 : 8;
        i += (int64_t)strlen(nm) + 1;
    }
    sc_line("list %lld names %d size %lld short %lld", (long long)n, has, (long long)S6(240, f, 0, 0, 0, 0, 0), (long long)S6(240, f, buf, 3, 0, 0, 0));
    sc_line("flist %lld", (long long)S6(241, (uint64_t)fd, buf, 256, 0, 0, 0));
    sc_line("link list %lld", (long long)S6(240, l, buf, 256, 1, 0, 0));
    int64_t sl = S6(236, l, s, y, 1, 0, 1);
    sc_line("link set answered %d", sl == 0 || sl == -1 || sl == -SC_ENOTSUP);
    sc_line("remove %lld again %lld", (long long)S6(238, f, a, 0, 0, 0, 0), (long long)S6(238, f, a, 0, 0, 0, 0));
    sc_line("fremove %lld missing %lld bad %lld", (long long)S6(239, (uint64_t)fd, d, 0, 0, 0, 0), (long long)S6(239, (uint64_t)fd, zz, 0, 0, 0, 0),
            (long long)S6(239, 99, d, 0, 0, 0, 0));
    sc_line("finderinfo short %lld", (long long)S6(236, f, fi, hello, 3, 0, 0));
    sc_line("long name set %lld get %lld", (long long)S6(236, f, longn, y, 1, 0, 0), (long long)S6(234, f, longn, buf, 256, 0, 0));
    sc_line("position set %lld get %lld", (long long)S6(236, f, b, buf, 16, 7, 0), (long long)S6(234, f, c, buf, 256, 7, 0));
    sc_line("null value %lld", (long long)S6(236, f, b, 0, 4, 0, 0));
    (void)rf;
    S(6, (uint64_t)fd, 0, 0, 0);
}

static void case_fattr(void)
{
    int64_t fd = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0644);
    bool root = S(25, 0, 0, 0, 0) == 0;
    uint64_t f = sc_str(0x100, "f");
    sc_line("chflags 0 %lld fchflags 0 %lld", (long long)S(34, f, 0, 0, 0), (long long)S(35, (uint64_t)fd, 0, 0, 0));
    sc_line("chflags super %d", root || S(34, f, 0x20000, 0, 0) == -SC_EPERM);
    sc_line("fchflags super %d", root || S(35, (uint64_t)fd, 0x20000, 0, 0) == -SC_EPERM);
    sc_line("chflags missing %lld fchflags bad %lld", (long long)S(34, sc_str(0x200, "nope"), 0, 0, 0), (long long)S(35, 99, 0, 0, 0));
    int64_t tv[4] = { 1000000000, 5, 1100000000, 7 };
    sc_put(0x300, tv, sizeof tv);
    sc_line("utimes %lld", (long long)S(138, f, sc_at(0x300), 0, 0));
    S(338, f, sc_at(0x1000), 0, 0);
    sc_line("times %lld.%lld %lld.%lld", (long long)rd64(0x1000 + 32), (long long)rd64(0x1000 + 40), (long long)rd64(0x1000 + 48),
            (long long)rd64(0x1000 + 56));
    int64_t carry[4] = { 5, 2500000, 6, -1 };
    sc_put(0x300, carry, sizeof carry);
    sc_line("utimes carry %lld", (long long)S(138, f, sc_at(0x300), 0, 0));
    S(338, f, sc_at(0x1000), 0, 0);
    sc_line("carried %lld.%lld %lld.%lld", (long long)rd64(0x1000 + 32), (long long)rd64(0x1000 + 40), (long long)rd64(0x1000 + 48),
            (long long)rd64(0x1000 + 56));
    sc_put(0x300, tv, sizeof tv);
    sc_line("futimes %lld", (long long)S(139, (uint64_t)fd, sc_at(0x300), 0, 0));
    sc_line("utimes now %lld", (long long)S(138, f, 0, 0, 0));
    S(338, f, sc_at(0x1000), 0, 0);
    sc_line("now %d", (int64_t)rd64(0x1000 + 48) > 1700000000);
    sc_line("utimes missing %lld futimes bad %lld fault %lld", (long long)S(138, sc_str(0x200, "nope"), sc_at(0x300), 0, 0),
            (long long)S(139, 99, sc_at(0x300), 0, 0), (long long)S(138, f, 16, 0, 0));
    sc_line("revoke file %lld missing %lld", (long long)S(56, f, 0, 0, 0), (long long)S(56, sc_str(0x200, "nope"), 0, 0, 0));
    sc_line("revoke null %d", root || S(56, sc_str(0x200, "/dev/null"), 0, 0, 0) == -SC_EPERM);
    sc_line("undelete %lld", (long long)S(205, f, 0, 0, 0));
    S(6, (uint64_t)fd, 0, 0, 0);
}

#define SC_CASES(X) X(fds) X(pipe) X(files) X(proc) X(cred) X(sys) X(oldfs) X(olddir) X(mem) X(xattr) X(fattr)

static const struct {
    const char *name;
    void (*fn)(void);
} sc_cases[] = {
#define SC_ROW(n) { #n, case_##n },
    SC_CASES(SC_ROW)
#undef SC_ROW
};
