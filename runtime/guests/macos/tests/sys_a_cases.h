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
    for (int b = 0; b < 9; b++)
        sc_line("madvise %d %lld", b, (long long)S(75, m, pg, (uint64_t)b, 0));
    int64_t reuse = S(75, m, pg, 9, 0);
    sc_line("madvise 9 answered %d", reuse == 0 || reuse == -SC_EINVAL);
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

enum {
    SC_SOL = 0xffff,
    SC_MSG_OOB = 1,
    SC_MSG_PEEK = 2,
    SC_MSG_DONTWAIT = 0x80,
    SC_MSG_NOSIGNAL = 0x80000,
};

static uint64_t sc_sin(size_t off, uint8_t family, const uint8_t port[2])
{
    const uint8_t s[16] = { 16, family, port[0], port[1], 127, 0, 0, 1 };
    sc_put(off, s, sizeof s);
    return sc_at(off);
}

static uint64_t sc_sin6(size_t off, const uint8_t port[2])
{
    uint8_t s[28] = { 28, 30, port[0], port[1] };
    s[23] = 1;
    sc_put(off, s, sizeof s);
    return sc_at(off);
}

static uint64_t sc_sun(size_t off, const char *path)
{
    uint8_t s[106] = { 106, 1 };
    memcpy(s + 2, path, strlen(path));
    sc_put(off, s, sizeof s);
    return sc_at(off);
}

static uint32_t sc_name(uint32_t nr, int64_t fd, uint32_t len, uint8_t *sa, int64_t *rc)
{
    uint8_t fill[128];
    memset(fill, 0xee, sizeof fill);
    sc_put(0x3d010, fill, sizeof fill);
    sc_put(0x3d000, &len, 4);
    *rc = S(nr, (uint64_t)fd, sc_at(0x3d010), sc_at(0x3d000), 0);
    sc_get(&len, 0x3d000, 4);
    sc_get(sa, 0x3d010, 128);
    return len;
}

static void sc_port(int64_t fd, uint8_t port[2])
{
    uint8_t sa[128];
    int64_t rc;
    sc_name(32, fd, 128, sa, &rc);
    memcpy(port, sa + 2, 2);
}

static int64_t sc_geti(int64_t fd, uint32_t level, uint32_t name)
{
    uint32_t len = 4;
    int32_t v = -1;
    sc_put(0x3d100, &v, 4);
    sc_put(0x3d104, &len, 4);
    int64_t r = S6(118, (uint64_t)fd, level, name, sc_at(0x3d100), sc_at(0x3d104), 0);
    if (r)
        return r;
    sc_get(&v, 0x3d100, 4);
    return v;
}

static int64_t sc_seti(int64_t fd, uint32_t level, uint32_t name, int32_t v)
{
    sc_put(0x3d108, &v, 4);
    return S6(105, (uint64_t)fd, level, name, sc_at(0x3d108), 4, 0);
}

static int64_t sc_setv(int64_t fd, uint32_t level, uint32_t name, const void *v, uint32_t n)
{
    sc_put(0x3d180, v, n);
    return S6(105, (uint64_t)fd, level, name, sc_at(0x3d180), n, 0);
}

static int64_t sc_getv(int64_t fd, uint32_t level, uint32_t name, void *v, uint32_t *n)
{
    sc_put(0x3d104, n, 4);
    int64_t r = S6(118, (uint64_t)fd, level, name, sc_at(0x3d180), sc_at(0x3d104), 0);
    sc_get(n, 0x3d104, 4);
    sc_get(v, 0x3d180, *n < 64 ? *n : 64);
    return r;
}

static int64_t sc_msg(uint32_t nr, int64_t fd, uint64_t name, uint32_t namelen, uint64_t iov, uint32_t iovlen, uint64_t ctl,
                      uint32_t ctllen, uint32_t flags)
{
    uint8_t m[48] = { 0 };
    memcpy(m, &name, 8);
    memcpy(m + 8, &namelen, 4);
    memcpy(m + 16, &iov, 8);
    memcpy(m + 24, &iovlen, 4);
    memcpy(m + 32, &ctl, 8);
    memcpy(m + 40, &ctllen, 4);
    sc_put(0x3d200, m, 48);
    return S(nr, (uint64_t)fd, sc_at(0x3d200), flags, 0);
}

static void sc_msg_out(uint32_t *namelen, uint32_t *ctllen, int32_t *flags)
{
    sc_get(namelen, 0x3d208, 4);
    sc_get(ctllen, 0x3d228, 4);
    sc_get(flags, 0x3d22c, 4);
}

static uint64_t sc_iov(size_t off, size_t buf, uint64_t len)
{
    uint64_t v[2] = { sc_at(buf), len };
    sc_put(off, v, 16);
    return sc_at(off);
}

static int64_t sc_send(int64_t fd, const char *s, uint32_t flags)
{
    sc_put(0x3d300, s, strlen(s));
    return S6(133, (uint64_t)fd, sc_at(0x3d300), strlen(s), flags, 0, 0);
}

static int64_t sc_recv(int64_t fd, char *out, uint32_t n, uint32_t flags)
{
    memset(out, 0, n + 1);
    int64_t k = S6(29, (uint64_t)fd, sc_at(0x3d400), n, flags, 0, 0);
    if (k > 0)
        sc_get(out, 0x3d400, (size_t)k);
    return k;
}

static int64_t sc_poll1(int64_t fd, int16_t events, int32_t ms, int16_t *rev)
{
    uint8_t p[8];
    int32_t f = (int32_t)fd;
    int16_t z = 0;
    memcpy(p, &f, 4);
    memcpy(p + 4, &events, 2);
    memcpy(p + 6, &z, 2);
    sc_put(0x3d500, p, 8);
    int64_t r = S(230, sc_at(0x3d500), 1, (uint64_t)(int64_t)ms, 0);
    sc_get(rev, 0x3d506, 2);
    return r;
}

