/**
 * @file compat.c
 * @brief Structure marshalling for the guest's layouts (compat.h).
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"

#include <string.h>

_Thread_local bool lx_ts32;
_Thread_local bool lx_rlim32;

static bool narrow(void) { return lx_arch_word == 4; }

/** @brief Whether the guest is x86-64, whose struct stat and packed epoll_event differ from the generic 64-bit forms. */
static bool x64(void) { return strcmp(lx_arch_name, "x86_64") == 0; }

/** @brief Whether the guest is 32-bit PowerPC, whose struct stat64 aligns its 64-bit fields (104 bytes). */
static bool ppc32(void) { return strcmp(lx_arch_name, "ppc") == 0; }

/** @brief Whether the guest is 32-bit Arm EABI, whose struct stat64 aligns st_size to 8 (104 bytes). */
static bool arm32(void) { return strcmp(lx_arch_name, "arm") == 0; }

/** @brief Whether the guest's struct epoll_event is packed (12 bytes): i386 and x86-64 only. */
static bool packed_epoll(void) { return x64() || strcmp(lx_arch_name, "i386") == 0; }

/** @brief struct stat of x86-64 (asm/stat.h), 144 bytes. */
static void pack_stat_x64(uint8_t *o, const l_stat *st)
{
    memset(o, 0, 144);
    uint64_t nlink = st->st_nlink, blksize = (uint64_t)(int64_t)st->st_blksize;
    memcpy(o + 0, &st->st_dev, 8);
    memcpy(o + 8, &st->st_ino, 8);
    memcpy(o + 16, &nlink, 8);
    memcpy(o + 24, &st->st_mode, 4);
    memcpy(o + 28, &st->st_uid, 4);
    memcpy(o + 32, &st->st_gid, 4);
    memcpy(o + 40, &st->st_rdev, 8);
    memcpy(o + 48, &st->st_size, 8);
    memcpy(o + 56, &blksize, 8);
    memcpy(o + 64, &st->st_blocks, 8);
    memcpy(o + 72, &st->st_atime_sec, 8);
    memcpy(o + 80, &st->st_atime_ns, 8);
    memcpy(o + 88, &st->st_mtime_sec, 8);
    memcpy(o + 96, &st->st_mtime_ns, 8);
    memcpy(o + 104, &st->st_ctime_sec, 8);
    memcpy(o + 112, &st->st_ctime_ns, 8);
}

uint32_t lx_timespec_bytes(void) { return narrow() && lx_ts32 ? 8 : 16; }

bool lx_get_timespec(uint64_t addr, l_timespec *ts)
{
    if (narrow() && lx_ts32) {
        uint32_t w[2];
        if (!lx_get_u32s(addr, w, 2))
            return false;
        ts->sec = (int32_t)w[0];
        ts->nsec = (int32_t)w[1];
        return true;
    }
    uint64_t w[2];
    if (!lx_get_u64s(addr, w, 2))
        return false;
    ts->sec = (int64_t)w[0];
    ts->nsec = (int64_t)w[1];
    return true;
}

bool lx_put_timespec(uint64_t addr, int64_t sec, int64_t nsec)
{
    if (narrow() && lx_ts32) {
        uint32_t w[2] = { (uint32_t)sec, (uint32_t)nsec };
        return lx_put_u32s(addr, w, 2);
    }
    uint64_t w[2] = { (uint64_t)sec, (uint64_t)nsec };
    return lx_put_u64s(addr, w, 2);
}

bool lx_put_timeval(uint64_t addr, int64_t sec, int64_t usec) { return lx_put_longs(addr, (int64_t[2]){ sec, usec }, 2); }

bool lx_get_timespec2(uint64_t addr, int64_t t[4])
{
    uint32_t sz = lx_timespec_bytes();
    l_timespec a, b;
    if (!lx_get_timespec(addr, &a) || !lx_get_timespec(addr + sz, &b))
        return false;
    t[0] = a.sec;
    t[1] = a.nsec;
    t[2] = b.sec;
    t[3] = b.nsec;
    return true;
}

bool lx_get_longs(uint64_t addr, int64_t *out, unsigned n)
{
    if (!narrow())
        return lx_get_u64s(addr, (uint64_t *)out, n);
    for (unsigned i = 0; i < n; i++) {
        uint32_t v;
        if (!lx_get_u32(addr + 4ull * i, &v))
            return false;
        out[i] = (int32_t)v;
    }
    return true;
}

