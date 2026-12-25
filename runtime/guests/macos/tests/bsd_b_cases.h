/**
 * @file bsd_b_cases.h
 * @brief BSD system calls 250 to 557 as scenarios over one call interface, so the same assertions run against the
 * Mac's kernel (tests/oracle/bsd_b_oracle.c, built and run on a Mac) and through relift's layer (test_bsd_b.c, and
 * the x86_64 layer's `syscall` in tests/x64). A driver gives the call, guest memory and a scratch directory; every
 * expectation is Darwin's: its errno numbers, flag values and record layouts.
 */
#ifndef RL_MAC_BSD_B_CASES_H
#define RL_MAC_BSD_B_CASES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/** @brief What a driver gives a scenario. */
typedef struct bt_env {
    /** @brief The call: the result (r0) when it succeeds, the negated Darwin errno when it fails. */
    int64_t (*sys)(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
    /** @brief n zeroed bytes of guest memory, 16-byte aligned; they stay until the scenario ends. */
    uint64_t (*mem)(uint64_t n);
    void (*put)(uint64_t at, const void *src, uint64_t n);
    void (*get)(void *dst, uint64_t at, uint64_t n);
    /** @brief An empty directory of the scenario's own, absolute. */
    const char *dir;
    int failures;
    /** @brief Whether the host keeps a symbolic link's own mode (the Mac does; Linux answers EOPNOTSUPP). */
    bool link_modes;
    /** @brief A Mach trap by its positive number with one argument: its return value. */
    uint64_t (*trap)(uint32_t nr, uint64_t a0);
    /** @brief Starts a guest thread running fn(arg); a handle for join, negative when it cannot. */
    int (*spawn)(void (*fn)(void *), void *arg);
    /** @brief Waits for the thread of handle h to end. */
    void (*join)(int h);
    /** @brief The calling thread's own thread port name (the value an unfair lock holds). */
    uint32_t (*self_port)(void);
    /** @brief The host address of guest address at, for atomics on a lock word. */
    void *(*ptr)(uint64_t at);
    /** @brief Yields the calling thread for about a millisecond. */
    void (*nap)(void);
    /** @brief Whether the kernel takes a ULF_DEADLINE deadline in its own ticks: false for an x86_64 oracle run
     * under Rosetta on Apple silicon, which never returns from a deadline already past. */
    bool native_deadline;
    /** @brief The call with eight arguments (psynch takes up to eight; past six they come from the user stack on
     * x86_64): the result when it succeeds, the negated Darwin errno when it fails. */
    int64_t (*sys8)(uint32_t nr, const uint64_t a[8]);
    /** @brief Starts a thread the way libpthread's pthread_create does (bsdthread_create at the registered thread
     * start) running fn(arg); a handle for pjoin, negative when it cannot. */
    int (*pthread)(void (*fn)(void *), void *arg);
    /** @brief Waits until the thread of handle h has ended (bsdthread_terminate signalled its joiner). */
    void (*pjoin)(int h);
    /** @brief Whether the kernel answers a raw bsdthread_register: false for an x86_64 oracle run under Rosetta, which
     * takes the call itself and crashes the process on a second registration. */
    bool native_threads;
    /** @brief Runs fn(arg) once on a workqueue worker thread (libdispatch's global queue on the Mac, a
     * WQOPS_QUEUE_REQTHREADS worker through relift) and waits until it has run. */
    void (*wq_run)(void (*fn)(void *), void *arg);
} bt_env;

enum {
    BT_AT_FDCWD = -2,
    BT_O_RDONLY = 0,
    BT_O_RDWR = 2,
    BT_O_CREAT = 0x200,
    BT_O_DIRECTORY = 0x100000,
    BT_AT_SYMLINK_NOFOLLOW = 0x20,
    BT_AT_SYMLINK_FOLLOW = 0x40,
    BT_AT_REMOVEDIR = 0x80,
    BT_AT_NOFOLLOW_ANY = 0x800,
    BT_AT_BENEATH = 0x2000,
    BT_ELOOP = 62,
    BT_ENOTCAPABLE = 107,
    BT_EOPNOTSUPP = 102,
    BT_ESRCH = 3,
    BT_ENOTSUP = 45,
    BT_ENOSYS = 78,
    BT_EDOM = 33,
    BT_EALREADY = 37,
    BT_ETIMEDOUT = 60,
    BT_EOWNERDEAD = 105,
    BT_UL_CAW = 1,
    BT_UL_UNFAIR = 2,
    BT_UL_CAW64 = 5,
    BT_ULF_WAKE_ALL = 0x100,
    BT_ULF_WAKE_THREAD = 0x200,
    BT_ULF_NO_ERRNO = 0x1000000,
    BT_ULF_DEADLINE = 0x2000000,
    BT_RENAME_SWAP = 0x2,
    BT_RENAME_EXCL = 0x4,
    BT_EPERM = 1,
    BT_ENOENT = 2,
    BT_EBADF = 9,
    BT_EEXIST = 17,
    BT_ENOTDIR = 20,
    BT_EISDIR = 21,
    BT_EINVAL = 22,
    BT_ENOTEMPTY = 66,
    BT_S_IFMT = 0170000,
    BT_S_IFIFO = 0010000,
    BT_S_IFCHR = 0020000,
    BT_S_IFDIR = 0040000,
    BT_S_IFREG = 0100000,
    BT_S_IFLNK = 0120000,
};

#define BT_EXPECT(e, cond)                                                                                             \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #cond);                                       \
            (e)->failures++;                                                                                           \
        }                                                                                                              \
    } while (0)

#define BT_EQ(e, got, want)                                                                                            \
    do {                                                                                                               \
        int64_t bt_g = (int64_t)(got), bt_w = (int64_t)(want);                                                         \
        if (bt_g != bt_w) {                                                                                            \
            fprintf(stderr, "%s:%d: %s is %lld, want %lld\n", __FILE__, __LINE__, #got, (long long)bt_g,              \
                    (long long)bt_w);                                                                                  \
            (e)->failures++;                                                                                           \
        }                                                                                                              \
    } while (0)

static inline uint64_t bt_str(bt_env *e, const char *s)
{
    uint64_t n = strlen(s) + 1, at = e->mem(n);
    e->put(at, s, n);
    return at;
}

static inline uint64_t bt_path(bt_env *e, const char *name)
{
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", e->dir, name);
    return bt_str(e, p);
}

static inline int64_t bt0(bt_env *e, uint32_t nr) { return e->sys(nr, 0, 0, 0, 0, 0, 0); }

/** @brief The mode bits of name under directory descriptor d (fstatat64, BSD 470), nofollow as asked; -errno. */
static inline int64_t bt_mode(bt_env *e, int64_t d, const char *name, bool nofollow)
{
    uint64_t st = e->mem(144);
    int64_t rc = e->sys(470, (uint64_t)d, bt_str(e, name), st, nofollow ? BT_AT_SYMLINK_NOFOLLOW : 0, 0, 0);
    if (rc < 0)
        return rc;
    uint16_t mode;
    e->get(&mode, st + 4, 2);
    return mode;
}

static inline int64_t bt_nlink(bt_env *e, int64_t d, const char *name)
{
    uint64_t st = e->mem(144);
    int64_t rc = e->sys(470, (uint64_t)d, bt_str(e, name), st, 0, 0, 0);
    if (rc < 0)
        return rc;
    uint16_t n;
    e->get(&n, st + 6, 2);
    return n;
}

/**
 * @brief The *at calls, lchown and the vector reads and writes at an offset: mkdirat 475, fchmodat 467, fchownat 468,
 * fstatat 469 (the 32-bit-inode struct stat), linkat 471, unlinkat 472, readlinkat 473, symlinkat 474, renameat 465,
 * renameatx_np 488, mkfifoat 553, mknodat 554, lchown 364, preadv 540 and 542, pwritev 541 and 543.
 */