static void case_sock(void)
{
    int64_t uid = S(25, 0, 0, 0, 0);
    int64_t t = S(97, 2, 1, 0, 0), u = S(97, 2, 2, 0, 0);
    sc_line("socket tcp %d udp %d", t >= 3, u == t + 1);
    sc_line("type %lld %lld", (long long)sc_geti(t, SC_SOL, 0x1008), (long long)sc_geti(u, SC_SOL, 0x1008));
    sc_line("af %lld af0 %lld type %lld", (long long)S(97, 99, 1, 0, 0), (long long)S(97, 0, 1, 0, 0), (long long)S(97, 2, 99, 0, 0));
    sc_line("tcp as dgram %lld udp as stream %lld proto %lld", (long long)S(97, 2, 2, 6, 0), (long long)S(97, 2, 1, 17, 0),
            (long long)S(97, 2, 1, 200, 0));
    sc_line("unix proto %lld seqpacket %lld inet seqpacket %lld", (long long)S(97, 1, 1, 6, 0), (long long)S(97, 1, 5, 0, 0),
            (long long)S(97, 2, 5, 0, 0));
    sc_line("type flags %lld", (long long)S(97, 2, 1 | 0x800, 0, 0));
    int64_t raw = S(97, 2, 3, 1, 0);
    sc_line("raw refused %d", uid == 0 ? raw >= 0 : raw == -SC_EPERM);
    if (raw >= 0)
        S(6, (uint64_t)raw, 0, 0, 0);
    int64_t s6 = S(97, 30, 1, 0, 0), d6 = S(97, 30, 2, 0, 0);
    sc_line("inet6 %d %d types %lld %lld", s6 > u, d6 > s6, (long long)sc_geti(s6, SC_SOL, 0x1008), (long long)sc_geti(d6, SC_SOL, 0x1008));
    int64_t us = S(97, 1, 1, 0, 0), ud = S(97, 1, 2, 0, 0);
    sc_line("buffers tcp %lld %lld udp %lld %lld", (long long)sc_geti(t, SC_SOL, 0x1001), (long long)sc_geti(t, SC_SOL, 0x1002),
            (long long)sc_geti(u, SC_SOL, 0x1001), (long long)sc_geti(u, SC_SOL, 0x1002));
    sc_line("buffers unix %lld %lld dgram %lld %lld", (long long)sc_geti(us, SC_SOL, 0x1001), (long long)sc_geti(us, SC_SOL, 0x1002),
            (long long)sc_geti(ud, SC_SOL, 0x1001), (long long)sc_geti(ud, SC_SOL, 0x1002));
    sc_line("lowat unix %lld %lld dgram %lld", (long long)sc_geti(us, SC_SOL, 0x1003), (long long)sc_geti(us, SC_SOL, 0x1004),
            (long long)sc_geti(ud, SC_SOL, 0x1003));
    sc_line("lowat tcp %lld %lld udp %lld %lld", (long long)sc_geti(t, SC_SOL, 0x1003), (long long)sc_geti(t, SC_SOL, 0x1004),
            (long long)sc_geti(u, SC_SOL, 0x1003), (long long)sc_geti(u, SC_SOL, 0x1004));
    sc_line("buffers v6 %lld %lld %lld %lld", (long long)sc_geti(s6, SC_SOL, 0x1001), (long long)sc_geti(s6, SC_SOL, 0x1002),
            (long long)sc_geti(d6, SC_SOL, 0x1001), (long long)sc_geti(d6, SC_SOL, 0x1002));
    sc_line("defaults %lld %lld %lld %lld", (long long)sc_geti(t, SC_SOL, 0x1022), (long long)sc_geti(t, SC_SOL, 0x1007),
            (long long)sc_geti(t, SC_SOL, 0x20), (long long)sc_geti(t, 6, 1));
    sc_line("so ints %lld %lld %lld %lld %lld %lld", (long long)sc_geti(t, SC_SOL, 0x1116), (long long)sc_geti(t, SC_SOL, 0x1086),
            (long long)sc_geti(t, SC_SOL, 0x1100), (long long)sc_geti(t, SC_SOL, 0x1101), (long long)sc_geti(t, SC_SOL, 0x1082),
            (long long)sc_geti(t, SC_SOL, 0x1023));
    sc_line("so bools %lld %lld %lld %lld %lld %lld %lld %lld", (long long)sc_seti(t, SC_SOL, 0x400, 7), (long long)sc_geti(t, SC_SOL, 0x400),
            (long long)sc_seti(t, SC_SOL, 0x100, 1), (long long)sc_geti(t, SC_SOL, 0x100), (long long)sc_seti(t, SC_SOL, 1, 1),
            (long long)sc_geti(t, SC_SOL, 1), (long long)sc_seti(t, SC_SOL, 0x200, 1), (long long)sc_geti(t, SC_SOL, 0x200));
    sc_line("so sets %lld %lld %lld %lld", (long long)sc_seti(t, SC_SOL, 0x1116, 2), (long long)sc_geti(t, SC_SOL, 0x1116),
            (long long)sc_seti(t, SC_SOL, 0x1023, 1), (long long)sc_geti(t, SC_SOL, 0x1023));
    sc_line("tcp opts %lld %lld %lld %lld %lld %lld %lld", (long long)sc_geti(t, 6, 0x10), (long long)sc_geti(t, 6, 0x101),
            (long long)sc_geti(t, 6, 0x102), (long long)sc_geti(t, 6, 0x201), (long long)sc_geti(t, 6, 4), (long long)sc_geti(t, 6, 8),
            (long long)sc_geti(t, 6, 0x7777));
    sc_line("tcp sets %lld %lld %lld %lld %lld %lld", (long long)sc_seti(t, 6, 0x10, 60), (long long)sc_geti(t, 6, 0x10),
            (long long)sc_seti(t, 6, 4, 1), (long long)sc_geti(t, 6, 4), (long long)sc_seti(t, 6, 0x102, 3), (long long)sc_geti(t, 6, 0x102));
    sc_line("ip opts %lld %lld %lld %lld %lld %lld", (long long)sc_geti(t, 0, 3), (long long)sc_geti(t, 0, 4), (long long)sc_geti(u, 0, 10),
            (long long)sc_geti(u, 0, 11), (long long)sc_geti(u, 0, 0x7777), (long long)sc_geti(t, 41, 27));
    sc_line("ip sets %lld %lld %lld %lld", (long long)sc_seti(t, 0, 4, 33), (long long)sc_geti(t, 0, 4), (long long)sc_seti(t, 0, 3, 0x10),
            (long long)sc_geti(t, 0, 3));
    sc_line("ip6 opts %lld %lld %lld %lld %lld %lld", (long long)sc_geti(s6, 41, 4), (long long)sc_geti(d6, 41, 10), (long long)sc_geti(d6, 41, 11),
            (long long)sc_geti(s6, 41, 36), (long long)sc_geti(s6, 41, 0x7777), (long long)sc_geti(s6, 0, 4));
    sc_line("ip6 sets %lld %lld", (long long)sc_seti(s6, 41, 4, 9), (long long)sc_geti(s6, 41, 4));
    sc_line("sndbuf huge %lld lowat clamp %lld %lld", (long long)sc_seti(us, SC_SOL, 0x1001, 0x7fffffff),
            (long long)sc_seti(ud, SC_SOL, 0x1003, 100000), (long long)sc_geti(ud, SC_SOL, 0x1003));
    sc_line("numrcvpkt %lld %lld acceptconn %lld", (long long)sc_geti(us, SC_SOL, 0x1112), (long long)sc_geti(ud, SC_SOL, 0x1112),
            (long long)sc_geti(us, SC_SOL, 2));
    sc_line("unix level set %lld get %lld peerpid %lld", (long long)sc_seti(us, 0, 1, 1), (long long)sc_geti(us, 0, 99),
            (long long)sc_geti(us, 0, 2));
    S(6, (uint64_t)us, 0, 0, 0);
    S(6, (uint64_t)ud, 0, 0, 0);
    int64_t f = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0644);
    const uint8_t any[2] = { 0, 0 };
    uint64_t sa = sc_sin(0x100, 2, any);
    uint32_t four = 4;
    sc_put(0x200, &four, 4);
    sc_put(0x300, "x", 1);
    uint64_t iov = sc_iov(0x400, 0x300, 1);
    for (int pass = 0; pass < 2; pass++) {
        int64_t fd = pass ? 999 : f;
        sc_line("%s bind %lld listen %lld connect %lld accept %lld name %lld peer %lld", pass ? "badf" : "notsock",
                (long long)S(104, (uint64_t)fd, sa, 16, 0), (long long)S(106, (uint64_t)fd, 1, 0, 0),
                (long long)S(98, (uint64_t)fd, sa, 16, 0), (long long)S(30, (uint64_t)fd, 0, 0, 0),
                (long long)S(32, (uint64_t)fd, sc_at(0x210), sc_at(0x200), 0), (long long)S(31, (uint64_t)fd, sc_at(0x210), sc_at(0x200), 0));
        sc_line("%s getopt %lld setopt %lld shutdown %lld sendto %lld recvfrom %lld sendmsg %lld recvmsg %lld", pass ? "badf" : "notsock",
                (long long)sc_geti(fd, SC_SOL, 4), (long long)sc_seti(fd, SC_SOL, 4, 1), (long long)S(134, (uint64_t)fd, 1, 0, 0),
                (long long)S6(133, (uint64_t)fd, sc_at(0x300), 1, 0, 0, 0), (long long)S6(29, (uint64_t)fd, sc_at(0x300), 1, 0, 0, 0),
                (long long)sc_msg(28, fd, 0, 0, iov, 1, 0, 0, 0), (long long)sc_msg(27, fd, 0, 0, iov, 1, 0, 0, 0));
    }
    sc_line("setopt null %lld badf null %lld", (long long)S6(105, (uint64_t)t, SC_SOL, 4, 0, 4, 0), (long long)S6(105, 999, SC_SOL, 4, 0, 4, 0));
    sc_line("getopt bad len %lld name bad len %lld", (long long)S6(118, (uint64_t)t, SC_SOL, 4, sc_at(0x210), 8, 0),
            (long long)S(32, (uint64_t)t, sc_at(0x210), 8, 0));
    sc_line("accept bad len badf %lld recvfrom bad len badf %lld", (long long)S(30, 999, sc_at(0x210), 8, 0),
            (long long)S6(29, 999, sc_at(0x300), 1, 0, sc_at(0x210), 8));
    sc_line("sendmsg bad msg %lld iovlen 0 %lld 1025 %lld recvmsg iovlen 0 %lld", (long long)S(28, 999, 8, 0, 0),
            (long long)sc_msg(28, 999, 0, 0, iov, 0, 0, 0, 0), (long long)sc_msg(28, 999, 0, 0, iov, 1025, 0, 0, 0),
            (long long)sc_msg(27, 999, 0, 0, iov, 0, 0, 0, 0));
    sc_line("sendto len huge %lld", (long long)S6(133, (uint64_t)t, sc_at(0x300), 0x8000000000000000ull, 0, 0, 0));
    sc_line("close %lld %lld %lld %lld %lld", (long long)S(6, (uint64_t)t, 0, 0, 0), (long long)S(6, (uint64_t)u, 0, 0, 0),
            (long long)S(6, (uint64_t)s6, 0, 0, 0), (long long)S(6, (uint64_t)d6, 0, 0, 0), (long long)S(6, (uint64_t)f, 0, 0, 0));
}