bool lx_put_longs(uint64_t addr, const int64_t *v, unsigned n)
{
    if (!narrow())
        return lx_put_u64s(addr, (const uint64_t *)v, n);
    uint32_t w[32];
    if (n > 32)
        return false;
    for (unsigned i = 0; i < n; i++)
        w[i] = (uint32_t)v[i];
    return lx_put_u32s(addr, w, n);
}

bool lx_put_ulongs(uint64_t addr, const uint64_t *v, unsigned n)
{
    if (!narrow())
        return lx_put_u64s(addr, v, n);
    uint32_t w[32];
    if (n > 32)
        return false;
    for (unsigned i = 0; i < n; i++)
        w[i] = v[i] == ~0ull ? ~0u : (uint32_t)v[i];
    return lx_put_u32s(addr, w, n);
}

bool lx_get_msghdr(uint64_t addr, l_msghdr *h)
{
    if (!narrow()) {
        struct {
            uint64_t name;
            uint32_t namelen, pad;
            uint64_t iov, iovlen, control, controllen;
            int32_t flags;
            uint32_t pad2;
        } w;
        if (!lx_get_as(&w, addr, "q2w4q2w"))
            return false;
        *h = (l_msghdr){ w.name, w.namelen, w.iov, w.iovlen, w.control, w.controllen, w.flags };
        return true;
    }
    struct {
        uint32_t name, namelen, iov, iovlen, control, controllen;
        int32_t flags;
    } w;
    if (!lx_get_as(&w, addr, "7w"))
        return false;
    *h = (l_msghdr){ w.name, w.namelen, w.iov, w.iovlen, w.control, w.controllen, w.flags };
    return true;
}

uint64_t lx_msghdr_namelen_addr(uint64_t addr) { return addr + lx_arch_word; }

bool lx_put_msghdr_result(uint64_t addr, uint64_t controllen, int32_t flags)
{
    if (!narrow())
        return lx_put_u64(addr + 40, controllen) && lx_put_u32(addr + 48, (uint32_t)flags);
    return lx_put_u32(addr + 20, (uint32_t)controllen) && lx_put_u32(addr + 24, (uint32_t)flags);
}

uint32_t lx_cmsg_hdr_bytes(void) { return narrow() ? 12 : 16; }

uint64_t lx_cmsg_align(uint64_t n) { return (n + lx_arch_word - 1) & ~(uint64_t)(lx_arch_word - 1); }

bool lx_get_cmsg(uint64_t addr, uint64_t *len, int32_t *level, int32_t *type)
{
    uint32_t lt[2];
    if (!lx_get_ptr(addr, len) || !lx_get_u32s(addr + lx_arch_word, lt, 2))
        return false;
    *level = (int32_t)lt[0];
    *type = (int32_t)lt[1];
    return true;
}

bool lx_put_cmsg(uint64_t addr, uint64_t len, int32_t level, int32_t type)
{
    uint32_t lt[2] = { (uint32_t)level, (uint32_t)type };
    return lx_put_ptr(addr, len) && lx_put_u32s(addr + lx_arch_word, lt, 2);
}

uint32_t lx_sock_timeval_bytes(int name) { return narrow() && (name == 20 || name == 21) ? 8 : 16; }

void lx_get_sock_timeval(const void *val, int name, int64_t tv[2])
{
    if (lx_sock_timeval_bytes(name) == 8) {
        int32_t w[2];
        memcpy(w, val, 8);
        lx_order(w, "2w");
        tv[0] = w[0];
        tv[1] = w[1];
        return;
    }
    memcpy(tv, val, 16);
    lx_order(tv, "2q");
}

uint32_t lx_put_sock_timeval(void *val, int name, const int64_t tv[2])
{
    if (lx_sock_timeval_bytes(name) == 8) {
        int32_t w[2] = { (int32_t)tv[0], (int32_t)tv[1] };
        lx_order(w, "2w");
        memcpy(val, w, 8);
        return 8;
    }
    memcpy(val, tv, 16);
    lx_order(val, "2q");
    return 16;
}

bool lx_get_ptr(uint64_t addr, uint64_t *v)
{
    if (!narrow())
        return lx_get_u64(addr, v);
    uint32_t w;
    if (!lx_get_u32(addr, &w))
        return false;
    *v = w;
    return true;
}

bool lx_put_ptr(uint64_t addr, uint64_t v)
{
    if (!narrow())
        return lx_put_u64(addr, v);
    return lx_put_u32(addr, (uint32_t)v);
}