static inline void bt_at_calls(bt_env *e)
{
    BT_EQ(e, e->sys(475, (uint64_t)(int64_t)BT_AT_FDCWD, bt_path(e, "d"), 0755, 0, 0, 0), 0);
    BT_EQ(e, e->sys(475, (uint64_t)(int64_t)BT_AT_FDCWD, bt_path(e, "d"), 0755, 0, 0, 0), -BT_EEXIST);
    int64_t d = e->sys(463, (uint64_t)(int64_t)BT_AT_FDCWD, bt_str(e, e->dir), BT_O_RDONLY | BT_O_DIRECTORY, 0, 0, 0);
    BT_EXPECT(e, d >= 0);
    BT_EQ(e, e->sys(475, (uint64_t)d, bt_str(e, "e"), 0700, 0, 0, 0), 0);
    BT_EQ(e, bt_mode(e, d, "e", false), BT_S_IFDIR | 0700);
    BT_EQ(e, e->sys(475, 200, bt_str(e, "x"), 0700, 0, 0, 0), -BT_EBADF);

    int64_t f = e->sys(463, (uint64_t)d, bt_str(e, "f"), BT_O_CREAT | BT_O_RDWR, 0644, 0, 0);
    BT_EXPECT(e, f >= 0);
    BT_EQ(e, e->sys(475, (uint64_t)f, bt_str(e, "x"), 0700, 0, 0, 0), -BT_ENOTDIR);

    uint64_t iov = e->mem(32), a = bt_str(e, "hello"), b = bt_str(e, " world");
    uint64_t v[4] = { a, 5, b, 6 };
    e->put(iov, v, sizeof v);
    BT_EQ(e, e->sys(541, (uint64_t)f, iov, 2, 3, 0, 0), 11);
    BT_EQ(e, e->sys(543, (uint64_t)f, iov, 1, 14, 0, 0), 5);
    uint64_t back = e->mem(32), riov = e->mem(16);
    uint64_t rv[2] = { back, 32 };
    e->put(riov, rv, sizeof rv);
    BT_EQ(e, e->sys(540, (uint64_t)f, riov, 1, 0, 0, 0), 19);
    char got[20];
    e->get(got, back, 19);
    BT_EXPECT(e, memcmp(got, "\0\0\0hello worldhello", 19) == 0);
    BT_EQ(e, e->sys(542, (uint64_t)f, riov, 1, 9, 0, 0), 10);
    e->get(got, back, 10);
    BT_EXPECT(e, memcmp(got, "worldhello", 10) == 0);
    BT_EQ(e, e->sys(540, (uint64_t)f, riov, 1, (uint64_t)(int64_t)-1, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(540, 200, riov, 1, 0, 0, 0), -BT_EBADF);
    BT_EQ(e, e->sys(540, (uint64_t)f, riov, 1025, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(540, (uint64_t)f, riov, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(541, (uint64_t)d, iov, 1, 0, 0, 0), -BT_EBADF);

    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "f"), 0600, 0, 0, 0), 0);
    BT_EQ(e, bt_mode(e, d, "f", false), BT_S_IFREG | 0600);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "f"), 0644, 0x1, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "nope"), 0644, 0, 0, 0), -BT_ENOENT);
    BT_EQ(e, e->sys(468, (uint64_t)d, bt_str(e, "f"), 0xffffffffu, 0xffffffffu, 0, 0), 0);
    BT_EQ(e, e->sys(364, bt_path(e, "f"), 0xffffffffu, 0xffffffffu, 0, 0, 0), 0);
    if (bt0(e, 25) != 0) {
        BT_EQ(e, e->sys(468, (uint64_t)d, bt_str(e, "f"), 0, 0, 0, 0), -BT_EPERM);
        BT_EQ(e, e->sys(364, bt_path(e, "f"), 0, 0, 0, 0, 0), -BT_EPERM);
    }

    BT_EQ(e, e->sys(474, bt_str(e, "f"), (uint64_t)d, bt_str(e, "l"), 0, 0, 0), 0);
    BT_EQ(e, e->sys(474, bt_str(e, "f"), (uint64_t)d, bt_str(e, "l"), 0, 0, 0), -BT_EEXIST);
    uint64_t lb = e->mem(64);
    BT_EQ(e, e->sys(473, (uint64_t)d, bt_str(e, "l"), lb, 64, 0, 0), 1);
    char c = 0;
    e->get(&c, lb, 1);
    BT_EQ(e, c, 'f');
    BT_EQ(e, e->sys(473, (uint64_t)d, bt_str(e, "f"), lb, 64, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(473, (uint64_t)d, bt_str(e, "nope"), lb, 64, 0, 0), -BT_ENOENT);
    BT_EQ(e, bt_mode(e, d, "l", true) & BT_S_IFMT, BT_S_IFLNK);

    uint64_t st = e->mem(144);
    BT_EQ(e, e->sys(469, (uint64_t)d, bt_str(e, "f"), st, 0, 0, 0), 0);
    uint8_t s32[144];
    e->get(s32, st, sizeof s32);
    uint16_t mode32;
    uint32_t ino32;
    int64_t size32;
    uint64_t ino64;
    memcpy(&ino32, s32 + 4, 4);
    memcpy(&mode32, s32 + 8, 2);
    memcpy(&size32, s32 + 72, 8);
    BT_EQ(e, mode32, BT_S_IFREG | 0600);
    BT_EQ(e, size32, 19);
    BT_EQ(e, e->sys(470, (uint64_t)d, bt_str(e, "f"), st, 0, 0, 0), 0);
    e->get(&ino64, st + 8, 8);
    BT_EQ(e, ino32, (uint32_t)ino64);
    BT_EQ(e, e->sys(469, (uint64_t)d, bt_str(e, "l"), st, BT_AT_SYMLINK_NOFOLLOW, 0, 0), 0);
    e->get(&mode32, st + 8, 2);
    BT_EQ(e, mode32 & BT_S_IFMT, BT_S_IFLNK);
    BT_EQ(e, e->sys(469, (uint64_t)d, bt_str(e, "nope"), st, 0, 0, 0), -BT_ENOENT);

    BT_EQ(e, e->sys(471, (uint64_t)d, bt_str(e, "f"), (uint64_t)d, bt_str(e, "h"), 0, 0), 0);
    BT_EQ(e, bt_nlink(e, d, "f"), 2);
    BT_EQ(e, e->sys(471, (uint64_t)d, bt_str(e, "l"), (uint64_t)d, bt_str(e, "hl"), 0, 0), 0);
    BT_EQ(e, bt_mode(e, d, "hl", true) & BT_S_IFMT, BT_S_IFLNK);
    BT_EQ(e, e->sys(471, (uint64_t)d, bt_str(e, "l"), (uint64_t)d, bt_str(e, "hf"), BT_AT_SYMLINK_FOLLOW, 0), 0);
    BT_EQ(e, bt_mode(e, d, "hf", true) & BT_S_IFMT, BT_S_IFREG);
    BT_EQ(e, bt_nlink(e, d, "f"), 3);
    BT_EQ(e, e->sys(471, (uint64_t)d, bt_str(e, "f"), (uint64_t)d, bt_str(e, "h"), 0, 0), -BT_EEXIST);
    BT_EQ(e, e->sys(471, (uint64_t)d, bt_str(e, "f"), (uint64_t)d, bt_str(e, "h9"), 0x1, 0), -BT_EINVAL);

    BT_EQ(e, e->sys(465, (uint64_t)d, bt_str(e, "h"), (uint64_t)d, bt_str(e, "h3"), 0, 0), 0);
    BT_EQ(e, bt_mode(e, d, "h", true), -BT_ENOENT);
    BT_EQ(e, e->sys(465, (uint64_t)d, bt_str(e, "h3"), (uint64_t)d, bt_str(e, "e"), 0, 0), -BT_EISDIR);
    BT_EQ(e, e->sys(465, (uint64_t)d, bt_str(e, "e"), (uint64_t)d, bt_str(e, "h3"), 0, 0), -BT_ENOTDIR);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "f"), (uint64_t)d, bt_str(e, "h3"), BT_RENAME_EXCL, 0), -BT_EEXIST);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "h3"), (uint64_t)d, bt_str(e, "h4"), BT_RENAME_EXCL, 0), 0);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "h4"), (uint64_t)d, bt_str(e, "l"), BT_RENAME_SWAP, 0), 0);
    BT_EQ(e, bt_mode(e, d, "l", true) & BT_S_IFMT, BT_S_IFREG);
    BT_EQ(e, e->sys(473, (uint64_t)d, bt_str(e, "h4"), lb, 64, 0, 0), 1);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "h4"), (uint64_t)d, bt_str(e, "l"), BT_RENAME_SWAP | BT_RENAME_EXCL, 0),
          -BT_EINVAL);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "h4"), (uint64_t)d, bt_str(e, "l"), 0x100, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "h4"), (uint64_t)d, bt_str(e, "h5"), BT_RENAME_SWAP, 0), -BT_ENOENT);

    BT_EQ(e, e->sys(553, (uint64_t)d, bt_str(e, "p"), 0644, 0, 0, 0), 0);
    BT_EQ(e, bt_mode(e, d, "p", true), BT_S_IFIFO | 0644);
    BT_EQ(e, e->sys(553, (uint64_t)d, bt_str(e, "p"), 0644, 0, 0, 0), -BT_EEXIST);
    if (bt0(e, 25) != 0)
        BT_EQ(e, e->sys(554, (uint64_t)d, bt_str(e, "n"), BT_S_IFCHR | 0644, 0, 0, 0), -BT_EPERM);

    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "e"), 0, 0, 0, 0), -BT_EPERM);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "f"), BT_AT_REMOVEDIR, 0, 0, 0), -BT_ENOTDIR);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "f"), 0x1, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(474, bt_str(e, "x"), (uint64_t)d, bt_str(e, "e/x"), 0, 0, 0), 0);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "e"), BT_AT_REMOVEDIR, 0, 0, 0), -BT_ENOTEMPTY);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "e/x"), 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "e"), BT_AT_REMOVEDIR, 0, 0, 0), 0);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "e"), BT_AT_REMOVEDIR, 0, 0, 0), -BT_ENOENT);
    const char *gone[] = { "f", "l", "h4", "hl", "hf", "p" };
    for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++)
        BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, gone[i]), 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(472, (uint64_t)(int64_t)BT_AT_FDCWD, bt_path(e, "d"), BT_AT_REMOVEDIR, 0, 0, 0), 0);
    BT_EQ(e, e->sys(6, (uint64_t)f, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(6, (uint64_t)d, 0, 0, 0, 0, 0), 0);
}

/**
 * @brief The lookup flags of the *at calls (AT_SYMLINK_NOFOLLOW_ANY 0x800, AT_RESOLVE_BENEATH 0x2000) and of
 * renameatx_np (RENAME_NOFOLLOW_ANY 0x10, RENAME_RESOLVE_BENEATH 0x20, RENAME_SECLUDE 0x1): ELOOP for a link anywhere,
 * ENOTCAPABLE for an absolute path or a step out, as the Mac answers them.
 */
static inline void bt_at_flags(bt_env *e)
{
    int64_t d = e->sys(463, (uint64_t)(int64_t)BT_AT_FDCWD, bt_str(e, e->dir), BT_O_RDONLY | BT_O_DIRECTORY, 0, 0, 0);
    BT_EXPECT(e, d >= 0);
    BT_EQ(e, e->sys(475, (uint64_t)d, bt_str(e, "sub"), 0755, 0, 0, 0), 0);
    int64_t f = e->sys(463, (uint64_t)d, bt_str(e, "sub/f"), BT_O_CREAT | BT_O_RDWR, 0644, 0, 0);
    BT_EXPECT(e, f >= 0);
    BT_EQ(e, e->sys(6, (uint64_t)f, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(474, bt_str(e, "sub"), (uint64_t)d, bt_str(e, "ls"), 0, 0, 0), 0);
    BT_EQ(e, e->sys(474, bt_str(e, ".."), (uint64_t)d, bt_str(e, "up"), 0, 0, 0), 0);
    BT_EQ(e, e->sys(474, bt_str(e, "sub/f"), (uint64_t)d, bt_str(e, "lf"), 0, 0, 0), 0);
    uint64_t st = e->mem(144);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "ls/f"), 0644, BT_AT_NOFOLLOW_ANY, 0, 0), -BT_ELOOP);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "sub/f"), 0640, BT_AT_NOFOLLOW_ANY, 0, 0), 0);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "lf"), 0640, BT_AT_NOFOLLOW_ANY, 0, 0), e->link_modes ? 0 : -BT_EOPNOTSUPP);
    BT_EQ(e, bt_mode(e, d, "sub/f", false), BT_S_IFREG | 0640);
    BT_EQ(e, e->sys(469, (uint64_t)d, bt_str(e, "lf"), st, BT_AT_NOFOLLOW_ANY | BT_AT_SYMLINK_NOFOLLOW, 0, 0), 0);
    BT_EQ(e, e->sys(469, (uint64_t)d, bt_str(e, "ls/f"), st, BT_AT_NOFOLLOW_ANY, 0, 0), -BT_ELOOP);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "ls/zz"), BT_AT_NOFOLLOW_ANY, 0, 0, 0), -BT_ELOOP);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "ls/f"), 0644, BT_AT_BENEATH, 0, 0), 0);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "sub/../sub/f"), 0644, BT_AT_BENEATH, 0, 0), 0);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "../x"), 0644, BT_AT_BENEATH, 0, 0), -BT_ENOTCAPABLE);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_path(e, "sub/f"), 0644, BT_AT_BENEATH, 0, 0), -BT_ENOTCAPABLE);
    BT_EQ(e, e->sys(467, (uint64_t)d, bt_str(e, "up/x"), 0644, BT_AT_BENEATH, 0, 0), -BT_ENOTCAPABLE);
    BT_EQ(e, e->sys(468, (uint64_t)d, bt_str(e, "../x"), 0xffffffffu, 0xffffffffu, BT_AT_BENEATH, 0), -BT_ENOTCAPABLE);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "../x"), BT_AT_BENEATH, 0, 0, 0), -BT_ENOTCAPABLE);
    BT_EQ(e, e->sys(471, (uint64_t)d, bt_str(e, "ls/f"), (uint64_t)d, bt_str(e, "h"), BT_AT_NOFOLLOW_ANY, 0), -BT_ELOOP);
    BT_EQ(e, e->sys(471, (uint64_t)d, bt_str(e, "sub/f"), (uint64_t)d, bt_str(e, "../h"), BT_AT_BENEATH, 0), -BT_ENOTCAPABLE);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "ls/f"), (uint64_t)d, bt_str(e, "sub/g"), 0x10, 0), -BT_ELOOP);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "sub/f"), (uint64_t)d, bt_str(e, "../g"), 0x20, 0), -BT_ENOTCAPABLE);
    BT_EQ(e, e->sys(488, (uint64_t)d, bt_str(e, "sub/f"), (uint64_t)d, bt_str(e, "sub/g"), 0x1, 0), 0);
    BT_EQ(e, bt_mode(e, d, "sub/g", true) & BT_S_IFMT, BT_S_IFREG);
    const char *gone[] = { "sub/g", "ls", "up", "lf" };
    for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++)
        BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, gone[i]), 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(472, (uint64_t)d, bt_str(e, "sub"), BT_AT_REMOVEDIR, 0, 0, 0), 0);
    BT_EQ(e, e->sys(6, (uint64_t)d, 0, 0, 0, 0, 0), 0);
}