static void case_tcp(void)
{
    const uint8_t any[2] = { 0, 0 };
    uint8_t sa[128], port[2], cport[2], got[2];
    int64_t rc;
    char buf[80];
    int64_t l = S(97, 2, 1, 0, 0);
    sc_line("socket initial flags %lld", (long long)S(92, (uint64_t)l, 1, 0, 0));
    S(92, (uint64_t)l, 2, 1, 0);
    sc_line("reuseaddr set %lld get %lld", (long long)sc_seti(l, SC_SOL, 4, 1), (long long)sc_geti(l, SC_SOL, 4));
    sc_line("bind null %lld short %lld tiny %lld long %lld 200 %lld 17 %lld", (long long)S(104, (uint64_t)l, 0, 16, 0),
            (long long)S(104, (uint64_t)l, sc_sin(0x100, 2, any), 15, 0), (long long)S(104, (uint64_t)l, sc_at(0x100), 1, 0),
            (long long)S(104, (uint64_t)l, sc_at(0x100), 300, 0), (long long)S(104, (uint64_t)l, sc_at(0x100), 200, 0),
            (long long)S(104, (uint64_t)l, sc_at(0x100), 17, 0));
    sc_line("bind family 99 %lld again %lld", (long long)S(104, (uint64_t)l, sc_sin(0x100, 99, any), 16, 0),
            (long long)S(104, (uint64_t)l, sc_sin(0x100, 2, any), 16, 0));
    uint32_t len = sc_name(32, l, 128, sa, &rc);
    sc_line("getsockname %lld len %u sa_len %u family %u addr %u.%u.%u.%u port set %d", (long long)rc, len, sa[0], sa[1], sa[4], sa[5],
            sa[6], sa[7], (sa[2] | sa[3]) != 0);
    memcpy(port, sa + 2, 2);
    len = sc_name(32, l, 4, sa, &rc);
    sc_line("getsockname short %lld len %u bytes %02x %02x %d %02x", (long long)rc, len, sa[0], sa[1], memcmp(sa + 2, port, 2) == 0, sa[4]);
    len = sc_name(32, l, 0, sa, &rc);
    sc_line("getsockname zero %lld len %u first %02x", (long long)rc, len, sa[0]);
    len = sc_name(31, l, 128, sa, &rc);
    sc_line("getpeername listener %lld len %u", (long long)rc, len);
    sc_line("listen %lld again %lld", (long long)S(106, (uint64_t)l, 5, 0, 0), (long long)S(106, (uint64_t)l, 5, 0, 0));
    int64_t c = S(97, 2, 1, 0, 0);
    sc_line("unconnected shutdown %lld send %lld recv %lld error %lld", (long long)S(134, (uint64_t)c, 1, 0, 0),
            (long long)sc_send(c, "x", SC_MSG_NOSIGNAL), (long long)sc_recv(c, buf, 1, SC_MSG_DONTWAIT), (long long)sc_geti(c, SC_SOL, 0x1007));
    sc_line("connect short %lld port0 %lld family %lld", (long long)S(98, (uint64_t)c, sc_sin(0x100, 2, port), 8, 0),
            (long long)S(98, (uint64_t)c, sc_sin(0x100, 2, any), 16, 0), (long long)S(98, (uint64_t)c, sc_sin(0x100, 99, port), 16, 0));
    sc_line("connect %lld again %lld listen %lld", (long long)S(98, (uint64_t)c, sc_sin(0x100, 2, port), 16, 0),
            (long long)S(98, (uint64_t)c, sc_sin(0x100, 2, port), 16, 0), (long long)S(106, (uint64_t)c, 1, 0, 0));
    len = sc_name(31, c, 128, sa, &rc);
    sc_line("getpeername %lld len %u family %u port match %d", (long long)rc, len, sa[1], memcmp(sa + 2, port, 2) == 0);
    sc_port(c, cport);
    len = 128;
    sc_put(0x200, &len, 4);
    int64_t a = S(30, (uint64_t)l, sc_at(0x210), sc_at(0x200), 0);
    sc_get(&len, 0x200, 4);
    sc_get(sa, 0x210, 16);
    sc_line("accept %d len %u sa_len %u family %u addr %u.%u.%u.%u port match %d", a > c, len, sa[0], sa[1], sa[4], sa[5], sa[6], sa[7],
            memcmp(sa + 2, cport, 2) == 0);
    sc_line("accepted flags %lld listener flags %lld", (long long)S(92, (uint64_t)a, 1, 0, 0),
            (long long)S(92, (uint64_t)l, 1, 0, 0));
    sc_port(a, got);
    sc_line("accepted local port match %d", memcmp(got, port, 2) == 0);
    int64_t c2 = S(97, 2, 1, 0, 0), c3 = S(97, 2, 1, 0, 0);
    S(98, (uint64_t)c2, sc_sin(0x100, 2, port), 16, 0);
    S(98, (uint64_t)c3, sc_sin(0x100, 2, port), 16, 0);
    len = 2;
    sc_put(0x200, &len, 4);
    memset(sa, 0xee, 16);
    sc_put(0x210, sa, 16);
    int64_t a2 = S(30, (uint64_t)l, sc_at(0x210), sc_at(0x200), 0);
    sc_get(&len, 0x200, 4);
    sc_get(sa, 0x210, 4);
    sc_line("accept short %d len %u bytes %02x %02x %02x", a2 > a, len, sa[0], sa[1], sa[2]);
    int64_t a3 = S(30, (uint64_t)l, 0, 0, 0);
    sc_line("accept noname %d", a3 > a2);
    sc_line("nodelay %lld %lld keepalive %lld %lld", (long long)sc_seti(c, 6, 1, 1), (long long)sc_geti(c, 6, 1),
            (long long)sc_seti(c, SC_SOL, 8, 1), (long long)sc_geti(c, SC_SOL, 8));
    sc_line("sndbuf %lld %lld rcvbuf %lld %lld zero %lld", (long long)sc_seti(c, SC_SOL, 0x1001, 65536), (long long)sc_geti(c, SC_SOL, 0x1001),
            (long long)sc_seti(c, SC_SOL, 0x1002, 32768), (long long)sc_geti(c, SC_SOL, 0x1002), (long long)sc_seti(c, SC_SOL, 0x1001, 0));
    sc_line("rcvlowat %lld %lld %lld sndlowat %lld", (long long)sc_geti(c, SC_SOL, 0x1004), (long long)sc_seti(c, SC_SOL, 0x1004, 10),
            (long long)sc_geti(c, SC_SOL, 0x1004), (long long)sc_geti(c, SC_SOL, 0x1003));
    sc_seti(c, SC_SOL, 0x1004, 1);
    int32_t lg[2] = { 1, 5 };
    uint32_t n = 8;
    sc_line("linger set %lld short %lld", (long long)sc_setv(c, SC_SOL, 0x80, lg, 8), (long long)sc_setv(c, SC_SOL, 0x80, lg, 4));
    rc = sc_getv(c, SC_SOL, 0x80, lg, &n);
    sc_line("linger get %lld %u %d %d", (long long)rc, n, lg[0], lg[1]);
    n = 8;
    rc = sc_getv(c, SC_SOL, 0x1080, lg, &n);
    sc_line("linger sec get %lld %d %d", (long long)rc, lg[0], lg[1]);
    lg[0] = 1;
    lg[1] = 2;
    sc_setv(c, SC_SOL, 0x1080, lg, 8);
    n = 8;
    sc_getv(c, SC_SOL, 0x80, lg, &n);
    sc_line("linger from sec %d %d", lg[0], lg[1]);
    lg[0] = lg[1] = 0;
    sc_setv(c, SC_SOL, 0x80, lg, 8);
    int64_t tv[2] = { 1, 500000 };
    sc_line("rcvtimeo set %lld short %lld", (long long)sc_setv(c, SC_SOL, 0x1006, tv, 16), (long long)sc_setv(c, SC_SOL, 0x1006, tv, 8));
    tv[0] = tv[1] = 0;
    n = 16;
    rc = sc_getv(c, SC_SOL, 0x1006, tv, &n);
    sc_line("rcvtimeo get %lld %u %lld %lld", (long long)rc, n, (long long)tv[0], (long long)tv[1]);
    tv[1] = 1000000;
    sc_line("rcvtimeo bad %lld", (long long)sc_setv(c, SC_SOL, 0x1006, tv, 16));
    n = 16;
    rc = sc_getv(c, SC_SOL, 0x1005, tv, &n);
    sc_line("sndtimeo get %lld %u %lld %lld", (long long)rc, n, (long long)tv[0], (long long)tv[1]);
    sc_line("nosigpipe %lld %lld", (long long)sc_seti(c, SC_SOL, 0x1022, 1), (long long)sc_geti(c, SC_SOL, 0x1022));
    sc_line("unknown set %lld get %lld level %lld", (long long)sc_seti(c, SC_SOL, 0x7777, 1), (long long)sc_geti(c, SC_SOL, 0x7777),
            (long long)sc_geti(c, 1234, 1));
    n = 2;
    rc = sc_getv(c, SC_SOL, 0x1008, lg, &n);
    sc_line("getopt short %lld %u", (long long)rc, n);
    sc_line("send %lld", (long long)sc_send(c, "hello world", 0));
    int16_t rev = 0;
    sc_line("poll %lld %d", (long long)sc_poll1(a, 1, 5000, &rev), rev);
    sc_line("nread %lld nwrite sane %d", (long long)sc_geti(a, SC_SOL, 0x1020), sc_geti(c, SC_SOL, 0x1024) >= 0);
    len = 16;
    sc_put(0x200, &len, 4);
    int64_t k = S6(29, (uint64_t)a, sc_at(0x3d400), 5, SC_MSG_PEEK, sc_at(0x210), sc_at(0x200));
    sc_get(&len, 0x200, 4);
    sc_get(buf, 0x3d400, 5);
    sc_line("peek %lld %.5s fromlen %u", (long long)k, buf, len);
    {
        uint32_t pnl, pcl;
        int32_t pfl;
        int64_t pk = sc_msg(27, a, sc_at(0x210), 16, sc_iov(0x680, 0x700, 3), 1, sc_at(0x900), 64, SC_MSG_PEEK | SC_MSG_DONTWAIT);
        sc_msg_out(&pnl, &pcl, &pfl);
        sc_line("recvmsg peek %lld namelen %u ctllen %u flags %d", (long long)pk, pnl, pcl, pfl);
        pk = sc_msg(27, a, 0, 0, sc_iov(0x680, 0x700, 3), 1, 0, 0, 0x40 | SC_MSG_PEEK);
        sc_msg_out(&pnl, &pcl, &pfl);
        sc_line("recvmsg waitall %lld flags %d", (long long)pk, pfl);
    }
    k = sc_recv(a, buf, 64, 0);
    sc_line("recv %lld %s", (long long)k, buf);
    sc_line("recv empty %lld", (long long)sc_recv(a, buf, 8, SC_MSG_DONTWAIT));
    sc_put(0x500, "abcde", 5);
    uint64_t v[4] = { sc_at(0x500), 2, sc_at(0x502), 3 };
    sc_put(0x600, v, 32);
    sc_line("sendmsg %lld", (long long)sc_msg(28, c, 0, 0, sc_at(0x600), 2, 0, 0, 0));
    sc_poll1(a, 1, 5000, &rev);
    uint64_t w[4] = { sc_at(0x700), 2, sc_at(0x710), 10 };
    sc_put(0x600, w, 32);
    k = sc_msg(27, a, 0, 0, sc_at(0x600), 2, 0, 0, 0);
    uint32_t nl, cl;
    int32_t fl;
    sc_msg_out(&nl, &cl, &fl);
    memset(buf, 0, sizeof buf);
    sc_get(buf, 0x700, 2);
    sc_get(buf + 2, 0x710, 3);
    sc_line("recvmsg %lld %s namelen %u ctllen %u flags %d", (long long)k, buf, nl, cl, fl);
    sc_put(0x500, "xy", 2);
    sc_line("write %lld", (long long)S(4, (uint64_t)c, sc_at(0x500), 2, 0));
    sc_poll1(a, 1, 5000, &rev);
    memset(buf, 0, sizeof buf);
    k = S(3, (uint64_t)a, sc_at(0x800), 8, 0);
    sc_get(buf, 0x800, 2);
    sc_line("read %lld %.2s", (long long)k, buf);
    sc_line("shutdown bad %lld wr %lld again %lld", (long long)S(134, (uint64_t)c, 7, 0, 0), (long long)S(134, (uint64_t)c, 1, 0, 0),
            (long long)S(134, (uint64_t)c, 1, 0, 0));
    sc_line("send after shutdown %lld", (long long)sc_send(c, "z", SC_MSG_NOSIGNAL));
    sc_poll1(a, 1, 5000, &rev);
    sc_line("eof %lld poll rev %d", (long long)sc_recv(a, buf, 8, 0), rev);
    sc_line("shutdown rdwr %lld peer %lld setopt %lld", (long long)S(134, (uint64_t)a, 2, 0, 0), (long long)sc_name(31, a, 128, sa, &rc) * 0 + rc,
            (long long)sc_seti(a, SC_SOL, 8, 1));
    int64_t t = S(97, 2, 1, 0, 0);
    S(104, (uint64_t)t, sc_sin(0x100, 2, any), 16, 0);
    uint8_t dead[2];
    sc_port(t, dead);
    S(6, (uint64_t)t, 0, 0, 0);
    int64_t r = S(97, 2, 1, 0, 0);
    sc_line("refused %lld error %lld", (long long)S(98, (uint64_t)r, sc_sin(0x100, 2, dead), 16, 0), (long long)sc_geti(r, SC_SOL, 0x1007));
    int64_t all[] = { l, c, a, c2, c3, a2, a3, r };
    int64_t sum = 0;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        sum += S(6, (uint64_t)all[i], 0, 0, 0);
    sc_line("close %lld", (long long)sum);
}