/** @brief struct stat64 of i386 (asm/stat.h), packed, 96 bytes. */
static void pack_stat64(uint8_t *o, const l_stat *st)
{
    memset(o, 0, 96);
    uint32_t u;
    uint64_t q;
    q = st->st_dev;
    memcpy(o + 0, &q, 8);
    u = (uint32_t)st->st_ino;
    memcpy(o + 12, &u, 4);
    memcpy(o + 16, &st->st_mode, 4);
    memcpy(o + 20, &st->st_nlink, 4);
    memcpy(o + 24, &st->st_uid, 4);
    memcpy(o + 28, &st->st_gid, 4);
    q = st->st_rdev;
    memcpy(o + 32, &q, 8);
    memcpy(o + 44, &st->st_size, 8);
    u = (uint32_t)st->st_blksize;
    memcpy(o + 52, &u, 4);
    memcpy(o + 56, &st->st_blocks, 8);
    int32_t t[6] = { (int32_t)st->st_atime_sec, (int32_t)st->st_atime_ns, (int32_t)st->st_mtime_sec,
                     (int32_t)st->st_mtime_ns,  (int32_t)st->st_ctime_sec, (int32_t)st->st_ctime_ns };
    memcpy(o + 64, t, 24);
    memcpy(o + 88, &st->st_ino, 8);
}

/** @brief The field layout of struct stat of x86-64 (pack_stat_x64), 144 bytes. */
#define STAT_X64 "3q3w4b13q"
/** @brief The field layout of l_stat, the generic 64-bit struct stat, 128 bytes. */
#define STAT_GENERIC "2q4w3q2w7q2w"
/** @brief The field layout of i386's packed struct stat64 (pack_stat64), 96 bytes. */
#define STAT64_I386 "q4b5wq4bqwq6wq"
/** @brief The field layout of 32-bit PowerPC's struct stat64 (pack_stat64_ppc), 104 bytes. */
#define STAT64_PPC "2q4wqh6bqw4bq6w2w"
/** @brief The field layout of 32-bit Arm EABI's struct stat64 (pack_stat64_arm), 104 bytes. */
#define STAT64_ARM "q4bw4wq8bqw4bq6wq"

/** @brief struct stat64 of 32-bit Arm EABI (asm/stat.h), 104 bytes. */
static void pack_stat64_arm(uint8_t *o, const l_stat *st)
{
    memset(o, 0, 104);
    uint32_t u = (uint32_t)st->st_ino;
    uint64_t q;
    memcpy(o + 0, &st->st_dev, 8);
    memcpy(o + 12, &u, 4);
    memcpy(o + 16, &st->st_mode, 4);
    memcpy(o + 20, &st->st_nlink, 4);
    memcpy(o + 24, &st->st_uid, 4);
    memcpy(o + 28, &st->st_gid, 4);
    q = st->st_rdev;
    memcpy(o + 32, &q, 8);
    memcpy(o + 48, &st->st_size, 8);
    u = (uint32_t)st->st_blksize;
    memcpy(o + 56, &u, 4);
    memcpy(o + 64, &st->st_blocks, 8);
    int32_t t[6] = { (int32_t)st->st_atime_sec, (int32_t)st->st_atime_ns, (int32_t)st->st_mtime_sec,
                     (int32_t)st->st_mtime_ns,  (int32_t)st->st_ctime_sec, (int32_t)st->st_ctime_ns };
    memcpy(o + 72, t, 24);
    memcpy(o + 96, &st->st_ino, 8);
}

/** @brief struct stat64 of 32-bit PowerPC (asm/stat.h), 104 bytes. */
static void pack_stat64_ppc(uint8_t *o, const l_stat *st)
{
    memset(o, 0, 104);
    uint32_t u;
    uint64_t q;
    memcpy(o + 0, &st->st_dev, 8);
    memcpy(o + 8, &st->st_ino, 8);
    memcpy(o + 16, &st->st_mode, 4);
    memcpy(o + 20, &st->st_nlink, 4);
    memcpy(o + 24, &st->st_uid, 4);
    memcpy(o + 28, &st->st_gid, 4);
    q = st->st_rdev;
    memcpy(o + 32, &q, 8);
    memcpy(o + 48, &st->st_size, 8);
    u = (uint32_t)st->st_blksize;
    memcpy(o + 56, &u, 4);
    memcpy(o + 64, &st->st_blocks, 8);
    int32_t t[6] = { (int32_t)st->st_atime_sec, (int32_t)st->st_atime_ns, (int32_t)st->st_mtime_sec,
                     (int32_t)st->st_mtime_ns,  (int32_t)st->st_ctime_sec, (int32_t)st->st_ctime_ns };
    memcpy(o + 72, t, 24);
}