/**
 * @brief A thread's override identity (settid 285, gettid 286, settid_with_pid 311), the group-set calls (287 to 290:
 * ENOTSUP), identitysvc (293: EPERM unentitled), getsid (310), a thread's cancellation state (331 to 333), mlockall and
 * munlockall (324, 325: ENOSYS), the memory level (453), thread CPU time (482), the clock discipline (527, 528) and
 * memorystatus_available_memory (534: 0 for a process without a memory limit).
 */
static inline void bt_proc(bt_env *e)
{
    bool root = bt0(e, 25) == 0;
    int64_t pid = bt0(e, 20);
    uint64_t u = e->mem(8), g = e->mem(8);
    BT_EQ(e, e->sys(286, u, g, 0, 0, 0, 0), -BT_ESRCH);
    BT_EQ(e, e->sys(311, 0, 1, 0, 0, 0, 0), -BT_ESRCH);
    if (!root) {
        BT_EQ(e, e->sys(285, 0, 0, 0, 0, 0, 0), -BT_EPERM);
        BT_EQ(e, e->sys(311, (uint64_t)pid, 1, 0, 0, 0, 0), -BT_EPERM);
        BT_EQ(e, e->sys(311, 0, 0, 0, 0, 0, 0), -BT_EPERM);
    }
    for (uint32_t nr = 287; nr <= 290; nr++)
        BT_EQ(e, e->sys(nr, 0, 0, 0, 0, 0, 0), -BT_ENOTSUP);
    BT_EQ(e, e->sys(293, 0, 0, 0, 0, 0, 0), -BT_EPERM);
    BT_EQ(e, e->sys(324, 1, 0, 0, 0, 0, 0), -BT_ENOSYS);
    BT_EQ(e, bt0(e, 325), -BT_ENOSYS);
    int64_t sid = e->sys(310, 0, 0, 0, 0, 0, 0);
    BT_EXPECT(e, sid > 0);
    BT_EQ(e, e->sys(310, (uint64_t)pid, 0, 0, 0, 0, 0), sid);
    BT_EQ(e, e->sys(310, 999999, 0, 0, 0, 0, 0), -BT_ESRCH);

    uint64_t th = e->trap(27, 0);
    BT_EXPECT(e, th != 0);
    BT_EQ(e, e->sys(332, 0x7777, 0, 0, 0, 0, 0), -BT_ESRCH);
    BT_EQ(e, e->sys(333, 0, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(333, 2, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(332, th, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(333, 0, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(333, 1, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(333, 0, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(333, 0, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(332, th, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, e->sys(333, 0, 0, 0, 0, 0, 0), -BT_EINVAL);

    uint64_t lv = e->mem(4);
    BT_EQ(e, e->sys(453, lv, 0, 0, 0, 0, 0), 0);
    int32_t level = -1;
    e->get(&level, lv, 4);
    BT_EXPECT(e, level >= 0 && level <= 100);
    int64_t t0 = bt0(e, 482);
    volatile uint64_t spin = 0;
    for (int i = 0; i < 2000000; i++)
        spin += (uint64_t)i;
    int64_t t1 = bt0(e, 482);
    BT_EXPECT(e, t0 > 0 && t1 > t0);
    BT_EQ(e, bt0(e, 534), 0);

    uint64_t ntv = e->mem(48);
    int64_t state = e->sys(528, ntv, 0, 0, 0, 0, 0);
    BT_EXPECT(e, state >= 0 && state <= 5);
    int64_t sec = 0, nsec = -1;
    int32_t st2 = -1;
    e->get(&sec, ntv, 8);
    e->get(&nsec, ntv + 8, 8);
    e->get(&st2, ntv + 40, 4);
    BT_EXPECT(e, sec > 1700000000 && nsec >= 0 && nsec < 1000000000);
    BT_EQ(e, st2, state);
    uint64_t tx = e->mem(136);
    int64_t astate = e->sys(527, tx, 0, 0, 0, 0, 0);
    BT_EQ(e, astate, state);
    uint32_t modes = 1;
    e->put(tx, &modes, 4);
    if (!root)
        BT_EQ(e, e->sys(527, tx, 0, 0, 0, 0, 0), -BT_EPERM);
}

/** @brief ulock_wait (515), ulock_wait2 (544) and ulock_wake (516) on one thread: argument checks, value mismatch,
 * timeouts in microseconds and nanoseconds, a deadline, EOWNERDEAD for an unfair lock word that names no thread or
 * the caller, ENOENT for a wake with no waiter, ESRCH for a directed wake of no thread, and ULF_NO_ERRNO. */
static inline void bt_ulock_single(bt_env *e)
{
    uint64_t w = e->mem(16);
    uint32_t v = 7;
    e->put(w, &v, 4);
    BT_EQ(e, e->sys(515, BT_UL_CAW, w, 8, 0, 0, 0), 0);
    BT_EQ(e, e->sys(515, BT_UL_CAW, w, 7, 1000, 0, 0), -BT_ETIMEDOUT);
    BT_EQ(e, e->sys(544, BT_UL_CAW, w, 7, 1000000, 0, 0), -BT_ETIMEDOUT);
    if (e->native_deadline)
        BT_EQ(e, e->sys(544, BT_UL_CAW | BT_ULF_DEADLINE, w, 7, 1, 0, 0), -BT_ETIMEDOUT);
    BT_EQ(e, e->sys(544, BT_UL_CAW | BT_ULF_NO_ERRNO, w, 7, 1000, 0, 0), -BT_ETIMEDOUT);
    BT_EQ(e, e->sys(544, BT_UL_CAW64, w, 7, 1000, 0, 0), -BT_ETIMEDOUT);
    BT_EQ(e, e->sys(544, BT_UL_CAW64, w + 4, 7, 1000, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(515, BT_UL_CAW, w + 2, 7, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(515, BT_UL_CAW, 0, 7, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(515, 9, w, 7, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(515, BT_UL_CAW | BT_ULF_WAKE_ALL, w, 7, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(515, 9 | BT_ULF_NO_ERRNO, w, 7, 0, 0, 0), -BT_EINVAL);
    v = 0xeeeeeeeeu;
    e->put(w, &v, 4);
    BT_EQ(e, e->sys(515, BT_UL_UNFAIR, w, v, 0, 0, 0), -BT_EOWNERDEAD);
    v = e->self_port() & ~1u;
    e->put(w, &v, 4);
    BT_EQ(e, e->sys(515, BT_UL_UNFAIR, w, v, 0, 0, 0), -BT_EOWNERDEAD);
    BT_EQ(e, e->sys(516, BT_UL_CAW, w, 0, 0, 0, 0), -BT_ENOENT);
    BT_EQ(e, e->sys(516, BT_UL_UNFAIR, w, 0, 0, 0, 0), -BT_ENOENT);
    BT_EQ(e, e->sys(516, BT_UL_CAW | BT_ULF_NO_ERRNO, w, 0, 0, 0, 0), -BT_ENOENT);
    BT_EQ(e, e->sys(516, BT_UL_CAW | BT_ULF_WAKE_THREAD, w, 0x1234, 0, 0, 0), -BT_ESRCH);
    BT_EQ(e, e->sys(516, BT_UL_UNFAIR | BT_ULF_WAKE_THREAD, w, 0x1234, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(516, BT_UL_CAW | BT_ULF_WAKE_THREAD | BT_ULF_WAKE_ALL, w, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(516, BT_UL_CAW | 0x400, w, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(516, 9, w, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(516, BT_UL_CAW, 0, 0, 0, 0, 0), -BT_EINVAL);
}

typedef struct bt_ul {
    bt_env *e;
    uint64_t word;
    uint64_t counter;
    int iters;
    uint32_t port;
    int64_t rc;
    volatile int arrived;
} bt_ul;

static inline void bt_ul_wait_word0(void *p)
{
    bt_ul *u = p;
    __atomic_store_n(&u->port, u->e->self_port(), __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&u->arrived, 1, __ATOMIC_SEQ_CST);
    u->rc = u->e->sys(515, BT_UL_CAW, u->word, 0, 0, 0, 0);
}

/** @brief Blocking waits woken by another thread: a wake-one releases exactly one waiter and reports how many stay;
 * EDOM for a wait or wake with another opcode while one waits; a directed wake (ULF_WAKE_THREAD) of a waiting thread;
 * a wake-all of three waiters. Each step retries a wake until the waiter is queued, so no step depends on timing. */
static inline void bt_ulock_wake(bt_env *e)
{
    bt_ul u = { .e = e, .word = e->mem(16) };
    int h = e->spawn(bt_ul_wait_word0, &u);
    BT_EXPECT(e, h >= 0);
    int64_t rc;
    while ((rc = e->sys(516, BT_UL_CAW64, u.word, 0, 0, 0, 0)) == -BT_ENOENT)
        e->nap();
    BT_EQ(e, rc, -BT_EDOM);
    BT_EQ(e, e->sys(515, BT_UL_CAW64, u.word, 0, 0, 0, 0), -BT_EDOM);
    BT_EQ(e, e->sys(516, BT_UL_CAW, u.word, 0, 0, 0, 0), 0);
    e->join(h);
    BT_EQ(e, u.rc, 0);
    BT_EQ(e, e->sys(516, BT_UL_CAW, u.word, 0, 0, 0, 0), -BT_ENOENT);

    u.arrived = 0;
    u.port = 0;
    h = e->spawn(bt_ul_wait_word0, &u);
    while (!__atomic_load_n(&u.arrived, __ATOMIC_SEQ_CST))
        e->nap();
    while ((rc = e->sys(516, BT_UL_CAW | BT_ULF_WAKE_THREAD, u.word, __atomic_load_n(&u.port, __ATOMIC_SEQ_CST), 0, 0, 0))
           == -BT_ENOENT || rc == -BT_EALREADY || rc == -BT_ESRCH)
        e->nap();
    BT_EQ(e, rc, 0);
    e->join(h);
    BT_EQ(e, u.rc, 0);

    bt_ul three[3];
    int hs[3];
    for (int i = 0; i < 3; i++) {
        three[i] = (bt_ul){ .e = e, .word = u.word };
        hs[i] = e->spawn(bt_ul_wait_word0, &three[i]);
    }
    for (int i = 0; i < 3; i++)
        while (!__atomic_load_n(&three[i].arrived, __ATOMIC_SEQ_CST))
            e->nap();
    uint32_t one = 1;
    e->put(u.word, &one, 4);
    e->sys(516, BT_UL_CAW | BT_ULF_WAKE_ALL, u.word, 0, 0, 0, 0);
    for (int i = 0; i < 3; i++) {
        e->join(hs[i]);
        BT_EXPECT(e, three[i].rc >= 0 && three[i].rc <= 2);
    }
    BT_EQ(e, e->sys(516, BT_UL_CAW, u.word, 0, 0, 0, 0), -BT_ENOENT);
}

static inline void bt_ul_caw_lock(bt_env *e, uint32_t *w, uint64_t at)
{
    uint32_t z = 0;
    if (__atomic_compare_exchange_n(w, &z, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    while (__atomic_exchange_n(w, 2, __ATOMIC_ACQUIRE) != 0)
        e->sys(515, BT_UL_CAW | BT_ULF_NO_ERRNO, at, 2, 0, 0, 0);
}

static inline void bt_ul_caw_unlock(bt_env *e, uint32_t *w, uint64_t at)
{
    if (__atomic_exchange_n(w, 0, __ATOMIC_RELEASE) == 2)
        e->sys(516, BT_UL_CAW | BT_ULF_NO_ERRNO, at, 0, 0, 0, 0);
}

static inline void bt_ul_caw_worker(void *p)
{
    bt_ul *u = p;
    uint32_t *w = u->e->ptr(u->word);
    volatile uint64_t *c = u->e->ptr(u->counter);
    for (int i = 0; i < u->iters; i++) {
        bt_ul_caw_lock(u->e, w, u->word);
        uint64_t x = *c;
        *c = x + 1;
        bt_ul_caw_unlock(u->e, w, u->word);
    }
}

static inline void bt_ul_unfair_lock(bt_env *e, uint32_t *w, uint64_t at, uint32_t me)
{
    bool waited = false;
    for (;;) {
        uint32_t cur = 0;
        if (__atomic_compare_exchange_n(w, &cur, waited ? (me & ~1u) : me, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return;
        if (cur & 1u) {
            if (!__atomic_compare_exchange_n(w, &cur, cur & ~1u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                continue;
            cur &= ~1u;
        }
        int64_t rc = e->sys(515, BT_UL_UNFAIR | BT_ULF_NO_ERRNO, at, cur, 0, 0, 0);
        (void)rc;
        waited = true;
    }
}

static inline void bt_ul_unfair_unlock(bt_env *e, uint32_t *w, uint64_t at)
{
    uint32_t old = __atomic_exchange_n(w, 0, __ATOMIC_RELEASE);
    if (!(old & 1u))
        e->sys(516, BT_UL_UNFAIR | BT_ULF_NO_ERRNO, at, 0, 0, 0, 0);
}

static inline void bt_ul_unfair_worker(void *p)
{
    bt_ul *u = p;
    uint32_t *w = u->e->ptr(u->word);
    volatile uint64_t *c = u->e->ptr(u->counter);
    uint32_t me = u->e->self_port();
    for (int i = 0; i < u->iters; i++) {
        bt_ul_unfair_lock(u->e, w, u->word, me);
        uint64_t x = *c;
        *c = x + 1;
        bt_ul_unfair_unlock(u->e, w, u->word);
    }
}

/** @brief Mutual exclusion under contention: four threads each take a lock 20000 times and add one to a shared
 * counter it guards, once with a compare-and-wait mutex (UL_COMPARE_AND_WAIT) and once with an unfair lock holding
 * the owner's thread port (UL_UNFAIR_LOCK, the os_unfair_lock protocol). Any lost wake hangs the test (its alarm);
 * any broken exclusion loses an increment. */
static inline void bt_ulock_contention(bt_env *e)
{
    for (int kind = 0; kind < 2; kind++) {
        enum { N = 4, ITERS = 20000 };
        uint64_t word = e->mem(16), counter = e->mem(16);
        bt_ul u[N];
        int h[N];
        for (int i = 0; i < N; i++) {
            u[i] = (bt_ul){ .e = e, .word = word, .counter = counter, .iters = ITERS };
            h[i] = e->spawn(kind ? bt_ul_unfair_worker : bt_ul_caw_worker, &u[i]);
            BT_EXPECT(e, h[i] >= 0);
        }
        for (int i = 0; i < N; i++)
            e->join(h[i]);
        uint64_t total = 0;
        e->get(&total, counter, 8);
        BT_EQ(e, total, (uint64_t)N * ITERS);
        uint32_t left = 9;
        e->get(&left, word, 4);
        BT_EQ(e, left, 0);
    }
}

enum {
    BT_EINTR = 4,
    BT_EBUSY = 16,
    BT_PS_INC = 0x100,
    BT_PS_K = 0x1,
    BT_PS_E = 0x2,
    BT_PS_W = 0x4,
    BT_PS_UB = 0x40,
    BT_PS_MB = 0x40,
    BT_PS_IB = 0x80,
    BT_PS_SS = 0x1,
    BT_PS_SI = 0x2,
    BT_PS_SWSV = 0x4,
    BT_PS_CC = 0x1,
    BT_PS_CP = 0x2,
    BT_PS_FAIRSHARE = 0x40,
    BT_PS_FIRSTFIT = 0x80,
    BT_PS_PRIVATE = 0x20,
    BT_PS_NOTIFY = 0x1000,
    BT_PS_MUTEX = 0x2000,
    BT_PS_ECVCLEARED = 0x100,
    BT_PS_ECVPREPOST = 0x200,
};

#define BT_PS_CMASK 0xffffff00u

static inline int64_t bt_ps(bt_env *e, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4,
                            uint64_t a5, uint64_t a6, uint64_t a7)
{
    const uint64_t a[8] = { a0, a1, a2, a3, a4, a5, a6, a7 };
    return e->sys8(nr, a);
}

static inline uint64_t bt_ps_pack(uint32_t lo, uint32_t hi) { return (uint64_t)hi << 32 | lo; }

static inline bool bt_ps_higher(uint32_t x, uint32_t y)
{
    x &= BT_PS_CMASK;
    y &= BT_PS_CMASK;
    return x > y ? x - y < BT_PS_CMASK / 2 : y - x > BT_PS_CMASK / 2;
}

static inline bool bt_ps_lower(uint32_t x, uint32_t y) { return bt_ps_higher(y, x); }

static inline uint32_t bt_ps_diff(uint32_t x, uint32_t y)
{
    x &= BT_PS_CMASK;
    y &= BT_PS_CMASK;
    return x == y ? 0 : x > y ? x - y : (BT_PS_CMASK - y) + x + BT_PS_INC;
}

/**
 * @brief The psynch calls on one thread, each answer xnu's: psynch_rw_longrdlock (297) and psynch_rw_yieldwrlock (298)
 * ESRCH, psynch_rw_downgrade (299) and psynch_rw_upgrade (300) 0, psynch_rw_unlock2 (309) ENOTSUP; psynch_cvwait (305)
 * EINVAL for S at or past L, ETIMEDOUT with ECVCLEARED (0x100) when its timeout leaves L equal to S, a prepost of
 * psynch_cvsignal (304) or psynch_cvbroad (303) consumed with its updatebits, PBIT/CBIT in the signal's return,
 * ESRCH for a thread port that names no thread, EBUSY for a broadcast of more threads than a task has (2048);
 * psynch_cvclrprepost (312) for a condition and for a first-fit mutex prepost; psynch_mutexdrop (302) prepost taken
 * by psynch_mutexwait (301) in both policies; EINVAL for a condition call on an address a mutex prepost holds; and
 * the reader/writer grants of psynch_rw_unlock (308) preposts, a reader overlap (MBIT) and a stale unlock.
 */
static inline void bt_psynch_single(bt_env *e)
{
    uint64_t x = e->mem(16);
    BT_EQ(e, bt_ps(e, 297, x, BT_PS_INC, 0, 0, 0, 0, 0, 0), -BT_ESRCH);
    BT_EQ(e, bt_ps(e, 298, x, BT_PS_INC, 0, 0, 0, 0, 0, 0), -BT_ESRCH);
    BT_EQ(e, bt_ps(e, 299, x, BT_PS_INC, 0, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 300, x, BT_PS_INC, 0, 0, 0, 0, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 309, x, BT_PS_INC, 0, 0, 0, 0, 0, 0), -BT_ENOTSUP);
    BT_EQ(e, bt_ps(e, 309, 0, 0, 0, 0, 0, 0, 0, 0), -BT_ENOTSUP);

    uint64_t cv1 = e->mem(16);
    BT_EQ(e, bt_ps(e, 305, cv1, bt_ps_pack(0x100, 0x100), 0, 0, 0, 0, 0, 1000000), -BT_EINVAL);
    BT_EQ(e, bt_ps(e, 305, cv1, bt_ps_pack(0x100, 0x200), 0, 0, 0, 0, 0, 1000000), -BT_EINVAL);
    BT_EQ(e, bt_ps(e, 305, cv1, 0x100, 0, 0, 0, 0, 0, 1000000), -(BT_ETIMEDOUT | BT_PS_ECVCLEARED));
    BT_EQ(e, bt_ps(e, 305, cv1, 0x200, 0, 0, 0, 0, 0, 1000000), -BT_ETIMEDOUT);

    uint64_t cv2 = e->mem(16);
    BT_EQ(e, bt_ps(e, 304, cv2, bt_ps_pack(0x100, 0x100), 0, 0, 0, 0, 0, 0), BT_PS_CC);
    BT_EQ(e, bt_ps(e, 304, cv2, 0x200, 0x100, 0, 0, 0, 0, 0), BT_PS_CP);
    BT_EQ(e, bt_ps(e, 304, cv2, 0x200, 0x100, 0x1234, 0, 0, 0, 0), -BT_ESRCH);
    BT_EQ(e, bt_ps(e, 304, cv2, 0x200, 0x300, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, bt_ps(e, 305, cv2, 0x200, 0x100, 0, 0, 0, 0, 0), BT_PS_INC);
    BT_EQ(e, bt_ps(e, 303, cv2, 0x300, bt_ps_pack(0x200, 0x100), 0, 0, 0, 0, 0), BT_PS_CP);
    BT_EQ(e, bt_ps(e, 305, cv2, 0x200, 0x100, 0, 0, 0, 0, 0), BT_PS_INC | BT_PS_CP);
    BT_EQ(e, bt_ps(e, 312, cv2, 0x300, 0x100, 0x100, 0, 0x300, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 303, cv2, 0, 2049u << 8, 0, 0, 0, 0, 0), -BT_EBUSY);
    BT_EQ(e, bt_ps(e, 303, cv2, 0, 2048u << 8, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, bt_ps(e, 304, cv2, 0x200, 0x100, e->self_port(), 0, 0, 0, 0), BT_PS_CP);
    BT_EQ(e, bt_ps(e, 312, cv2, 0x200, 0x100, 0, 0, 0x200, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 304, cv2, bt_ps_pack(0x100, 0x100), 0, 0, 0, 0, 0, 0), BT_PS_CC);

    uint64_t m1 = e->mem(16), m2 = e->mem(16);
    BT_EQ(e, bt_ps(e, 302, m1, 0x200, 0x100, 0, BT_PS_FIRSTFIT, 0, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 301, m1, 0x203, 0x100, 0, BT_PS_FIRSTFIT, 0, 0, 0), 0x203);
    BT_EQ(e, bt_ps(e, 302, m2, 0x200, 0x100, 0, BT_PS_FAIRSHARE, 0, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 301, m2, 0x203, 0x100, 0, BT_PS_FAIRSHARE, 0, 0, 0), 0x203);
    BT_EQ(e, bt_ps(e, 302, m1, 0x200, 0x100, 0, BT_PS_FIRSTFIT, 0, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 304, m1, 0x200, 0x100, 0, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, bt_ps(e, 312, m1, 0x200, 0, 0, 0, 0, BT_PS_MUTEX | BT_PS_FIRSTFIT, 0), 0);
    BT_EQ(e, bt_ps(e, 304, m1, bt_ps_pack(0x100, 0x100), 0, 0, 0, 0, 0, 0), BT_PS_CC);

    uint64_t r1 = e->mem(16), r2 = e->mem(16);
    BT_EQ(e, bt_ps(e, 308, r1, 0x200, 0x100, 0x100, BT_PS_PRIVATE, 0, 0, 0), 0x200);
    BT_EQ(e, bt_ps(e, 306, r1, 0x200, 0x100, 0x100, BT_PS_PRIVATE, 0, 0, 0), BT_PS_INC);
    BT_EQ(e, bt_ps(e, 306, r1, 0x300, 0x100, 0x200, BT_PS_PRIVATE, 0, 0, 0), BT_PS_INC | BT_PS_MB);
    BT_EQ(e, bt_ps(e, 308, r1, 0x400, 0, 0x300, BT_PS_PRIVATE, 0, 0, 0), 0);
    BT_EQ(e, bt_ps(e, 308, r2, 0x205, 0x100, 0x100, BT_PS_PRIVATE, 0, 0, 0), 0x205);
    BT_EQ(e, bt_ps(e, 307, r2, 0x205, 0x100, 0x100, BT_PS_PRIVATE, 0, 0, 0), BT_PS_INC | BT_PS_K | BT_PS_E);
}

typedef struct bt_pw {
    bt_env *e;
    uint64_t obj;
    uint32_t port;
    int64_t rc[3];
    volatile int arrived;
} bt_pw;

static inline void bt_pw_cvwait(void *p)
{
    bt_pw *w = p;
    w->rc[0] = w->e->sys(332, w->e->self_port(), 0, 0, 0, 0, 0);
    w->rc[1] = bt_ps(w->e, 305, w->obj, 0x100, 0, 0, 0, 0, 0, 0);
    w->rc[2] = w->e->sys(333, 0, 0, 0, 0, 0, 0);
}

static inline void bt_pw_cvsleep(void *p)
{
    bt_pw *w = p;
    __atomic_store_n(&w->port, w->e->self_port(), __ATOMIC_SEQ_CST);
    __atomic_store_n(&w->arrived, 1, __ATOMIC_SEQ_CST);
    w->rc[1] = bt_ps(w->e, 305, w->obj, 0x100, 0, 0, 0, 0, 0, 0);
    w->rc[2] = w->e->sys(333, 0, 0, 0, 0, 0, 0);
}

static inline void bt_pw_mutexwait(void *p)
{
    bt_pw *w = p;
    w->rc[0] = w->e->sys(332, w->e->self_port(), 0, 0, 0, 0, 0);
    __atomic_store_n(&w->arrived, 1, __ATOMIC_SEQ_CST);
    w->rc[1] = bt_ps(w->e, 301, w->obj, 0x103, 0, 0, BT_PS_FIRSTFIT, 0, 0, 0);
    w->rc[2] = w->e->sys(333, 0, 0, 0, 0, 0, 0);
}

static inline void bt_pw_rdlock(void *p)
{
    bt_pw *w = p;
    w->rc[0] = w->e->sys(332, w->e->self_port(), 0, 0, 0, 0, 0);
    __atomic_store_n(&w->arrived, 1, __ATOMIC_SEQ_CST);
    w->rc[1] = bt_ps(w->e, 306, w->obj, 0x200, 0x100, 0x100, BT_PS_PRIVATE, 0, 0, 0);
    w->rc[2] = w->e->sys(333, 0, 0, 0, 0, 0, 0);
}

/**
 * @brief Cancellation (__pthread_markcancel, 332) of a thread that waits in psynch: a condition wait ends with EINTR
 * (here with ECVCLEARED, as its own L equals S after it leaves), whether the thread marked itself before it blocked
 * or another thread marked it while it slept; a mutex wait and a reader wait are not interrupted and end with the grant of the drop or unlock that
 * follows, whichever of the two reached the kernel first. */
static inline void bt_psynch_cancel(bt_env *e)
{
    bt_pw w = { .e = e, .obj = e->mem(16) };
    int h = e->spawn(bt_pw_cvwait, &w);
    BT_EXPECT(e, h >= 0);
    e->join(h);
    BT_EQ(e, w.rc[0], 0);
    BT_EQ(e, w.rc[1], -(BT_EINTR | BT_PS_ECVCLEARED));
    BT_EQ(e, w.rc[2], 0);

    bt_pw s = { .e = e, .obj = e->mem(16) };
    h = e->spawn(bt_pw_cvsleep, &s);
    while (!__atomic_load_n(&s.arrived, __ATOMIC_SEQ_CST))
        e->nap();
    for (int i = 0; i < 5; i++)
        e->nap();
    BT_EQ(e, e->sys(332, __atomic_load_n(&s.port, __ATOMIC_SEQ_CST), 0, 0, 0, 0, 0), 0);
    e->join(h);
    BT_EQ(e, s.rc[1], -(BT_EINTR | BT_PS_ECVCLEARED));
    BT_EQ(e, s.rc[2], 0);

    bt_pw m = { .e = e, .obj = e->mem(16) };
    h = e->spawn(bt_pw_mutexwait, &m);
    while (!__atomic_load_n(&m.arrived, __ATOMIC_SEQ_CST))
        e->nap();
    for (int i = 0; i < 5; i++)
        e->nap();
    BT_EQ(e, bt_ps(e, 302, m.obj, 0x100, 0x100, 0, BT_PS_FIRSTFIT, 0, 0, 0), 0);
    e->join(h);
    BT_EQ(e, m.rc[0], 0);
    BT_EQ(e, m.rc[1], 0x103);
    BT_EQ(e, m.rc[2], 0);

    bt_pw r = { .e = e, .obj = e->mem(16) };
    h = e->spawn(bt_pw_rdlock, &r);
    while (!__atomic_load_n(&r.arrived, __ATOMIC_SEQ_CST))
        e->nap();
    for (int i = 0; i < 5; i++)
        e->nap();
    int64_t u = bt_ps(e, 308, r.obj, 0x200, 0x100, 0x100, BT_PS_PRIVATE, 0, 0, 0);
    BT_EXPECT(e, u == BT_PS_INC || u == 0x200);
    e->join(h);
    BT_EQ(e, r.rc[0], 0);
    BT_EQ(e, r.rc[1], BT_PS_INC);
    BT_EQ(e, r.rc[2], 0);
}

static inline void bt_pm_lock(bt_env *e, uint64_t at, uint32_t flags, int *bad)
{
    uint64_t *seq = e->ptr(at);
    bool ff = flags == BT_PS_FIRSTFIT;
    uint64_t old = __atomic_load_n(seq, __ATOMIC_RELAXED), nw;
    bool got;
    do {
        uint32_t l = (uint32_t)old;
        got = !(l & BT_PS_E);
        if (ff)
            l = got ? l | BT_PS_E : l + BT_PS_INC;
        else
            l = (l + BT_PS_INC) | BT_PS_E | BT_PS_K;
        nw = bt_ps_pack(l, (uint32_t)(old >> 32));
    } while (!__atomic_compare_exchange_n(seq, &old, nw, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED));
    while (!got) {
        int64_t rc;
        do
            rc = bt_ps(e, 301, at, (uint32_t)nw, (uint32_t)(nw >> 32), 0, flags, 0, 0, 0);
        while (rc == -BT_EINTR);
        if (rc < 0) {
            (*bad)++;
            return;
        }
        old = __atomic_load_n(seq, __ATOMIC_RELAXED);
        if (!ff) {
            for (;;) {
                uint32_t l = (uint32_t)old;
                if ((l & (BT_PS_K | BT_PS_E)) == (BT_PS_K | BT_PS_E))
                    break;
                nw = bt_ps_pack(l | BT_PS_K | BT_PS_E, (uint32_t)(old >> 32));
                if (__atomic_compare_exchange_n(seq, &old, nw, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                    break;
            }
            return;
        }
        do {
            uint32_t l = (uint32_t)old;
            got = !(l & BT_PS_E);
            l = got ? l | BT_PS_E : l + BT_PS_INC;
            nw = bt_ps_pack(l, (uint32_t)(old >> 32));
        } while (!__atomic_compare_exchange_n(seq, &old, nw, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED));
    }
}

/** @brief Releases the mutex at at; the words it stored in out when the release needs the kernel (NOTIFY). */
static inline bool bt_pm_release(bt_env *e, uint64_t at, uint32_t flags, uint64_t *out, int *bad)
{
    uint64_t *seq = e->ptr(at);
    bool ff = flags == BT_PS_FIRSTFIT, notify;
    uint64_t old = __atomic_load_n(seq, __ATOMIC_RELAXED), nw;
    do {
        uint32_t l = (uint32_t)old, u = (uint32_t)(old >> 32);
        notify = false;
        if (ff) {
            notify = bt_ps_diff(l, u) > 0;
            l &= ~(uint32_t)BT_PS_E;
            if (notify)
                u += BT_PS_INC;
        } else {
            if (bt_ps_diff(l, u) == 0) {
                (*bad)++;
                return false;
            }
            u += BT_PS_INC;
            if ((l & BT_PS_CMASK) == (u & BT_PS_CMASK))
                l &= ~(uint32_t)(BT_PS_K | BT_PS_E);
            else
                notify = true;
        }
        nw = bt_ps_pack(l, u);
    } while (!__atomic_compare_exchange_n(seq, &old, nw, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    *out = nw;
    return notify;
}

static inline void bt_pm_unlock(bt_env *e, uint64_t at, uint32_t flags, int *bad)
{
    uint64_t nw;
    if (bt_pm_release(e, at, flags, &nw, bad)) {
        int64_t rc = bt_ps(e, 302, at, (uint32_t)nw, (uint32_t)(nw >> 32), 0, flags, 0, 0, 0);
        if (rc < 0 && rc != -BT_EINTR)
            (*bad)++;
    }
}

typedef struct bt_pt {
    bt_env *e;
    uint64_t m, c1, c2, rw;
    uint32_t flags;
    int iters;
    int bad;
    int id;
    struct bt_pshared *sh;
} bt_pt;

typedef struct bt_pshared {
    volatile uint64_t counter;
    int buf[4];
    int count, head, produced, taken, total;
    uint64_t sum;
    volatile uint32_t gen;
    volatile int arrived;
    volatile int writer, readers;
    volatile uint64_t a, b;
} bt_pshared;

static inline void bt_pm_worker(void *p)
{
    bt_pt *t = p;
    for (int i = 0; i < t->iters; i++) {
        bt_pm_lock(t->e, t->m, t->flags, &t->bad);
        uint64_t x = t->sh->counter;
        t->sh->counter = x + 1;
        bt_pm_unlock(t->e, t->m, t->flags, &t->bad);
    }
}

/**
 * @brief Mutual exclusion under contention with libpthread's psynch mutex protocol on the raw calls (L and U words,
 * E/K bits, psynch_mutexwait and psynch_mutexdrop), first-fit and fair-share: four threads each take the mutex 20000
 * times around an increment of a shared counter. A lost grant hangs (the runner's alarm); a broken exclusion loses
 * an increment; the words end unlocked with as many unlocks as locks. */
static inline void bt_psynch_mutex(bt_env *e)
{
    for (int kind = 0; kind < 2; kind++) {
        enum { N = 4, ITERS = 20000 };
        bt_pshared sh = { 0 };
        uint64_t m = e->mem(16);
        bt_pt t[N];
        int h[N];
        for (int i = 0; i < N; i++) {
            t[i] = (bt_pt){ .e = e, .m = m, .flags = kind ? BT_PS_FAIRSHARE : BT_PS_FIRSTFIT, .iters = ITERS, .sh = &sh };
            h[i] = e->spawn(bt_pm_worker, &t[i]);
            BT_EXPECT(e, h[i] >= 0);
        }
        int bad = 0;
        for (int i = 0; i < N; i++) {
            e->join(h[i]);
            bad += t[i].bad;
        }
        BT_EQ(e, bad, 0);
        BT_EQ(e, sh.counter, (uint64_t)N * ITERS);
        uint32_t w[2];
        e->get(w, m, 8);
        BT_EQ(e, w[0] & (BT_PS_E | BT_PS_K), 0);
        BT_EQ(e, bt_ps_diff(w[0], w[1]), 0);
    }
}

static inline void bt_pc_update(bt_env *e, uint64_t cv, int err, uint32_t upd)
{
    if (err) {
        upd = BT_PS_INC;
        if (err & BT_PS_ECVCLEARED)
            upd |= BT_PS_CC;
        if (err & BT_PS_ECVPREPOST)
            upd |= BT_PS_CP;
    }
    uint64_t *ls = e->ptr(cv);
    uint32_t *up = e->ptr(cv + 8);
    uint64_t old = __atomic_load_n(ls, __ATOMIC_SEQ_CST), nw;
    uint32_t l, u, ns;
    bool clear;
    do {
        l = (uint32_t)old;
        uint32_t s = (uint32_t)(old >> 32);
        u = __atomic_load_n(up, __ATOMIC_SEQ_CST);
        ns = 0;
        clear = false;
        if (bt_ps_diff(l, s) == 0 && !(upd & BT_PS_CP)) {
            nw = old;
        } else {
            ns = (s & BT_PS_CMASK) + (upd & BT_PS_CMASK);
            ns |= (s & (BT_PS_CC | BT_PS_CP)) | (upd & (BT_PS_CC | BT_PS_CP));
            if ((ns & BT_PS_CMASK) == (l & BT_PS_CMASK) && (ns & (BT_PS_CC | BT_PS_CP)) == (BT_PS_CC | BT_PS_CP)) {
                ns &= ~(uint32_t)BT_PS_CP;
                clear = true;
            }
            nw = bt_ps_pack(l, ns);
        }
    } while (!__atomic_compare_exchange_n(ls, &old, nw, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
    if (clear)
        bt_ps(e, 312, cv, l, u, ns, 0, l, 0, 0);
}

/** @brief pthread_cond_timedwait_relative_np's psynch path on the raw calls (nsec 0: no timeout): ETIMEDOUT or 0. */
static inline int bt_pc_wait(bt_env *e, uint64_t cv, uint64_t mx, uint32_t nsec, int *bad)
{
    uint64_t *ls = e->ptr(cv);
    uint32_t *up = e->ptr(cv + 8);
    uint64_t old = __atomic_load_n(ls, __ATOMIC_SEQ_CST), nw;
    uint32_t savebits, ulval, nlval, u;
    do {
        u = __atomic_load_n(up, __ATOMIC_SEQ_CST);
        uint32_t l = (uint32_t)old, s = (uint32_t)(old >> 32);
        savebits = s & (BT_PS_CC | BT_PS_CP);
        ulval = s & BT_PS_CMASK;
        nlval = l + BT_PS_INC;
        nw = bt_ps_pack(nlval, ulval);
    } while (!__atomic_compare_exchange_n(ls, &old, nw, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
    uint64_t mseq = 0;
    bool notify = bt_pm_release(e, mx, BT_PS_FIRSTFIT, &mseq, bad);
    uint64_t cvlsgen = bt_ps_pack(nlval, ulval | savebits);
    int64_t rc = bt_ps(e, 305, cv, cvlsgen, u, notify ? mx : 0, notify ? mseq : 0,
                       BT_PS_FIRSTFIT | (notify ? BT_PS_NOTIFY : 0), 0, nsec);
    int res = 0;
    if (rc < 0) {
        int err = (int)-rc;
        if ((err & 0xff) == BT_ETIMEDOUT)
            res = BT_ETIMEDOUT;
        else if ((err & 0xff) != BT_EINTR)
            (*bad)++;
        bt_pc_update(e, cv, err, 0);
    } else if (rc != 0) {
        bt_pc_update(e, cv, 0, (uint32_t)rc);
    }
    bt_pm_lock(e, mx, BT_PS_FIRSTFIT, bad);
    return res;
}

/** @brief pthread_cond_signal and pthread_cond_broadcast's psynch path on the raw calls. */
static inline void bt_pc_signal(bt_env *e, uint64_t cv, bool all, int *bad)
{
    uint64_t *ls = e->ptr(cv);
    uint32_t *up = e->ptr(cv + 8);
    uint32_t l, s, u, ulval, diffgen;
    int uretry = 0;
    bool ureset = false;
    for (;;) {
        uint64_t old = __atomic_load_n(ls, __ATOMIC_SEQ_CST);
        l = (uint32_t)old;
        s = (uint32_t)(old >> 32);
        u = __atomic_load_n(up, __ATOMIC_SEQ_CST);
        diffgen = 0;
        if ((l & BT_PS_CMASK) == (s & BT_PS_CMASK) || (l & BT_PS_CMASK) == (u & BT_PS_CMASK)) {
            if (__atomic_compare_exchange_n(ls, &old, old, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                return;
            continue;
        }
        if (bt_ps_higher(s, l)) {
            e->nap();
            continue;
        }
        if (bt_ps_higher(u, l)) {
            if (++uretry > 8192) {
                if (ureset) {
                    (*bad)++;
                    return;
                }
                uint32_t want = u;
                if (__atomic_compare_exchange_n(up, &want, s & BT_PS_CMASK, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                    ureset = true;
                    uretry = 0;
                }
            }
            e->nap();
            continue;
        }
        ulval = bt_ps_lower(u, s) ? s & BT_PS_CMASK : u & BT_PS_CMASK;
        if (all) {
            diffgen = bt_ps_diff(l, ulval);
            ulval = l & BT_PS_CMASK;
        } else {
            ulval += BT_PS_INC;
        }
        uint32_t want = u;
        if (__atomic_compare_exchange_n(up, &want, ulval, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
    }
    uint64_t cvlsgen = bt_ps_pack(l, s);
    int64_t rc = all ? bt_ps(e, 303, cv, cvlsgen, bt_ps_pack(diffgen, u), 0, 0, 0, 0, 0)
                     : bt_ps(e, 304, cv, cvlsgen, u, 0, 0, 0, 0, 0);
    if (rc < 0)
        (*bad)++;
    else if (rc != 0)
        bt_pc_update(e, cv, 0, (uint32_t)rc);
}

static inline void bt_pc_producer(void *p)
{
    bt_pt *t = p;
    bt_pshared *sh = t->sh;
    for (int i = 0; i < t->iters; i++) {
        bt_pm_lock(t->e, t->m, BT_PS_FIRSTFIT, &t->bad);
        while (sh->count == 4)
            bt_pc_wait(t->e, t->c1, t->m, 0, &t->bad);
        sh->buf[(sh->head + sh->count) % 4] = t->id * 100000 + i;
        sh->count++;
        sh->produced++;
        bt_pc_signal(t->e, t->c2, false, &t->bad);
        bt_pm_unlock(t->e, t->m, BT_PS_FIRSTFIT, &t->bad);
    }
}

static inline void bt_pc_consumer(void *p)
{
    bt_pt *t = p;
    bt_pshared *sh = t->sh;
    for (;;) {
        bt_pm_lock(t->e, t->m, BT_PS_FIRSTFIT, &t->bad);
        while (sh->count == 0 && sh->taken < sh->total)
            bt_pc_wait(t->e, t->c2, t->m, (sh->taken & 1) ? 200000 : 0, &t->bad);
        if (sh->taken == sh->total) {
            bt_pm_unlock(t->e, t->m, BT_PS_FIRSTFIT, &t->bad);
            return;
        }
        sh->sum += (uint64_t)sh->buf[sh->head];
        sh->head = (sh->head + 1) % 4;
        sh->count--;
        sh->taken++;
        if (sh->taken == sh->total)
            bt_pc_signal(t->e, t->c2, true, &t->bad);
        bt_pc_signal(t->e, t->c1, false, &t->bad);
        bt_pm_unlock(t->e, t->m, BT_PS_FIRSTFIT, &t->bad);
    }
}

static inline void bt_pc_gate(void *p)
{
    bt_pt *t = p;
    bt_pshared *sh = t->sh;
    for (int round = 0; round < t->iters; round++) {
        bt_pm_lock(t->e, t->m, BT_PS_FIRSTFIT, &t->bad);
        uint32_t my = sh->gen;
        __atomic_add_fetch(&sh->arrived, 1, __ATOMIC_SEQ_CST);
        while (sh->gen == my)
            bt_pc_wait(t->e, t->c1, t->m, 0, &t->bad);
        bt_pm_unlock(t->e, t->m, BT_PS_FIRSTFIT, &t->bad);
    }
}

/**
 * @brief Condition variables under contention with libpthread's psynch condition protocol on the raw calls (L, S
 * and U words, psynch_cvwait dropping a first-fit mutex, psynch_cvsignal, psynch_cvbroad, psynch_cvclrprepost when
 * L meets S with both bits): a bounded buffer of four with two producers of 3000 items each and two consumers (half
 * their waits with a 200 us timeout), every item consumed once; then four threads that wait 200 times at a gate that
 * a broadcast opens. A lost wake hangs (the runner's alarm). */
static inline void bt_psynch_cond(bt_env *e)
{
    enum { P = 2, C = 2, ITEMS = 3000 };
    bt_pshared sh = { .total = P * ITEMS };
    uint64_t m = e->mem(16), c1 = e->mem(16), c2 = e->mem(16);
    bt_pt t[P + C];
    int h[P + C];
    for (int i = 0; i < P + C; i++) {
        t[i] = (bt_pt){ .e = e, .m = m, .c1 = c1, .c2 = c2, .iters = ITEMS, .sh = &sh, .id = i };
        h[i] = e->spawn(i < P ? bt_pc_producer : bt_pc_consumer, &t[i]);
        BT_EXPECT(e, h[i] >= 0);
    }
    int bad = 0;
    for (int i = 0; i < P + C; i++) {
        e->join(h[i]);
        bad += t[i].bad;
    }
    BT_EQ(e, bad, 0);
    BT_EQ(e, sh.taken, P * ITEMS);
    uint64_t want = 0;
    for (int p = 0; p < P; p++)
        for (int i = 0; i < ITEMS; i++)
            want += (uint64_t)(p * 100000 + i);
    BT_EQ(e, sh.sum, want);

    enum { G = 4, ROUNDS = 200 };
    bt_pshared gs = { 0 };
    uint64_t gm = e->mem(16), gc = e->mem(16);
    bt_pt g[G];
    int gh[G];
    for (int i = 0; i < G; i++) {
        g[i] = (bt_pt){ .e = e, .m = gm, .c1 = gc, .iters = ROUNDS, .sh = &gs };
        gh[i] = e->spawn(bt_pc_gate, &g[i]);
        BT_EXPECT(e, gh[i] >= 0);
    }
    int mbad = 0;
    for (int round = 1; round <= ROUNDS; round++) {
        while (__atomic_load_n(&gs.arrived, __ATOMIC_SEQ_CST) < G * round)
            e->nap();
        bt_pm_lock(e, gm, BT_PS_FIRSTFIT, &mbad);
        gs.gen++;
        bt_pc_signal(e, gc, true, &mbad);
        bt_pm_unlock(e, gm, BT_PS_FIRSTFIT, &mbad);
    }
    for (int i = 0; i < G; i++) {
        e->join(gh[i]);
        mbad += g[i].bad;
    }
    BT_EQ(e, mbad, 0);
}

static inline uint32_t bt_pr_modbits(uint32_t l, uint32_t upd, uint32_t save)
{
    uint32_t lv = l & 0xff, uv = upd & 0xff;
    uint32_t nl = (lv | uv) & ~(uint32_t)BT_PS_MB;
    if (!(uv & BT_PS_K) && !(lv & BT_PS_W))
        nl &= ~(uint32_t)BT_PS_K;
    if ((save & BT_PS_SWSV) && !(nl & BT_PS_W) && !(nl & BT_PS_E))
        nl |= BT_PS_W | BT_PS_K;
    return (l & BT_PS_CMASK) | nl;
}

static inline void bt_pr_update(bt_env *e, uint64_t rw, uint32_t upd)
{
    bool overlap = (upd & BT_PS_MB) != 0;
    uint64_t *ls = e->ptr(rw);
    uint64_t old = __atomic_load_n(ls, __ATOMIC_RELAXED), nw;
    do {
        uint32_t l = (uint32_t)old, s = (uint32_t)(old >> 32);
        nw = old;
        if (overlap || (s & BT_PS_SI)) {
            uint32_t save = s & BT_PS_SWSV;
            l = bt_pr_modbits(l, upd, save);
            s += upd & BT_PS_CMASK;
            if (!overlap)
                s &= BT_PS_CMASK;
            s &= ~(uint32_t)BT_PS_SWSV;
            nw = bt_ps_pack(l, s);
        }
    } while (!__atomic_compare_exchange_n(ls, &old, nw, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
}

static inline void bt_pr_lock(bt_env *e, uint64_t rw, bool rd, int *bad)
{
    uint64_t *ls = e->ptr(rw);
    uint32_t *up = e->ptr(rw + 8);
    uint64_t old = __atomic_load_n(ls, __ATOMIC_RELAXED), nw;
    uint32_t u;
    bool got;
    do {
        u = __atomic_load_n(up, __ATOMIC_RELAXED);
        uint32_t l = (uint32_t)old, s = (uint32_t)(old >> 32);
        got = rd ? !(l & (BT_PS_W | BT_PS_K)) : (l & BT_PS_UB) != 0;
        if (got) {
            if (rd)
                l &= ~(uint32_t)BT_PS_UB;
            else
                l = (l & BT_PS_CMASK) | BT_PS_IB | BT_PS_K | BT_PS_E;
            l += BT_PS_INC;
            s += BT_PS_INC;
        } else {
            if (rd)
                l &= ~(uint32_t)BT_PS_UB;
            else
                l |= BT_PS_K | BT_PS_W;
            l += BT_PS_INC;
            if (s & BT_PS_SS)
                s = (s & (0xffu & ~(uint32_t)BT_PS_SS)) | ((uint32_t)old & BT_PS_CMASK);
        }
        nw = bt_ps_pack(l, s);
    } while (!__atomic_compare_exchange_n(ls, &old, nw, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED));
    if (got)
        return;
    int64_t rc;
    do
        rc = bt_ps(e, rd ? 306 : 307, rw, (uint32_t)nw, u, (uint32_t)(nw >> 32), BT_PS_PRIVATE, 0, 0, 0);
    while (rc == -BT_EINTR);
    if (rc < 0) {
        (*bad)++;
        return;
    }
    bt_pr_update(e, rw, (uint32_t)rc);
}

static inline void bt_pr_unlock(bt_env *e, uint64_t rw, int *bad)
{
    uint64_t *ls = e->ptr(rw);
    uint32_t *up = e->ptr(rw + 8);
    uint64_t old = __atomic_load_n(ls, __ATOMIC_RELAXED), nw;
    uint32_t u = __atomic_load_n(up, __ATOMIC_RELAXED);
    if ((uint32_t)old & BT_PS_UB) {
        (*bad)++;
        return;
    }
    bool stored = false, drop;
    for (;;) {
        uint32_t l = (uint32_t)old, s = (uint32_t)(old >> 32);
        uint32_t nu = stored ? u : u + BT_PS_INC, lc = l & BT_PS_CMASK, nl = l, ns = s;
        drop = false;
        if (nu == lc) {
            nl = lc | BT_PS_IB | BT_PS_UB;
            ns = lc | BT_PS_SS;
        } else if ((l & (BT_PS_E | BT_PS_W | BT_PS_K)) && nu == (s & BT_PS_CMASK)) {
            drop = true;
            nl = lc | BT_PS_K;
            ns = s | BT_PS_SI;
            if (l & BT_PS_W)
                ns |= BT_PS_SWSV;
        }
        nw = bt_ps_pack(nl, ns);
        if (!stored) {
            uint32_t want = u;
            if (!__atomic_compare_exchange_n(up, &want, nu, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
                u = want;
                old = __atomic_load_n(ls, __ATOMIC_RELAXED);
                continue;
            }
            stored = true;
            u = nu;
        }
        if (__atomic_compare_exchange_n(ls, &old, nw, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            break;
    }
    if (drop) {
        int64_t rc;
        do
            rc = bt_ps(e, 308, rw, (uint32_t)old, u, (uint32_t)(nw >> 32), BT_PS_PRIVATE, 0, 0, 0);
        while (rc == -BT_EINTR);
        if (rc < 0)
            (*bad)++;
    }
}

static inline void bt_pr_worker(void *p)
{
    bt_pt *t = p;
    bt_pshared *sh = t->sh;
    for (int i = 0; i < t->iters; i++) {
        bool write = (i + t->id) % 4 == 0;
        bt_pr_lock(t->e, t->rw, !write, &t->bad);
        if (write) {
            if (__atomic_load_n(&sh->readers, __ATOMIC_SEQ_CST) || __atomic_exchange_n(&sh->writer, 1, __ATOMIC_SEQ_CST))
                t->bad++;
            sh->a++;
            sh->b++;
            __atomic_store_n(&sh->writer, 0, __ATOMIC_SEQ_CST);
        } else {
            __atomic_add_fetch(&sh->readers, 1, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&sh->writer, __ATOMIC_SEQ_CST) || sh->a != sh->b)
                t->bad++;
            __atomic_sub_fetch(&sh->readers, 1, __ATOMIC_SEQ_CST);
        }
        bt_pr_unlock(t->e, t->rw, &t->bad);
    }
}

/**
 * @brief Reader/writer exclusion under contention with libpthread's psynch rwlock protocol on the raw calls (L, S
 * and U words, U/K/E/W/I bits, psynch_rw_rdlock, psynch_rw_wrlock, psynch_rw_unlock and the updatebits it grants,
 * overlapping readers included): four threads take the lock 8000 times each, every fourth time to write; no reader
 * sees a writer or a half-made update, no writer sees anyone else inside, every write counts, and the lock ends
 * unlocked. */
static inline void bt_psynch_rwlock(bt_env *e)
{
    enum { N = 4, ITERS = 8000 };
    bt_pshared sh = { 0 };
    uint64_t rw = e->mem(16);
    uint32_t init[3] = { BT_PS_IB | BT_PS_UB, BT_PS_SS, 0 };
    e->put(rw, init, sizeof init);
    bt_pt t[N];
    int h[N];
    for (int i = 0; i < N; i++) {
        t[i] = (bt_pt){ .e = e, .rw = rw, .iters = ITERS, .sh = &sh, .id = i };
        h[i] = e->spawn(bt_pr_worker, &t[i]);
        BT_EXPECT(e, h[i] >= 0);
    }
    int bad = 0;
    for (int i = 0; i < N; i++) {
        e->join(h[i]);
        bad += t[i].bad;
    }
    BT_EQ(e, bad, 0);
    BT_EQ(e, sh.a, (uint64_t)N * ITERS / 4);
    BT_EQ(e, sh.b, sh.a);
    uint32_t w[3];
    e->get(w, rw, sizeof w);
    BT_EQ(e, w[0] & BT_PS_UB, BT_PS_UB);
    BT_EQ(e, w[0] & BT_PS_CMASK, w[2]);
}

/** @brief What one thread of bt_thread_create sees of itself. */
typedef struct bt_th {
    bt_env *e;
    uint32_t port, port2;
    int64_t tid;
    int *arrived;
    int need;
} bt_th;

static inline void bt_th_worker(void *p)
{
    bt_th *t = p;
    t->port = (uint32_t)t->e->trap(27, 0);
    t->tid = t->e->sys(372, 0, 0, 0, 0, 0, 0);
    t->port2 = (uint32_t)t->e->trap(27, 0);
    if (t->arrived) {
        __atomic_add_fetch(t->arrived, 1, __ATOMIC_SEQ_CST);
        while (__atomic_load_n(t->arrived, __ATOMIC_SEQ_CST) < t->need)
            t->e->nap();
    }
}

/**
 * @brief Threads made the way libpthread makes them: a second bsdthread_register fails with EINVAL (libpthread
 * registered first), as does one with a pthread size past 64 KiB; 32 threads made and joined one after another each
 * have a thread port of their own (not the main thread's, the same name every time they ask) and a thread id of their
 * own; 8 threads alive together have 8 different ports and ids.
 */
static inline void bt_thread_create(bt_env *e)
{
    enum { SEQ = 32, CONC = 8 };
    uint32_t main_port = (uint32_t)e->trap(27, 0);
    int64_t main_tid = e->sys(372, 0, 0, 0, 0, 0, 0);
    BT_EXPECT(e, main_port != 0);
    BT_EXPECT(e, main_tid > 0);
    uint64_t data = e->mem(56);
    uint64_t version = 56;
    e->put(data, &version, 8);
    if (e->native_threads) {
        BT_EQ(e, e->sys(366, 0x1000, 0x2000, 0x2000, data, 56, 0), -BT_EINVAL);
        BT_EQ(e, e->sys(366, 0x1000, 0x2000, 0x10001, 0, 0, 0), -BT_EINVAL);
        BT_EQ(e, e->sys(366, 0x1000, 0x2000, 0x2000, 0, 0, 0x40), -BT_EINVAL);
    }
    for (int i = 0; i < SEQ; i++) {
        bt_th t = { .e = e };
        int h = e->pthread(bt_th_worker, &t);
        BT_EXPECT(e, h >= 0);
        if (h < 0)
            return;
        e->pjoin(h);
        BT_EXPECT(e, t.port != 0 && t.port != main_port);
        BT_EQ(e, t.port2, t.port);
        BT_EXPECT(e, t.tid > 0 && t.tid != main_tid);
    }
    int arrived = 0;
    bt_th t[CONC];
    int h[CONC];
    for (int i = 0; i < CONC; i++) {
        t[i] = (bt_th){ .e = e, .arrived = &arrived, .need = CONC };
        h[i] = e->pthread(bt_th_worker, &t[i]);
        BT_EXPECT(e, h[i] >= 0);
    }
    for (int i = 0; i < CONC; i++)
        if (h[i] >= 0)
            e->pjoin(h[i]);
    for (int i = 0; i < CONC; i++) {
        BT_EXPECT(e, t[i].port != 0 && t[i].port != main_port);
        BT_EXPECT(e, t[i].tid > 0 && t[i].tid != main_tid);
        for (int j = 0; j < i; j++) {
            BT_EXPECT(e, t[i].port != t[j].port);
            BT_EXPECT(e, t[i].tid != t[j].tid);
        }
    }
}


/** @brief What bt_workq_answers' worker part saw. */
typedef struct bt_wqa {
    bt_env *e;
    int64_t r[10];
} bt_wqa;

static inline void bt_wqa_worker(void *p)
{
    bt_wqa *w = p;
    bt_env *e = w->e;
    uint32_t self = (uint32_t)e->trap(27, 0);
    w->r[0] = e->sys(368, 0x200, 0, 0x8ff, 0, 0, 0);
    w->r[1] = e->sys(368, 0x200, 0, 0, 0, 0, 0);
    w->r[2] = e->sys(478, 0x200, 0, 0, 0, 0, 0);
    w->r[3] = e->sys(478, 0x1000, 1, 0, 0, 0, 0);
    w->r[4] = e->sys(478, 0x400, self, 0x8ff, 0, 0, 0);
    w->r[5] = e->sys(478, 0x100, 0x8ff, 0, 8, 0, 0);
    w->r[6] = e->sys(368, 0x40, 0x1000, 1, 0, 0, 0);
    w->r[7] = e->sys(478, 0x100, 0, 0, 0x10, 0, 0);
    w->r[8] = e->sys(478, 0x200, 0, 0, 0, 0, 0);
}

/**
 * @brief workq_kernreturn and bsdthread_ctl as the Mac answers them (Mac14,3, macOS 26.4.1; the workqueue opened, as
 * libdispatch opens it): a thread return, narrowing check or dispatch override from a thread that is no worker is
 * EINVAL or EPERM, the event manager priority takes a QoS with a relative priority of 0 or below or a scheduling
 * priority, a request for no threads or with no QoS is EINVAL, the commands xnu dropped are ENOTSUP, the parallelism of
 * each QoS is the Mac's (4 performance and 4 efficiency cores), the signal mask a worker may keep excludes the
 * per-thread signals, and SET_SELF reports each failing part as xnu orders them. On a worker the same calls succeed,
 * timeshare is ENOTSUP and a kevent return with events and no kqueue is EINVAL.
 */
static inline void bt_workq_answers(bt_env *e)
{
    uint32_t self = (uint32_t)e->trap(27, 0);
    static const struct {
        uint32_t nr;
        uint64_t a[4];
        int64_t want;
    } c[] = {
        { 367, { 0 }, 0 },
        { 368, { 0x4 }, -BT_EINVAL },
        { 368, { 0x40 }, -BT_EINVAL },
        { 368, { 0x100 }, -BT_EINVAL },
        { 368, { 0x200, 0, 0x8ff }, -BT_EINVAL },
        { 368, { 0x80, 0, 0 }, -BT_EINVAL },
        { 368, { 0x80, 0, 0x15ff }, 0 },
        { 368, { 0x80, 0, 0x1500 }, -BT_EINVAL },
        { 368, { 0x80, 0, 0x200000ff }, 0 },
        { 368, { 0x999 }, -BT_EINVAL },
        { 368, { 0x20, 0, 0, 0x8ff }, -BT_EINVAL },
        { 368, { 0x20, 0, 1, 0 }, -BT_EINVAL },
        { 368, { 0x20, 0, 0x10000, 0x8ff }, -BT_EINVAL },
        { 368, { 0x30, 0, 0, 0x8ff }, -BT_EINVAL },
        { 368, { 0x400, 0, 0 }, -BT_ENOTSUP },
        { 478, { 0x10 }, -BT_ENOTSUP },
        { 478, { 0x20 }, -BT_EINVAL },
        { 478, { 0x401 }, -BT_ENOTSUP },
        { 478, { 0x402 }, -BT_ENOTSUP },
        { 478, { 0x9999 }, -BT_EINVAL },
        { 478, { 0x800, 1 }, 4 },
        { 478, { 0x800, 2 }, 4 },
        { 478, { 0x800, 3 }, 8 },
        { 478, { 0x800, 4 }, 8 },
        { 478, { 0x800, 6 }, 8 },
        { 478, { 0x800, 7 }, -BT_EINVAL },
        { 478, { 0x800, 0 }, -BT_EINVAL },
        { 478, { 0x800, 4, 1 }, 8 },
        { 478, { 0x800, 4, 2 }, -BT_EINVAL },
        { 478, { 0x800, 0, 2 }, 4 },
        { 478, { 0x800, 4, 4 }, 2 },
        { 478, { 0x800, 4, 8 }, -BT_EINVAL },
        { 478, { 0x800, 4, 0, 1 }, -BT_EINVAL },
        { 478, { 0x1000, 1 }, 0 },
        { 478, { 0x1000, 1, 1 }, -BT_EINVAL },
        { 478, { 0x4000, 0 }, 0 },
        { 478, { 0x4000, 1u << 19 }, 0 },
        { 478, { 0x4000, 0xffffffffu }, -BT_EINVAL },
        { 478, { 0x4000, 1u << 3 }, -BT_EINVAL },
        { 478, { 0x2000, 0 }, -BT_EINVAL },
        { 478, { 0x2000, 1 }, 0 },
        { 478, { 0x2000, 2 }, 0 },
        { 478, { 0x200 }, -BT_EPERM },
        { 478, { 0x100, 0, 0, 0 }, 0 },
        { 478, { 0x100, 0x8ff, 0, 1 }, 0 },
        { 478, { 0x100, 0x15ff, 0, 1 }, 0 },
        { 478, { 0x100, 0, 0, 1 }, -BT_EINVAL },
        { 478, { 0x100, 0x8ff, 0, 2 }, 0 },
        { 478, { 0x100, 0x8ff, 0x1234, 2 }, -BT_ENOENT },
        { 478, { 0x100, 0, 0x1234, 3 }, -94 },
        { 478, { 0x100, 0x8ff, 0, 0x10 }, -BT_EINVAL },
        { 478, { 0x100, 0x8ff, 0, 0x41 }, -BT_EINVAL },
        { 478, { 0x100, 0x2008ff, 0, 1 }, 0 },
    };
    for (unsigned i = 0; i < sizeof c / sizeof *c; i++) {
        int64_t got = e->sys(c[i].nr, c[i].a[0], c[i].a[1], c[i].a[2], c[i].a[3], 0, 0);
        if (got != c[i].want) {
            fprintf(stderr, "%s:%d: case %u (%u 0x%llx 0x%llx 0x%llx 0x%llx) is %lld, want %lld\n", __FILE__, __LINE__, i,
                    c[i].nr, (unsigned long long)c[i].a[0], (unsigned long long)c[i].a[1],
                    (unsigned long long)c[i].a[2], (unsigned long long)c[i].a[3], (long long)got, (long long)c[i].want);
            e->failures++;
        }
    }
    BT_EQ(e, e->sys(478, 0x40, self, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(478, 0x40, self, 0x8ff, 0x1234, 0, 0), 0);
    BT_EQ(e, e->sys(478, 0x40, 0x9999, 0x8ff, 0x1234, 0, 0), -BT_ESRCH);
    BT_EQ(e, e->sys(478, 0x80, self, 0x1234, 0, 0, 0), 0);
    BT_EQ(e, e->sys(478, 0x80, self, 0x1234, 1, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(478, 0x80, 0x9999, 0x1234, 0, 0, 0), -BT_ESRCH);
    BT_EQ(e, e->sys(478, 0x400, self, 0x8ff, 0, 0, 0), -BT_EPERM);
    BT_EQ(e, e->sys(478, 0x400, self, 0, 0, 0, 0), -BT_EINVAL);
    BT_EQ(e, e->sys(478, 0x400, 0x9999, 0x8ff, 0, 0, 0), -BT_ESRCH);
    bt_wqa w = { .e = e };
    e->wq_run(bt_wqa_worker, &w);
    static const int64_t want[9] = { 0, -BT_EINVAL, 0, 0, 0, -BT_ENOTSUP, -BT_EINVAL, -BT_EALREADY, 0 };
    for (int i = 0; i < 9; i++)
        if (w.r[i] != want[i]) {
            fprintf(stderr, "%s:%d: worker call %d is %lld, want %lld\n", __FILE__, __LINE__, i, (long long)w.r[i],
                    (long long)want[i]);
            e->failures++;
        }
}

#endif