static void case_udp(void)
{
    const uint8_t any[2] = { 0, 0 };
    uint8_t p1[2], p2[2], sa[128];
    char buf[80];
    int64_t rc;
    int64_t u1 = S(97, 2, 2, 0, 0), u2 = S(97, 2, 2, 0, 0);
    sc_line("bind %lld %lld", (long long)S(104, (uint64_t)u1, sc_sin(0x100, 2, any), 16, 0),
            (long long)S(104, (uint64_t)u2, sc_sin(0x100, 2, any), 16, 0));
    sc_port(u1, p1);
    sc_port(u2, p2);
    sc_put(0x300, "dgram", 5);
    sc_line("sendto noaddr %lld short %lld", (long long)S6(133, (uint64_t)u1, sc_at(0x300), 5, 0, 0, 0),
            (long long)S6(133, (uint64_t)u1, sc_at(0x300), 5, 0, sc_sin(0x100, 2, p2), 8));
    sc_put(0x300, "onesecond", 9);
    sc_line("sendto %lld %lld", (long long)S6(133, (uint64_t)u1, sc_at(0x300), 3, 0, sc_sin(0x100, 2, p2), 16),
            (long long)S6(133, (uint64_t)u1, sc_at(0x303), 6, 0, sc_sin(0x100, 2, p2), 16));
    int16_t rev = 0;
    sc_line("poll %lld %d", (long long)sc_poll1(u2, 1, 5000, &rev), rev);
    sc_line("nread %lld", (long long)sc_geti(u2, SC_SOL, 0x1020));
    uint32_t len = 16;
    sc_put(0x200, &len, 4);
    memset(buf, 0, sizeof buf);
    int64_t k = S6(29, (uint64_t)u2, sc_at(0x400), 64, 0, sc_at(0x210), sc_at(0x200));
    sc_get(&len, 0x200, 4);
    sc_get(sa, 0x210, 16);
    sc_get(buf, 0x400, 3);
    sc_line("recvfrom %lld %s len %u sa_len %u family %u port match %d", (long long)k, buf, len, sa[0], sa[1], memcmp(sa + 2, p1, 2) == 0);
    sc_poll1(u2, 1, 5000, &rev);
    k = sc_msg(27, u2, sc_at(0x210), 16, sc_iov(0x600, 0x700, 2), 1, 0, 0, 0);
    uint32_t nl, cl;
    int32_t fl;
    sc_msg_out(&nl, &cl, &fl);
    memset(buf, 0, sizeof buf);
    sc_get(buf, 0x700, 2);
    sc_line("recvmsg trunc %lld %s namelen %u flags %d", (long long)k, buf, nl, fl);
    sc_line("poll after %lld", (long long)sc_poll1(u2, 1, 0, &rev));
    sc_line("empty send %lld", (long long)S6(133, (uint64_t)u1, sc_at(0x300), 0, 0, sc_sin(0x100, 2, p2), 16));
    sc_poll1(u2, 1, 5000, &rev);
    sc_line("empty recv %lld", (long long)sc_recv(u2, buf, 8, 0));
    sc_line("big %lld max %lld", (long long)S6(133, (uint64_t)u1, sc_at(0x1000), 9217, 0, sc_sin(0x100, 2, p2), 16),
            (long long)S6(133, (uint64_t)u1, sc_at(0x1000), 9216, 0, sc_sin(0x100, 2, p2), 16));
    sc_poll1(u2, 1, 5000, &rev);
    sc_line("big recv %lld", (long long)S6(29, (uint64_t)u2, sc_at(0x4000), 0x8000, 0, 0, 0));
    sc_line("connect %lld", (long long)S(98, (uint64_t)u1, sc_sin(0x100, 2, p2), 16, 0));
    sc_line("sendto connected %lld", (long long)S6(133, (uint64_t)u1, sc_at(0x300), 1, 0, sc_sin(0x100, 2, p2), 16));
    uint32_t pl = sc_name(31, u1, 128, sa, &rc);
    sc_line("peer %lld len %u match %d", (long long)rc, pl, memcmp(sa + 2, p2, 2) == 0);
    sc_line("send connected %lld", (long long)sc_send(u1, "abc", 0));
    sc_poll1(u2, 1, 5000, &rev);
    sc_line("recv %lld %s", (long long)sc_recv(u2, buf, 8, 0), buf);
    sc_line("listen %lld accept %lld", (long long)S(106, (uint64_t)u1, 1, 0, 0), (long long)S(30, (uint64_t)u1, 0, 0, 0));
    {
        int64_t u3 = S(97, 2, 2, 0, 0);
        S(98, (uint64_t)u3, sc_sin(0x100, 2, p2), 16, 0);
        int64_t un = S(98, (uint64_t)u3, sc_sin(0x100, 0, p2), 16, 0);
        uint32_t ql = sc_name(31, u3, 128, sa, &rc);
        sc_line("unspec connect %lld peer %lld len %u", (long long)un, (long long)rc, ql);
        sc_line("after unspec sendto %lld reconnect %lld", (long long)S6(133, (uint64_t)u3, sc_at(0x300), 1, 0, sc_sin(0x100, 2, p2), 16),
                (long long)S(98, (uint64_t)u3, sc_sin(0x100, 2, p2), 16, 0));
        sc_poll1(u2, 1, 5000, &rev);
        sc_recv(u2, buf, 8, 0);
        S(6, (uint64_t)u3, 0, 0, 0);
    }
    sc_line("shutdown unconnected %lld connected %lld send %lld", (long long)S(134, (uint64_t)u2, 0, 0, 0), (long long)S(134, (uint64_t)u1, 1, 0, 0),
            (long long)sc_send(u1, "q", SC_MSG_NOSIGNAL));
    sc_line("broadcast %lld %lld", (long long)sc_seti(u2, SC_SOL, 0x20, 1), (long long)sc_geti(u2, SC_SOL, 0x20));
    int64_t v6 = S(97, 30, 2, 0, 0);
    sc_line("v6only %lld %lld %lld", (long long)sc_geti(v6, 41, 27), (long long)sc_seti(v6, 41, 27, 1), (long long)sc_geti(v6, 41, 27));
    sc_line("bind6 short %lld", (long long)S(104, (uint64_t)v6, sc_sin6(0x100, any), 16, 0));
    sc_line("bind6 %lld", (long long)S(104, (uint64_t)v6, sc_sin6(0x100, any), 28, 0));
    len = sc_name(32, v6, 128, sa, &rc);
    sc_line("name6 %lld len %u sa_len %u family %u last %u", (long long)rc, len, sa[0], sa[1], sa[23]);
    uint8_t p6[2] = { sa[2], sa[3] };
    sc_put(0x300, "six!", 4);
    sc_line("sendto6 %lld", (long long)S6(133, (uint64_t)v6, sc_at(0x300), 4, 0, sc_sin6(0x100, p6), 28));
    sc_poll1(v6, 1, 5000, &rev);
    sc_line("recv6 %lld %s", (long long)sc_recv(v6, buf, 8, 0), buf);
    sc_line("close %lld %lld %lld", (long long)S(6, (uint64_t)u1, 0, 0, 0), (long long)S(6, (uint64_t)u2, 0, 0, 0), (long long)S(6, (uint64_t)v6, 0, 0, 0));
}