bool lx_put_stat(uint64_t addr, const l_stat *st)
{
    if (x64()) {
        uint8_t o[144];
        pack_stat_x64(o, st);
        return lx_put_as(addr, o, STAT_X64);
    }
    if (!narrow())
        return lx_put_as(addr, st, STAT_GENERIC);
    if (ppc32()) {
        uint8_t p[104];
        pack_stat64_ppc(p, st);
        return lx_put_as(addr, p, STAT64_PPC);
    }
    if (arm32()) {
        uint8_t p[104];
        pack_stat64_arm(p, st);
        return lx_put_as(addr, p, STAT64_ARM);
    }
    uint8_t o[96];
    pack_stat64(o, st);
    return lx_put_as(addr, o, STAT64_I386);
}

bool lx_get_iov(uint64_t addr, uint64_t i, uint64_t e[2])
{
    if (!narrow())
        return lx_get_u64s(addr + 16 * i, e, 2);
    uint32_t w[2];
    if (!lx_get_u32s(addr + 8 * i, w, 2))
        return false;
    e[0] = w[0];
    e[1] = w[1];
    return true;
}

bool lx_put_sysinfo(uint64_t addr, uint64_t uptime, uint64_t ram, uint16_t procs)
{
    if (!narrow()) {
        uint8_t b[112] = { 0 };
        uint32_t unit = 1;
        memcpy(b, &uptime, 8);
        memcpy(b + 32, &ram, 8);
        memcpy(b + 40, &ram, 8);
        memcpy(b + 80, &procs, 2);
        memcpy(b + 104, &unit, 4);
        return lx_put_as(addr, b, "10q2h4b2qw4b");
    }
    uint8_t b[64] = { 0 };
    uint32_t up = (uint32_t)uptime, r = ram > 0xffffffffull ? 0xffffffffu : (uint32_t)ram, unit = 1;
    memcpy(b, &up, 4);
    memcpy(b + 16, &r, 4);
    memcpy(b + 20, &r, 4);
    memcpy(b + 40, &procs, 2);
    memcpy(b + 52, &unit, 4);
    return lx_put_as(addr, b, "10w2h3w8b");
}

uint32_t lx_epoll_event_bytes(void) { return packed_epoll() ? 12 : 16; }

bool lx_get_epoll_event(uint64_t addr, uint32_t *events, uint64_t *data)
{
    uint8_t b[16] = { 0 };
    if (!lx_get_as(b, addr, packed_epoll() ? "wq" : "w4bq"))
        return false;
    memcpy(events, b, 4);
    memcpy(data, b + (packed_epoll() ? 4 : 8), 8);
    return true;
}

bool lx_put_epoll_event(uint64_t addr, uint64_t i, uint32_t events, uint64_t data)
{
    uint8_t b[16] = { 0 };
    memcpy(b, &events, 4);
    memcpy(b + (packed_epoll() ? 4 : 8), &data, 8);
    return lx_put_as(addr + i * lx_epoll_event_bytes(), b, packed_epoll() ? "wq" : "w4bq");
}

bool lx_get_sigaction(uint64_t addr, uint64_t k[4])
{
    if (strcmp(lx_arch_name, "riscv32") == 0) {
        uint32_t w[2];
        if (!lx_get_u32s(addr, w, 2) || !lx_get_sigset(addr + 8, &k[3]))
            return false;
        k[0] = w[0];
        k[1] = w[1];
        k[2] = 0;
        return true;
    }
    if (strcmp(lx_arch_name, "riscv64") == 0) {
        k[2] = 0;
        return lx_get_u64s(addr, k, 2) && lx_get_sigset(addr + 16, &k[3]);
    }
    if (!narrow())
        return lx_get_u64s(addr, k, 3) && lx_get_sigset(addr + 24, &k[3]);
    uint32_t w[3];
    uint64_t mask;
    if (!lx_get_u32s(addr, w, 3) || !lx_get_sigset(addr + 12, &mask))
        return false;
    k[0] = w[0];
    k[1] = w[1];
    k[2] = w[2];
    k[3] = mask;
    return true;
}

