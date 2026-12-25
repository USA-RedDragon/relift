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

#endif