static void case_unix(void)
{
    uint8_t sa[128];
    char buf[80];
    int64_t rc;
    int32_t sv[2];
    sc_line("socketpair %lld", (long long)S(135, 1, 1, 0, sc_at(0x100)));
    sc_get(sv, 0x100, 8);
    sc_line("pair %d %d", sv[0] >= 3, sv[1] - sv[0]);
    sc_line("pair inet %lld af %lld bad %lld", (long long)S(135, 2, 1, 0, sc_at(0x110)), (long long)S(135, 99, 1, 0, sc_at(0x110)),
            (long long)S(135, 1, 1, 0, 8));
    int64_t nx = S(97, 1, 1, 0, 0);
    sc_line("no leak %lld", (long long)(nx - sv[1]));
    S(6, (uint64_t)nx, 0, 0, 0);
    sc_line("type %lld", (long long)sc_geti(sv[0], SC_SOL, 0x1008));
    sc_put(0x300, "ping", 4);
    sc_line("write %lld", (long long)S(4, (uint64_t)sv[0], sc_at(0x300), 4, 0));
    sc_line("nread %lld nwrite %lld", (long long)sc_geti(sv[1], SC_SOL, 0x1020), (long long)sc_geti(sv[0], SC_SOL, 0x1024));
    memset(buf, 0, sizeof buf);
    int64_t k = S(3, (uint64_t)sv[1], sc_at(0x400), 16, 0);
    sc_get(buf, 0x400, 4);
    sc_line("read %lld %s", (long long)k, buf);
    uint32_t len = sc_name(32, sv[0], 128, sa, &rc);
    sc_line("name %lld len %u sa_len %u family %u byte2 %02x", (long long)rc, len, sa[0], sa[1], sa[2]);
    len = sc_name(31, sv[0], 128, sa, &rc);
    sc_line("peer %lld len %u sa_len %u family %u", (long long)rc, len, sa[0], sa[1]);
    sc_line("sendto connected %lld", (long long)S6(133, (uint64_t)sv[0], sc_at(0x300), 1, 0, sc_sun(0x900, "zz"), 106));
    sc_line("sent %lld %s", (long long)sc_recv(sv[1], buf, 8, 0), buf);
    int64_t f = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0644);
    sc_put(0x300, "xyz", 3);
    S(4, (uint64_t)f, sc_at(0x300), 3, 0);
    int32_t cm[4] = { 16, SC_SOL, 1, (int32_t)f };
    sc_put(0x500, cm, 16);
    sc_put(0x300, "m", 1);
    uint64_t iov = sc_iov(0x380, 0x300, 1);
    sc_line("sendmsg rights %lld", (long long)sc_msg(28, sv[0], 0, 0, iov, 1, sc_at(0x500), 16, 0));
    S(6, (uint64_t)f, 0, 0, 0);
    uint8_t ctl[64];
    memset(ctl, 0xee, sizeof ctl);
    sc_put(0x600, ctl, sizeof ctl);
    uint64_t riov = sc_iov(0x390, 0x400, 8);
    k = sc_msg(27, sv[1], 0, 0, riov, 1, sc_at(0x600), 64, 0);
    uint32_t nl, cl;
    int32_t fl;
    sc_msg_out(&nl, &cl, &fl);
    sc_get(cm, 0x600, 16);
    sc_line("recvmsg rights %lld ctllen %u flags %d cmsg %d %d %d fd same %d", (long long)k, cl, fl, cm[0], cm[1], cm[2], cm[3] == (int32_t)f);
    S(199, (uint64_t)cm[3], 0, 0, 0);
    memset(buf, 0, sizeof buf);
    k = S(3, (uint64_t)cm[3], sc_at(0x400), 8, 0);
    sc_get(buf, 0x400, 3);
    sc_line("passed read %lld %s", (long long)k, buf);
    int32_t two[5] = { 20, SC_SOL, 1, cm[3], cm[3] };
    sc_put(0x500, two, 20);
    sc_line("sendmsg two %lld", (long long)sc_msg(28, sv[0], 0, 0, iov, 1, sc_at(0x500), 20, 0));
    k = sc_msg(27, sv[1], 0, 0, riov, 1, sc_at(0x600), 16, 0);
    sc_msg_out(&nl, &cl, &fl);
    int32_t got[4];
    sc_get(got, 0x600, 16);
    sc_line("recvmsg trunc %lld ctllen %u flags %d cmsg len %d new fd %lld", (long long)k, cl, fl, got[0], (long long)(got[3] - cm[3]));
    int64_t probe = S(97, 1, 1, 0, 0);
    sc_line("next fd %lld", (long long)(probe - cm[3]));
    S(6, (uint64_t)probe, 0, 0, 0);
    int32_t bad[4] = { 16, SC_SOL, 99, cm[3] };
    sc_put(0x500, bad, 16);
    sc_line("cmsg type %lld", (long long)sc_msg(28, sv[0], 0, 0, iov, 1, sc_at(0x500), 16, 0));
    bad[1] = 6;
    bad[2] = 1;
    sc_put(0x500, bad, 16);
    sc_line("cmsg level %lld short %lld", (long long)sc_msg(28, sv[0], 0, 0, iov, 1, sc_at(0x500), 16, 0),
            (long long)sc_msg(28, sv[0], 0, 0, iov, 1, sc_at(0x500), 8, 0));
    bad[0] = 20;
    bad[1] = SC_SOL;
    sc_put(0x500, bad, 16);
    sc_line("cmsg len %lld", (long long)sc_msg(28, sv[0], 0, 0, iov, 1, sc_at(0x500), 16, 0));
    bad[0] = 16;
    bad[3] = 999;
    sc_put(0x500, bad, 16);
    sc_line("cmsg badf %lld", (long long)sc_msg(28, sv[0], 0, 0, iov, 1, sc_at(0x500), 16, 0));
    sc_line("drained %lld", (long long)sc_recv(sv[1], buf, 8, SC_MSG_DONTWAIT));
    int64_t s = S(97, 1, 1, 0, 0), s2 = S(97, 1, 1, 0, 0), s3 = S(97, 1, 1, 0, 0);
    sc_line("bind %lld again %lld inuse %lld", (long long)S(104, (uint64_t)s, sc_sun(0x900, "sock"), 106, 0),
            (long long)S(104, (uint64_t)s, sc_sun(0x900, "sock2"), 106, 0), (long long)S(104, (uint64_t)s2, sc_sun(0x900, "sock"), 106, 0));
    sc_line("bind family %lld short %lld", (long long)S(104, (uint64_t)s2, sc_sin(0x900, 2, (const uint8_t *)"\0\0"), 16, 0),
            (long long)S(104, (uint64_t)s2, sc_sun(0x900, "x"), 2, 0));
    sc_line("bind sunlen %lld", (long long)S(104, (uint64_t)s2, sc_sun(0x900, "s2"), 4, 0));
    len = sc_name(32, s, 128, sa, &rc);
    sc_line("name %lld len %u sa_len %u family %u path %s", (long long)rc, len, sa[0], sa[1], (char *)sa + 2);
    len = sc_name(32, s2, 128, sa, &rc);
    sc_line("name sunlen %lld len %u sa_len %u path %.2s", (long long)rc, len, sa[0], (char *)sa + 2);
    sc_line("listen %lld", (long long)S(106, (uint64_t)s, 4, 0, 0));
    int64_t c = S(97, 1, 1, 0, 0);
    sc_line("connect missing %lld file %lld notlistening %lld", (long long)S(98, (uint64_t)c, sc_sun(0x900, "nope"), 106, 0),
            (long long)S(98, (uint64_t)c, sc_sun(0x900, "f"), 106, 0), (long long)S(98, (uint64_t)s3, sc_sun(0x900, "s2"), 106, 0));
    sc_line("connect %lld", (long long)S(98, (uint64_t)c, sc_sun(0x900, "sock"), 106, 0));
    len = 128;
    sc_put(0x200, &len, 4);
    int64_t a = S(30, (uint64_t)s, sc_at(0x210), sc_at(0x200), 0);
    sc_get(&len, 0x200, 4);
    sc_get(sa, 0x210, 2);
    sc_line("accept %d len %u sa_len %u family %u", a > c, len, sa[0], sa[1]);
    len = sc_name(31, c, 128, sa, &rc);
    sc_line("peer %lld len %u sa_len %u path %s", (long long)rc, len, sa[0], (char *)sa + 2);
    len = sc_name(31, a, 128, sa, &rc);
    sc_line("accepted peer %lld len %u", (long long)rc, len);
    len = sc_name(32, a, 128, sa, &rc);
    sc_line("accepted name %lld len %u path %s", (long long)rc, len, (char *)sa + 2);
    int32_t dv[2];
    S(135, 1, 2, 0, sc_at(0x100));
    sc_get(dv, 0x100, 8);
    sc_line("dgram type %lld send %lld", (long long)sc_geti(dv[0], SC_SOL, 0x1008), (long long)sc_send(dv[0], "dgram", 0));
    len = 128;
    sc_put(0x200, &len, 4);
    memset(buf, 0, sizeof buf);
    sc_line("dgram nread %lld", (long long)sc_geti(dv[1], SC_SOL, 0x1020));
    k = S6(29, (uint64_t)dv[1], sc_at(0x400), 2, 0, sc_at(0x210), sc_at(0x200));
    sc_get(&len, 0x200, 4);
    sc_get(buf, 0x400, 2);
    sc_line("dgram recvfrom %lld %s fromlen %u", (long long)k, buf, len);
    int64_t d = S(97, 1, 2, 0, 0), e = S(97, 1, 2, 0, 0);
    sc_line("dgram noaddr %lld", (long long)sc_send(d, "x", 0));
    sc_line("dgram bind %lld", (long long)S(104, (uint64_t)e, sc_sun(0x900, "dg"), 106, 0));
    sc_put(0x300, "hey", 3);
    sc_line("dgram sendto %lld", (long long)S6(133, (uint64_t)d, sc_at(0x300), 3, 0, sc_sun(0x900, "dg"), 106));
    len = 128;
    sc_put(0x200, &len, 4);
    k = S6(29, (uint64_t)e, sc_at(0x400), 8, 0, sc_at(0x210), sc_at(0x200));
    sc_get(&len, 0x200, 4);
    sc_line("dgram from %lld len %u", (long long)k, len);
    sc_line("dgram big %lld max %lld", (long long)S6(133, (uint64_t)d, sc_at(0x1000), 2049, 0, sc_sun(0x900, "dg"), 106),
            (long long)S6(133, (uint64_t)d, sc_at(0x1000), 2048, 0, sc_sun(0x900, "dg"), 106));
    sc_line("dgram big recv %lld", (long long)S6(29, (uint64_t)e, sc_at(0x4000), 0x8000, 0, 0, 0));
    sc_line("dgram oob %lld", (long long)S6(133, (uint64_t)d, sc_at(0x300), 1, SC_MSG_OOB, sc_sun(0x900, "dg"), 106));
    sc_line("shutdown %lld %lld %lld", (long long)S(134, (uint64_t)sv[0], 2, 0, 0), (long long)S(134, (uint64_t)sv[0], 2, 0, 0),
            (long long)S(134, (uint64_t)sv[0], 0, 0, 0));
    sc_line("write after %lld", (long long)sc_send(sv[0], "x", SC_MSG_NOSIGNAL));
    int64_t all[] = { sv[0], sv[1], cm[3], got[3], s, s2, s3, c, a, dv[0], dv[1], d, e };
    int64_t sum = 0;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        sum += S(6, (uint64_t)all[i], 0, 0, 0);
    sc_line("close %lld", (long long)sum);
}

static int64_t sc_pollv(const int32_t *fd, const int16_t *ev, int n, int32_t ms, int16_t *rev)
{
    for (int i = 0; i < n; i++) {
        uint8_t p[8];
        int16_t z = 0x7777;
        memcpy(p, &fd[i], 4);
        memcpy(p + 4, &ev[i], 2);
        memcpy(p + 6, &z, 2);
        sc_put(0x3d600 + 8 * (size_t)i, p, 8);
    }
    int64_t r = S(230, sc_at(0x3d600), (uint64_t)n, (uint64_t)(int64_t)ms, 0);
    for (int i = 0; i < n; i++)
        sc_get(&rev[i], 0x3d606 + 8 * (size_t)i, 2);
    return r;
}