bool lx_put_sigaction(uint64_t addr, const uint64_t k[4])
{
    if (strcmp(lx_arch_name, "riscv32") == 0) {
        uint32_t w[2] = { (uint32_t)k[0], (uint32_t)k[1] };
        return lx_put_u32s(addr, w, 2) && lx_put_sigset(addr + 8, k[3]);
    }
    if (strcmp(lx_arch_name, "riscv64") == 0)
        return lx_put_u64s(addr, k, 2) && lx_put_sigset(addr + 16, k[3]);
    if (!narrow())
        return lx_put_u64s(addr, k, 3) && lx_put_sigset(addr + 24, k[3]);
    uint32_t w[3] = { (uint32_t)k[0], (uint32_t)k[1], (uint32_t)k[2] };
    return lx_put_u32s(addr, w, 3) && lx_put_sigset(addr + 12, k[3]);
}

bool lx_get_stack_t(uint64_t addr, uint64_t *sp, int32_t *flags, uint64_t *size)
{
    if (!narrow()) {
        uint8_t n[24];
        if (!lx_get_as(n, addr, "qw4bq"))
            return false;
        memcpy(sp, n, 8);
        memcpy(flags, n + 8, 4);
        memcpy(size, n + 16, 8);
        return true;
    }
    uint32_t w[3];
    if (!lx_get_u32s(addr, w, 3))
        return false;
    *sp = w[0];
    *flags = (int32_t)w[1];
    *size = w[2];
    return true;
}

bool lx_put_stack_t(uint64_t addr, uint64_t sp, int32_t flags, uint64_t size)
{
    if (!narrow()) {
        uint8_t o[24] = { 0 };
        memcpy(o, &sp, 8);
        memcpy(o + 8, &flags, 4);
        memcpy(o + 16, &size, 8);
        return lx_put_as(addr, o, "qw4bq");
    }
    uint32_t w[3] = { (uint32_t)sp, (uint32_t)flags, (uint32_t)size };
    return lx_put_u32s(addr, w, 3);
}

uint32_t lx_siginfo_union_offset(void) { return narrow() ? 12 : 16; }

bool lx_get_sigset(uint64_t addr, uint64_t *set)
{
    if (!narrow())
        return lx_get_u64(addr, set);
    uint32_t w[2];
    if (!lx_get_u32s(addr, w, 2))
        return false;
    *set = w[0] | (uint64_t)w[1] << 32;
    return true;
}

bool lx_put_sigset(uint64_t addr, uint64_t set)
{
    if (!narrow())
        return lx_put_u64(addr, set);
    uint32_t w[2] = { (uint32_t)set, (uint32_t)(set >> 32) };
    return lx_put_u32s(addr, w, 2);
}

bool lx_put_siginfo(uint64_t addr, const int32_t head[3], uint32_t pid, uint32_t uid)
{
    uint8_t info[L_SIGINFO_BYTES] = { 0 };
    lx_fill_siginfo(info, head, pid, uid);
    return lx_put(addr, info, sizeof info);
}

void lx_fill_siginfo(uint8_t *info, const int32_t head[3], uint32_t pid, uint32_t uid)
{
    uint32_t h[3] = { lx_g32((uint32_t)head[0]), lx_g32((uint32_t)head[1]), lx_g32((uint32_t)head[2]) };
    uint32_t pu[2] = { lx_g32(pid), lx_g32(uid) };
    memcpy(info, h, 12);
    memcpy(info + lx_siginfo_union_offset(), pu, 8);
}

bool lx_get_bitmap(uint64_t addr, uint64_t *w, size_t bytes)
{
    if (!narrow())
        return lx_get_u64s(addr, w, bytes / 8);
    for (size_t i = 0; i < bytes / 4; i++) {
        uint32_t h;
        if (!lx_get_u32s(addr + 4 * i, &h, 1))
            return false;
        if (i % 2 == 0)
            w[i / 2] = h;
        else
            w[i / 2] |= (uint64_t)h << 32;
    }
    return true;
}

bool lx_put_bitmap(uint64_t addr, const uint64_t *w, size_t bytes)
{
    if (!narrow())
        return lx_put_u64s(addr, w, bytes / 8);
    for (size_t i = 0; i < bytes / 4; i++) {
        uint32_t h = (uint32_t)(w[i / 2] >> (32 * (i % 2)));
        if (!lx_put_u32s(addr + 4 * i, &h, 1))
            return false;
    }
    return true;
}