static void case_poll(void)
{
    int64_t r = S(42, 0, 0, 0, 0);
    int64_t w = (int64_t)sc_r1;
    int32_t fd[4] = { (int32_t)r, (int32_t)w, -1, 900 };
    int16_t ev[4] = { 1 | 0x40, 4 | 0x100, 1, 1 }, rev[4];
    int64_t k = sc_pollv(fd, ev, 4, 0, rev);
    sc_line("pipe empty %lld rev %#x %#x %#x %#x", (long long)k, rev[0], rev[1], rev[2], rev[3]);
    ev[3] = 0;
    k = sc_pollv(fd, ev, 4, 0, rev);
    sc_line("closed no events %lld rev %#x", (long long)k, rev[3]);
    sc_put(0x300, "ab", 2);
    S(4, (uint64_t)w, sc_at(0x300), 2, 0);
    k = sc_pollv(fd, ev, 2, 0, rev);
    sc_line("pipe data %lld rev %#x %#x", (long long)k, rev[0], rev[1]);
    ev[0] = 2 | 0x80;
    k = sc_pollv(fd, ev, 1, 0, rev);
    sc_line("pri only %lld rev %#x", (long long)k, rev[0]);
    S(6, (uint64_t)w, 0, 0, 0);
    ev[0] = 1 | 2 | 4;
    k = sc_pollv(fd, ev, 1, 0, rev);
    sc_line("writer closed %lld rev %#x", (long long)k, rev[0]);
    S(3, (uint64_t)r, sc_at(0x400), 8, 0);
    k = sc_pollv(fd, ev, 1, 0, rev);
    sc_line("writer closed drained %lld rev %#x", (long long)k, rev[0]);
    S(6, (uint64_t)r, 0, 0, 0);
    r = S(42, 0, 0, 0, 0);
    w = (int64_t)sc_r1;
    S(6, (uint64_t)r, 0, 0, 0);
    fd[0] = (int32_t)w;
    ev[0] = 1 | 4;
    k = sc_pollv(fd, ev, 1, 0, rev);
    sc_line("reader closed %lld rev %#x", (long long)k, rev[0]);
    ev[0] = 4;
    k = sc_pollv(fd, ev, 1, 0, rev);
    sc_line("reader closed out only %lld rev %#x", (long long)k, rev[0]);
    S(6, (uint64_t)w, 0, 0, 0);
    int64_t f = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0644);
    fd[0] = (int32_t)f;
    ev[0] = 1 | 4;
    k = sc_pollv(fd, ev, 1, 0, rev);
    sc_line("file %lld rev %#x", (long long)k, rev[0]);
    S(6, (uint64_t)f, 0, 0, 0);
    int32_t sv[2];
    S(135, 1, 1, 0, sc_at(0x100));
    sc_get(sv, 0x100, 8);
    fd[0] = sv[0];
    fd[1] = sv[1];
    ev[0] = ev[1] = 1 | 4;
    k = sc_pollv(fd, ev, 2, 0, rev);
    sc_line("pair idle %lld rev %#x %#x", (long long)k, rev[0], rev[1]);
    sc_send(sv[0], "x", 0);
    k = sc_pollv(fd, ev, 2, 0, rev);
    sc_line("pair data %lld rev %#x %#x", (long long)k, rev[0], rev[1]);
    S(134, (uint64_t)sv[0], 1, 0, 0);
    k = sc_pollv(fd, ev, 2, 0, rev);
    sc_line("pair shut wr %lld rev %#x %#x", (long long)k, rev[0], rev[1]);
    S(6, (uint64_t)sv[0], 0, 0, 0);
    k = sc_pollv(fd + 1, ev + 1, 1, 0, rev);
    sc_line("pair peer closed %lld rev %#x", (long long)k, rev[0]);
    ev[1] = 4;
    k = sc_pollv(fd + 1, ev + 1, 1, 0, rev);
    sc_line("pair peer closed out %lld rev %#x", (long long)k, rev[0]);
    S(6, (uint64_t)sv[1], 0, 0, 0);
    const uint8_t any[2] = { 0, 0 };
    uint8_t port[2];
    int64_t l = S(97, 2, 1, 0, 0), t = S(97, 2, 1, 0, 0);
    int16_t one;
    sc_line("tcp fresh %lld rev %#x", (long long)sc_poll1(t, 1 | 4, 0, &one), one);
    S(104, (uint64_t)l, sc_sin(0x100, 2, any), 16, 0);
    S(106, (uint64_t)l, 4, 0, 0);
    sc_port(l, port);
    sc_line("listener idle %lld rev %#x", (long long)sc_poll1(l, 1 | 4, 0, &one), one);
    S(98, (uint64_t)t, sc_sin(0x100, 2, port), 16, 0);
    sc_line("listener pending %lld rev %#x", (long long)sc_poll1(l, 1, 5000, &one), one);
    int64_t a = S(30, (uint64_t)l, 0, 0, 0);
    sc_line("tcp connected %lld rev %#x", (long long)sc_poll1(t, 1 | 4, 0, &one), one);
    sc_send(t, "!", SC_MSG_OOB);
    sc_line("oob %lld rev %#x", (long long)sc_poll1(a, 2 | 0x80, 100, &one), one);
    sc_line("oob in %lld rev %#x", (long long)sc_poll1(a, 1 | 2, 100, &one), one);
    S(6, (uint64_t)t, 0, 0, 0);
    sc_line("tcp peer closed %lld rev %#x", (long long)sc_poll1(a, 1, 5000, &one), one);
    S(6, (uint64_t)a, 0, 0, 0);
    S(6, (uint64_t)l, 0, 0, 0);
    sc_line("timeout %lld", (long long)sc_pollv(fd + 2, ev + 2, 1, 20, rev));
    sc_line("nfds zero %lld too many %lld", (long long)S(230, 0, 0, 0, 0), (long long)S(230, sc_at(0x3d600), 10241, 0, 0));
    sc_line("bad fds %lld", (long long)S(230, 8, 1, 0, 0));
}

static int64_t sc_select(int nd, const int *rd, const int *wr, const int *ex, int64_t sec, int64_t usec, uint32_t out[3])
{
    uint32_t set[3][64];
    memset(set, 0, sizeof set);
    const int *l[3] = { rd, wr, ex };
    for (int s = 0; s < 3; s++)
        for (int i = 0; l[s] && l[s][i] >= 0; i++)
            set[s][l[s][i] / 32] |= 1u << (l[s][i] % 32);
    sc_put(0x3d700, set, sizeof set);
    int64_t tv[2] = { sec, usec };
    sc_put(0x3d6f0, tv, 16);
    int64_t r = S6(93, (uint64_t)(int64_t)nd, rd ? sc_at(0x3d700) : 0, wr ? sc_at(0x3d800) : 0, ex ? sc_at(0x3d900) : 0,
                   sec >= -1 ? sc_at(0x3d6f0) : 0, 0);
    sc_get(set, 0x3d700, sizeof set);
    for (int s = 0; s < 3; s++)
        out[s] = set[s][0];
    return r;
}

static void case_select(void)
{
    int64_t r = S(42, 0, 0, 0, 0);
    int64_t w = (int64_t)sc_r1;
    int rs[3] = { (int)r, (int)w, -1 }, ws[3] = { (int)r, (int)w, -1 };
    uint32_t o[3];
    uint32_t rb = 1u << r, wb = 1u << w;
    int64_t k = sc_select((int)w + 1, rs, ws, rs, 0, 0, o);
    sc_line("pipe empty %lld r %d %d w %d %d e %d", (long long)k, !!(o[0] & rb), !!(o[0] & wb), !!(o[1] & rb), !!(o[1] & wb), o[2] != 0);
    sc_put(0x300, "ab", 2);
    S(4, (uint64_t)w, sc_at(0x300), 2, 0);
    k = sc_select((int)w + 1, rs, ws, NULL, 0, 0, o);
    sc_line("pipe data %lld r %d %d w %d %d", (long long)k, !!(o[0] & rb), !!(o[0] & wb), !!(o[1] & rb), !!(o[1] & wb));
    k = sc_select((int)r + 1, rs, ws, NULL, 0, 0, o);
    sc_line("nd cuts %lld w %d", (long long)k, !!(o[1] & wb));
    int bad[2] = { 700, -1 };
    sc_line("closed %lld", (long long)sc_select(701, bad, NULL, NULL, 0, 0, o));
    int far[2] = { 1500, -1 };
    sc_line("beyond table %lld", (long long)sc_select(2000, far, NULL, NULL, 0, 0, o));
    sc_line("nd neg %lld usec %lld sec neg %lld", (long long)sc_select(-1, rs, NULL, NULL, 0, 0, o),
            (long long)sc_select((int)w + 1, rs, NULL, NULL, 0, 1000000, o), (long long)sc_select((int)w + 1, rs, NULL, NULL, -1, 0, o));
    sc_line("nd zero %lld timeout %lld", (long long)sc_select(0, NULL, NULL, NULL, 0, 0, o),
            (long long)sc_select((int)w + 1, NULL, NULL, ws + 2, 0, 20000, o));
    sc_line("bad set %lld", (long long)S6(93, (uint64_t)w + 1, 8, 0, 0, 0, 0));
    S(6, (uint64_t)w, 0, 0, 0);
    k = sc_select((int)r + 1, rs, NULL, NULL, 0, 0, o);
    sc_line("writer closed %lld r %d", (long long)k, !!(o[0] & rb));
    S(6, (uint64_t)r, 0, 0, 0);
    int32_t sv[2];
    S(135, 1, 1, 0, sc_at(0x100));
    sc_get(sv, 0x100, 8);
    int ss[3] = { sv[0], sv[1], -1 };
    uint32_t b0 = 1u << sv[0], b1 = 1u << sv[1];
    k = sc_select(sv[1] + 1, ss, ss, ss, 0, 0, o);
    sc_line("pair idle %lld r %d %d w %d %d e %d", (long long)k, !!(o[0] & b0), !!(o[0] & b1), !!(o[1] & b0), !!(o[1] & b1), o[2] != 0);
    sc_send(sv[0], "x", 0);
    k = sc_select(sv[1] + 1, ss, NULL, NULL, 0, 0, o);
    sc_line("pair data %lld r %d %d", (long long)k, !!(o[0] & b0), !!(o[0] & b1));
    S(6, (uint64_t)sv[1], 0, 0, 0);
    int s0[2] = { sv[0], -1 };
    k = sc_select(sv[0] + 1, s0, s0, NULL, 0, 0, o);
    sc_line("pair peer closed %lld r %d w %d", (long long)k, !!(o[0] & b0), !!(o[1] & b0));
    S(6, (uint64_t)sv[0], 0, 0, 0);
    const uint8_t any[2] = { 0, 0 };
    uint8_t port[2];
    int64_t l = S(97, 2, 1, 0, 0), t = S(97, 2, 1, 0, 0);
    int ts[2] = { (int)t, -1 }, ls[2] = { (int)l, -1 };
    k = sc_select((int)t + 1, ts, ts, NULL, 0, 0, o);
    sc_line("tcp fresh %lld", (long long)k);
    S(104, (uint64_t)l, sc_sin(0x100, 2, any), 16, 0);
    S(106, (uint64_t)l, 4, 0, 0);
    sc_port(l, port);
    S(98, (uint64_t)t, sc_sin(0x100, 2, port), 16, 0);
    k = sc_select((int)l + 1, ls, NULL, NULL, 5, 0, o);
    sc_line("listener pending %lld", (long long)k);
    int64_t a = S(30, (uint64_t)l, 0, 0, 0);
    int as[2] = { (int)a, -1 };
    sc_send(t, "!", SC_MSG_OOB);
    k = sc_select((int)a + 1, NULL, NULL, as, 5, 0, o);
    sc_line("oob %lld", (long long)k);
    sc_line("close %lld %lld %lld", (long long)S(6, (uint64_t)t, 0, 0, 0), (long long)S(6, (uint64_t)a, 0, 0, 0), (long long)S(6, (uint64_t)l, 0, 0, 0));
}

static void case_paths(void)
{
    bool root = S(25, 0, 0, 0, 0) == 0;
    int64_t fd = sc_open("f", SC_O_CREAT | SC_O_RDWR, 0644);
    uint64_t f = sc_str(0x100, "f"), g = sc_str(0x120, "g"), d = sc_str(0x140, "d"), l = sc_str(0x160, "l"), nope = sc_str(0x180, "nope/x");
    sc_line("link %lld again %lld missing %lld", (long long)S(9, f, g, 0, 0), (long long)S(9, f, g, 0, 0), (long long)S(9, nope, g, 0, 0));
    S(338, f, sc_at(0x1000), 0, 0);
    sc_line("nlink %u", rd16(0x1000 + 6));
    sc_line("unlink %lld again %lld", (long long)S(10, g, 0, 0, 0), (long long)S(10, g, 0, 0, 0));
    sc_line("mkdir %lld again %lld mode %o", (long long)S(136, d, 0751, 0, 0), (long long)S(136, d, 0700, 0, 0), sc_mode("d"));
    sc_line("unlink dir %lld rmdir file %lld", (long long)S(10, d, 0, 0, 0), (long long)S(137, f, 0, 0, 0));
    S(5, sc_str(0x1a0, "d/inner"), SC_O_CREAT | SC_O_RDWR, 0644, 0);
    sc_line("rmdir full %lld", (long long)S(137, d, 0, 0, 0));
    S(10, sc_str(0x1a0, "d/inner"), 0, 0, 0);
    sc_line("rmdir %lld again %lld", (long long)S(137, d, 0, 0, 0), (long long)S(137, d, 0, 0, 0));
    sc_line("symlink %lld again %lld", (long long)S(57, sc_str(0x200, "f"), l, 0, 0), (long long)S(57, sc_str(0x200, "f"), l, 0, 0));
    sc_put(0x300, "##########", 10);
    sc_line("readlink %lld short %lld file %lld", (long long)S(58, l, sc_at(0x300), 64, 0), (long long)S(58, l, sc_at(0x300), 0, 0),
            (long long)S(58, f, sc_at(0x300), 64, 0));
    char b[11] = { 0 };
    sc_get(b, 0x300, 10);
    sc_line("readlink bytes %s", b);
    sc_line("chmod %lld mode %o", (long long)S(15, f, 0600, 0, 0), sc_mode("f"));
    sc_line("chmod link %lld mode %o", (long long)S(15, l, 0640, 0, 0), sc_mode("f"));
    sc_line("fchmod %lld mode %o bad %lld", (long long)S(124, (uint64_t)fd, 04755, 0, 0), sc_mode("f"), (long long)S(124, 999, 0644, 0, 0));
    S(124, (uint64_t)fd, 0644, 0, 0);
    int64_t p = S(42, 0, 0, 0, 0);
    int64_t pw = (int64_t)sc_r1;
    uint64_t uid = (uint64_t)S(24, 0, 0, 0, 0), gid = (uint64_t)S(47, 0, 0, 0, 0);
    sc_line("chown keep %lld fchown keep %lld", (long long)S(16, f, 0xffffffffu, 0xffffffffu, 0), (long long)S(123, (uint64_t)fd, 0xffffffffu, 0xffffffffu, 0));
    sc_line("chown self %lld fchown self %lld", (long long)S(16, f, uid, gid, 0), (long long)S(123, (uint64_t)fd, uid, gid, 0));
    sc_line("chown other %d fchown other %d", root || S(16, f, 0, 0xffffffffu, 0) == -SC_EPERM,
            root || S(123, (uint64_t)fd, 0, 0xffffffffu, 0) == -SC_EPERM);
    sc_line("fchown bad %lld chown missing %lld", (long long)S(123, 999, uid, gid, 0), (long long)S(16, nope, uid, gid, 0));
    sc_line("rename %lld back %lld missing %lld", (long long)S(128, f, g, 0, 0), (long long)S(128, g, f, 0, 0), (long long)S(128, nope, g, 0, 0));
    sc_line("rename onto dir %lld", (long long)(S(136, d, 0755, 0, 0), S(128, f, d, 0, 0)));
    S(137, d, 0, 0, 0);
    sc_line("mkfifo %lld mode %o again %lld", (long long)S(132, sc_str(0x220, "q"), 0640, 0, 0), sc_mode("q"), (long long)S(132, sc_str(0x220, "q"), 0640, 0, 0));
    sc_line("mknod fifo %lld mode %o", (long long)S(14, sc_str(0x240, "q2"), 010600, 0, 0), sc_mode("q2"));
    sc_line("mknod char %d", root || S(14, sc_str(0x260, "c"), 020600, 0, 0) == -SC_EPERM);
    sc_put(0x400, "ABCDEFGH", 8);
    sc_line("pwrite %lld offset %lld", (long long)S(154, (uint64_t)fd, sc_at(0x400), 4, 6), (long long)S(199, (uint64_t)fd, 0, 1, 0));
    sc_line("size %lld", (long long)sc_size(fd));
    sc_line("pwrite neg %lld pipe %lld bad %lld", (long long)S(154, (uint64_t)fd, sc_at(0x400), 4, (uint64_t)-1),
            (long long)S(154, (uint64_t)pw, sc_at(0x400), 4, 0), (long long)S(154, 999, sc_at(0x400), 4, 0));
    int64_t ro = sc_open("f", SC_O_RDONLY, 0);
    sc_line("pwrite rdonly %lld fault %lld zero %lld", (long long)S(154, (uint64_t)ro, sc_at(0x400), 4, 0),
            (long long)S(154, (uint64_t)fd, 16, 4, 0), (long long)S(154, (uint64_t)fd, sc_at(0x400), 0, 0));
    sc_line("fchmod pipe %lld", (long long)S(124, (uint64_t)p, 0600, 0, 0));
    S(6, (uint64_t)ro, 0, 0, 0);
    S(6, (uint64_t)p, 0, 0, 0);
    S(6, (uint64_t)pw, 0, 0, 0);
    S(6, (uint64_t)fd, 0, 0, 0);
}

static void case_kqfd(void)
{
    int64_t ts[2] = { 0, 0 };
    sc_put(0x100, ts, sizeof ts);
    uint64_t t0 = sc_at(0x100);
    int64_t kq = S(362, 0, 0, 0, 0);
    sc_line("kqueue %d", kq >= 3);
    int64_t d = S(41, (uint64_t)kq, 0, 0, 0);
    sc_line("dup %lld", (long long)(d - kq));
    uint8_t ev[32];
    memset(ev, 0, sizeof ev);
    uint64_t ident = 7;
    int16_t filter = -10;
    uint16_t flags = 0x1 | 0x10;
    memcpy(ev, &ident, 8);
    memcpy(ev + 8, &filter, 2);
    memcpy(ev + 10, &flags, 2);
    sc_put(0x200, ev, sizeof ev);
    sc_line("register on dup %lld", (long long)S6(363, (uint64_t)d, sc_at(0x200), 1, 0, 0, t0));
    sc_line("close kqueue %lld", (long long)S(6, (uint64_t)kq, 0, 0, 0));
    uint32_t fflags = 0x01000000;
    memcpy(ev + 12, &fflags, 4);
    flags = 0;
    memcpy(ev + 10, &flags, 2);
    sc_put(0x200, ev, sizeof ev);
    sc_line("trigger through dup %lld", (long long)S6(363, (uint64_t)d, sc_at(0x200), 1, sc_at(0x300), 1, t0));
    sc_line("closed one %lld", (long long)S6(363, (uint64_t)kq, 0, 0, sc_at(0x300), 1, t0));
    sc_line("fsync %lld flock %lld ftruncate %lld fchmod %lld", (long long)S(95, (uint64_t)d, 0, 0, 0), (long long)S(131, (uint64_t)d, 2, 0, 0),
            (long long)S(201, (uint64_t)d, 0, 0, 0), (long long)S(124, (uint64_t)d, 0600, 0, 0));
    uint64_t iov[2] = { sc_at(0x400), 8 };
    sc_put(0x500, iov, sizeof iov);
    sc_line("readv %lld writev %lld", (long long)S(120, (uint64_t)d, sc_at(0x500), 1, 0), (long long)S(121, (uint64_t)d, sc_at(0x500), 1, 0));
    int64_t kq2 = S(362, 0, 0, 0, 0);
    int64_t p = S(42, 0, 0, 0, 0);
    int64_t pw = (int64_t)sc_r1;
    sc_line("dup2 over kqueue %lld", (long long)(S(90, (uint64_t)p, (uint64_t)kq2, 0, 0) - kq2));
    sc_line("kevent on it now %lld", (long long)S6(363, (uint64_t)kq2, 0, 0, sc_at(0x300), 1, t0));
    sc_line("dup2 kqueue over pipe %lld", (long long)(S(90, (uint64_t)d, (uint64_t)p, 0, 0) - p));
    sc_line("kevent on copy %lld", (long long)S6(363, (uint64_t)p, 0, 0, sc_at(0x300), 1, t0));
    sc_line("close %lld %lld %lld %lld", (long long)S(6, (uint64_t)d, 0, 0, 0), (long long)S(6, (uint64_t)p, 0, 0, 0),
            (long long)S(6, (uint64_t)kq2, 0, 0, 0), (long long)S(6, (uint64_t)pw, 0, 0, 0));
}

static uint32_t sc_pending(void)
{
    uint32_t v = 0xdeadbeef;
    sc_put(0x700, &v, 4);
    S(52, sc_at(0x700), 0, 0, 0);
    sc_get(&v, 0x700, 4);
    return v;
}

static uint32_t sc_mask(uint64_t how, uint32_t set, bool change)
{
    uint32_t old = 0xdeadbeef;
    sc_put(0x710, &set, 4);
    sc_put(0x720, &old, 4);
    S(48, how, change ? sc_at(0x710) : 0, sc_at(0x720), 0);
    sc_get(&old, 0x720, 4);
    return old;
}

static int64_t sc_handler(int sig, uint64_t h)
{
    uint8_t sa[24] = { 0 };
    memcpy(sa, &h, 8);
    sc_put(0x740, sa, sizeof sa);
    return S(46, (uint64_t)sig, sc_at(0x740), 0, 0);
}

static void sc_itv(size_t off, int64_t isec, int32_t iusec, int64_t vsec, int32_t vusec)
{
    uint8_t b[32] = { 0 };
    memcpy(b, &isec, 8);
    memcpy(b + 8, &iusec, 4);
    memcpy(b + 16, &vsec, 8);
    memcpy(b + 24, &vusec, 4);
    sc_put(off, b, sizeof b);
}

static void sc_itv_get(size_t off, int64_t v[4])
{
    uint8_t b[32];
    int32_t u;
    sc_get(b, off, sizeof b);
    memcpy(&v[0], b, 8);
    memcpy(&u, b + 8, 4);
    v[1] = u;
    memcpy(&v[2], b + 16, 8);
    memcpy(&u, b + 24, 4);
    v[3] = u;
}

static void case_signals(void)
{
    int64_t me = S(20, 0, 0, 0, 0);
    sc_line("kill self 0 %lld", (long long)S(37, (uint64_t)me, 0, 1, 0));
    sc_line("kill bad sig %lld %lld", (long long)S(37, (uint64_t)me, 32, 1, 0), (long long)S(37, (uint64_t)me, (uint64_t)-1, 1, 0));
    sc_line("pending none %x", sc_pending());
    sc_line("block %x", sc_mask(1, (1u << 29) | (1u << 30) | (1u << 8) | (1u << 16), true));
    sc_line("mask now %x", sc_mask(1, 0, false));
    sc_line("kill self usr1 %lld", (long long)S(37, (uint64_t)me, 30, 1, 0));
    sc_line("kill self usr2 %lld", (long long)S(37, (uint64_t)me, 31, 0, 0));
    sc_line("pending %x", sc_pending());
    sc_line("sigpending null %lld bad %lld", (long long)S(52, 0, 0, 0, 0), (long long)S(52, 16, 0, 0, 0));
    sc_line("ignore usr1 %lld", (long long)sc_handler(30, 1));
    sc_line("pending after ignore %x", sc_pending());
    sc_line("kill ignored %lld", (long long)S(37, (uint64_t)me, 30, 1, 0));
    sc_line("pending still %x", sc_pending());
    sc_line("ignore usr2 %lld", (long long)sc_handler(31, 1));
    sc_line("pending cleared %x", sc_pending());
    sc_line("default %lld %lld", (long long)sc_handler(30, 0), (long long)sc_handler(31, 0));
    sc_line("mask bad how %lld", (long long)S(48, 4, sc_at(0x710), 0, 0));
    sc_line("mask bad set %lld", (long long)S(48, 1, 16, 0, 0));
    sc_line("mask bad old %lld", (long long)S(48, 1, 0, 16, 0));
    sc_line("restore %x", sc_mask(3, 0, true));
    sc_line("mask cleared %x", sc_mask(1, 0, false));
    sc_line("getitimer which %lld null %lld", (long long)S(86, 3, sc_at(0x800), 0, 0), (long long)S(86, 0, 0, 0, 0));
    sc_itv(0x800, 2, 0, 5, 0);
    sc_itv(0x820, 9, 9, 9, 9);
    sc_line("setitimer %lld", (long long)S(83, 0, sc_at(0x800), sc_at(0x820), 0));
    int64_t v[4];
    sc_itv_get(0x820, v);
    sc_line("old %lld %lld %lld %lld", (long long)v[0], (long long)v[1], (long long)v[2], (long long)v[3]);
    sc_line("getitimer %lld", (long long)S(86, 0, sc_at(0x840), 0, 0));
    sc_itv_get(0x840, v);
    sc_line("real interval %lld %lld value near %d", (long long)v[0], (long long)v[1], v[2] == 4 || (v[2] == 5 && v[3] == 0));
    sc_itv(0x800, 0, 1000000, 1, 0);
    sc_itv(0x820, 9, 9, 9, 9);
    sc_line("setitimer bad usec %lld", (long long)S(83, 0, sc_at(0x800), sc_at(0x820), 0));
    sc_itv_get(0x820, v);
    sc_line("old written %lld %lld", (long long)v[0], (long long)v[1]);
    sc_itv(0x800, 0, 0, 100000001, 0);
    sc_line("setitimer big %lld", (long long)S(83, 0, sc_at(0x800), 0, 0));
    sc_line("setitimer bad new %lld bad old %lld", (long long)S(83, 0, 16, 0, 0), (long long)S(83, 0, sc_at(0x800), 16, 0));
    sc_itv(0x800, 3, 0, 0, 0);
    sc_line("disarm keeps interval %lld", (long long)S(83, 0, sc_at(0x800), 0, 0));
    S(86, 0, sc_at(0x840), 0, 0);
    sc_itv_get(0x840, v);
    sc_line("real %lld %lld %lld %lld", (long long)v[0], (long long)v[1], (long long)v[2], (long long)v[3]);
    for (uint64_t w = 1; w <= 2; w++) {
        sc_itv(0x800, 0, 500000, 100, 0);
        sc_line("cpu timer %llu set %lld", (unsigned long long)w, (long long)S(83, w, sc_at(0x800), 0, 0));
        S(86, w, sc_at(0x840), 0, 0);
        sc_itv_get(0x840, v);
        sc_line("cpu timer %llu interval %lld %lld armed %d", (unsigned long long)w, (long long)v[0], (long long)v[1],
                v[2] == 99 || (v[2] == 100 && v[3] == 0));
        sc_itv(0x800, 0, 0, 0, 0);
        sc_line("cpu timer %llu off %lld", (unsigned long long)w, (long long)S(83, w, sc_at(0x800), 0, 0));
        S(86, w, sc_at(0x840), 0, 0);
        sc_itv_get(0x840, v);
        sc_line("cpu timer %llu %lld %lld %lld %lld", (unsigned long long)w, (long long)v[0], (long long)v[1],
                (long long)v[2], (long long)v[3]);
    }
    sc_itv(0x800, 0, 0, 0, 0);
    S(83, 0, sc_at(0x800), 0, 0);
}

static void case_fd_flags(void)
{
    uint64_t rd = (uint64_t)S(42, 0, 0, 0, 0), wr = sc_r1;
    sc_line("initial %lld", (long long)S(92, rd, 1, 0, 0));
    sc_line("set %lld", (long long)S(92, rd, 2, 1, 0));
    sc_line("read %lld", (long long)S(406, rd, 1, 0, 0));
    int64_t d = S(92, rd, 0, 14, 0);
    int64_t e = S(406, rd, 67, 14, 0);
    sc_line("duplicates %lld %lld", (long long)d, (long long)e);
    sc_line("duplicate flags %lld %lld", (long long)S(92, (uint64_t)d, 1, 0, 0),
            (long long)S(92, (uint64_t)e, 1, 0, 0));
    sc_line("dup2 same %lld", (long long)S(90, rd, rd, 0, 0));
    sc_line("same flags %lld", (long long)S(92, rd, 1, 0, 0));
    sc_line("dup2 over %lld", (long long)S(90, rd, (uint64_t)e, 0, 0));
    sc_line("replacement flags %lld", (long long)S(92, (uint64_t)e, 1, 0, 0));
    sc_line("bad minimum %lld", (long long)S(92, rd, 0, UINT64_MAX, 0));
    sc_line("write pipe flags %lld", (long long)S(92, wr, 1, 0, 0));
    int64_t dup = S(41, rd, 0, 0, 0);
    sc_line("dup flags %lld", (long long)S(92, (uint64_t)dup, 1, 0, 0));
    S(6, (uint64_t)dup, 0, 0, 0);
    uint64_t q = (uint64_t)S(362, 0, 0, 0, 0);
    sc_line("kqueue initial flags %lld", (long long)S(92, q, 1, 0, 0));
    sc_line("kqueue set %lld", (long long)S(92, q, 2, 1, 0));
    sc_line("kqueue set flags %lld", (long long)S(92, q, 1, 0, 0));
    int64_t qdup = S(92, q, 0, 16, 0), qc = S(92, q, 67, 16, 0);
    sc_line("kqueue duplicates %lld %lld", (long long)qdup, (long long)qc);
    sc_line("kqueue duplicate flags %lld %lld", (long long)S(92, (uint64_t)qdup, 1, 0, 0),
            (long long)S(92, (uint64_t)qc, 1, 0, 0));
    sc_line("kqueue clear %lld", (long long)S(92, q, 2, 0, 0));
    sc_line("kqueue cleared flags %lld", (long long)S(92, q, 1, 0, 0));
    S(6, q, 0, 0, 0);
    S(6, (uint64_t)qdup, 0, 0, 0);
    S(6, (uint64_t)qc, 0, 0, 0);
    S(6, rd, 0, 0, 0);
    S(6, wr, 0, 0, 0);
    S(6, (uint64_t)d, 0, 0, 0);
    S(6, (uint64_t)e, 0, 0, 0);
}

#define SC_CASES(X) X(fd_flags) X(signals) X(fds) X(pipe) X(files) X(proc) X(cred) X(sys) X(oldfs) X(olddir) X(mem) X(xattr) X(fattr) X(sock) X(tcp) X(udp) X(unix) X(poll) X(select) X(paths) X(kqfd)

static const struct {
    const char *name;
    void (*fn)(void);
} sc_cases[] = {
#define SC_ROW(n) { #n, case_##n },
    SC_CASES(SC_ROW)
#undef SC_ROW
};