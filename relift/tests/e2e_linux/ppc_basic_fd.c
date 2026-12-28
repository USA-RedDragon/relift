#if defined(__powerpc__) && !defined(__powerpc64__)
#define N_OPENAT 286
#define N_MKDIRAT 287
#define N_READ 3
#define N_WRITE 4
#define N_CLOSE 6
#define N_EXIT 1
#define N_FCHDIR 133
#define N_FTRUNCATE 93
#define N_FACCESSAT2 439
#define N_XATTR_FIRST 209
#define O_DIRECTORY 040000

static long call6(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r0 __asm__("r0") = nr;
    register long r3 __asm__("r3") = p0;
    register long r4 __asm__("r4") = p1;
    register long r5 __asm__("r5") = p2;
    register long r6 __asm__("r6") = p3;
    register long r7 __asm__("r7") = p4;
    register long r8 __asm__("r8") = p5;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "cr0", "memory");
    return r3;
}
#elif defined(__x86_64__)
#define N_OPENAT 257
#define N_MKDIRAT 258
#define N_READ 0
#define N_WRITE 1
#define N_CLOSE 3
#define N_EXIT 60
#define N_FCHDIR 81
#define N_FTRUNCATE 77
#define N_FACCESSAT2 439
#define N_XATTR_FIRST 188
#define O_DIRECTORY 0200000

static long call6(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r10 __asm__("r10") = p3;
    register long r8 __asm__("r8") = p4;
    register long r9 __asm__("r9") = p5;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(p0), "S"(p1), "d"(p2), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return nr;
}
#endif

static long call5(long nr, long p0, long p1, long p2, long p3, long p4)
{
    return call6(nr, p0, p1, p2, p3, p4, 0);
}

static long call4(long nr, long p0, long p1, long p2, long p3)
{
    return call5(nr, p0, p1, p2, p3, 0);
}

static long xattr_calls(const char *file, long fd)
{
    static const char key[] = "user.ppc_fixture", value[] = "xyz";
    for (long form = 0; form < 3; ++form) {
        long arg = form < 2 ? (long)file : fd;
        long nr = N_XATTR_FIRST + form;
        if (call5(nr, arg, (long)key, (long)value, 3, 1) || call5(nr, arg, (long)key, (long)value, 3, 1) != -17)
            return 10 + form;
        char b[128];
        if (call4(nr + 3, arg, (long)key, (long)b, 2) != -34 || call4(nr + 3, arg, (long)key, (long)b, sizeof b) != 3 ||
            b[0] != 'x' || b[1] != 'y' || b[2] != 'z')
            return 13 + form;
        long n = call4(nr + 6, arg, (long)b, sizeof b, 0);
        int found = 0;
        for (long i = 0; n <= (long)sizeof b && i + (long)sizeof key <= n; ++i) {
            if (i && b[i - 1])
                continue;
            unsigned j = 0;
            while (j < sizeof key && b[i + j] == key[j])
                ++j;
            if (j == sizeof key)
                found = 1;
        }
        if (!found || call4(nr + 9, arg, (long)key, 0, 0) || call4(nr + 3, arg, (long)key, 0, 0) != -61)
            return 16 + form;
    }
    return 0;
}

static long xattrat_calls(const char *file, long fd)
{
    static const char key[] = "user.ppc_at", value[] = "abc", empty[] = "";
    struct { unsigned long long value; unsigned size, flags; } args = { (unsigned long)value, 3, 1 };
    if (call6(463, -100, (long)file, 0, (long)key, (long)&args, 8) != -22)
        return 19;
    if (call6(463, -100, (long)file, 0, (long)key, (long)&args, sizeof args))
        return 20;
    char b[128];
    args.value = (unsigned long)b;
    args.size = sizeof b;
    args.flags = 0;
    if (call6(464, fd, (long)empty, 0x1000, (long)key, (long)&args, sizeof args) != 3 || b[0] != 'a' || b[1] != 'b' || b[2] != 'c')
        return 21;
    if (call5(465, fd, (long)empty, 0x1000, 0, 0) < (long)sizeof key ||
        call4(466, fd, (long)empty, 0x1000, (long)key) || call6(464, -100, (long)file, 0, (long)key, (long)&args, sizeof args) != -61)
        return 22;
    return 0;
}

static long memory_lock_calls(void)
{
#if defined(__powerpc__)
    enum { mmap_nr = 192, munmap_nr = 91, advise_nr = 205, lock_nr = 150, unlock_nr = 151, lock2_nr = 378 };
#else
    enum { mmap_nr = 9, munmap_nr = 11, advise_nr = 28, lock_nr = 149, unlock_nr = 150, lock2_nr = 325 };
#endif
    long addr = call6(mmap_nr, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 37;
    if (call4(lock_nr, addr, 4096, 0, 0))
        return 38;
    volatile char *byte = (volatile char *)addr;
    *byte = 'w';
    if (call4(advise_nr, addr, 4096, 4, 0) != -22 || *byte != 'w' || call4(unlock_nr, addr, 4096, 0, 0))
        return 39;
    if (call4(lock2_nr, addr, 4096, 2, 0) != -22 || call4(lock2_nr, addr, 4096, 1, 0) ||
        call4(advise_nr, addr, 4096, 4, 0) != -22 || call4(unlock_nr, addr, 4096, 0, 0))
        return 40;
    if (call4(advise_nr, addr, 4096, 4, 0) || *byte || call4(munmap_nr, addr, 4096, 0, 0))
        return 41;
    return 0;
}

static long file_advice_calls(long fd)
{
#if defined(__powerpc__)
    if (call6(233, fd, 0, 1, 8192, 4096, 2) || call6(233, fd, 0, 1, 8192, 4096, 99) != -22)
        return 46;
    if (call6(254, fd, 2, 1, 8192, 0, 4096) || call6(254, fd, 2, 1, 8192, -1, -1) != -22)
        return 47;
    if (call5(191, fd, 0, 1, 8192, 4096) || call5(191, -1, 0, 1, 8192, 4096) != -9)
        return 48;
#else
    const long offset = (long)((1ULL << 32) + 8192);
    if (call4(221, fd, offset, 4096, 2) || call4(221, fd, offset, 4096, 99) != -22)
        return 46;
    if (call4(221, fd, offset, 4096, 2) || call4(221, fd, offset, -1, 2) != -22)
        return 47;
    if (call4(187, fd, offset, 4096, 0) || call4(187, -1, offset, 4096, 0) != -9)
        return 48;
#endif
    return 0;
}

static long sync_range_calls(long fd)
{
#if defined(__powerpc__)
    if (call6(308, fd, 7, 1, 8192, 0, 4096) || call6(308, fd, 128, 1, 8192, 0, 4096) != -22)
        return 62;
    if (call6(308, fd, 7, -1, 8192, 0, 4096) != -22 || call6(308, fd, 7, 1, 8192, -1, 4096) != -22 ||
        call6(308, -1, 7, 1, 8192, 0, 4096) != -9)
        return 63;
#else
    const long offset = (long)((1ULL << 32) + 8192);
    if (call4(277, fd, offset, 4096, 7) || call4(277, fd, offset, 4096, 128) != -22)
        return 62;
    if (call4(277, fd, offset - (long)(2ULL << 32), 4096, 7) != -22 ||
        call4(277, fd, offset, 4096 - (long)(1ULL << 32), 7) != -22 || call4(277, -1, offset, 4096, 7) != -9)
        return 63;
#endif
    return 0;
}

static long syncfs_calls(long fd)
{
#if defined(__powerpc__)
    const long syncfs_nr = 348;
#else
    const long syncfs_nr = 306;
#endif
    return call4(syncfs_nr, fd, 0, 0, 0) || call4(syncfs_nr, -1, 0, 0, 0) != -9 ? 64 : 0;
}

static long file_allocation_calls(void)
{
    static const char file[] = "allocated";
    const unsigned long long offset = (1ULL << 32) + 8192;
#if defined(__powerpc__)
    long fd = call4(N_OPENAT, -100, (long)file, 0102 | 0200000, 0600);
    unsigned long long end = 0;
    if (fd < 0)
        return 42;
    if (call6(309, fd, 0, 1, 8192, 0, 4096) || call5(140, fd, 0, 0, (long)&end, 2) || end != offset + 4096)
        return 43;
    if (call6(309, fd, 0, -1, -1, 0, 4096) != -22)
        return 44;
#else
    long fd = call4(N_OPENAT, -100, (long)file, 0102, 0600);
    if (fd < 0)
        return 42;
    if (call4(285, fd, 0, (long)offset, 4096) || (unsigned long long)call4(8, fd, 0, 2, 0) != offset + 4096)
        return 43;
    if (call4(285, fd, 0, -1, 4096) != -22)
        return 44;
#endif
    long rc = file_advice_calls(fd);
    if (rc)
        return rc;
    long range = sync_range_calls(fd), fs = syncfs_calls(fd);
    if (range && fs)
        return 65;
    return range ? range : fs ? fs : call4(N_CLOSE, fd, 0, 0, 0) ? 45 : 0;
}

struct vec { void *base; unsigned long len; };

static long vcall(long nr, long fd, struct vec *vec, unsigned long long off)
{
#if defined(__powerpc__)
    return call6(nr, fd, (long)vec, 2, (long)off, (long)(off >> 32), 0);
#else
    return call6(nr, fd, (long)vec, 2, (long)off, 0, 0);
#endif
}

static long vector_file_calls(void)
{
#if defined(__powerpc__)
    enum { readv_at = 320, writev_at = 321, readv2_at = 380, writev2_at = 381, seek = 19, large = 0200000 };
#else
    enum { readv_at = 295, writev_at = 296, readv2_at = 327, writev2_at = 328, seek = 8, large = 0 };
#endif
    static const char filename[] = "vectors";
    const unsigned long long off = (1ULL << 32) + 8192;
    char x = 'a', y = 'z';
    struct vec vecs[2] = { { &x, 1 }, { &y, 1 } };
    long fd = call4(N_OPENAT, -100, (long)filename, 0102 | large, 0600);
    if (fd < 0)
        return 49;
    if (vcall(writev_at, fd, vecs, off) != 2 || call4(seek, fd, 0, 1, 0))
        return 50;
    x = y = 0;
    if (vcall(readv_at, fd, vecs, off) != 2 || x != 'a' || y != 'z' || call4(seek, fd, 0, 1, 0))
        return 51;
#if defined(__powerpc__)
    unsigned long long end = 0;
    if (call5(140, fd, 0, 0, (long)&end, 2) || end != off + 2)
        return 54;
#else
    if ((unsigned long long)call4(seek, fd, 0, 2, 0) != off + 2)
        return 54;
#endif
    if (call4(seek, fd, 0, 0, 0))
        return 54;
    if (vcall(writev2_at, fd, vecs, ~0ULL) != 2 || call4(seek, fd, 0, 1, 0) != 2 || call4(seek, fd, 0, 0, 0))
        return 52;
    x = y = 0;
    if (vcall(readv2_at, fd, vecs, ~0ULL) != 2 || x != 'a' || y != 'z' || call4(seek, fd, 0, 1, 0) != 2 ||
        call4(N_CLOSE, fd, 0, 0, 0))
        return 53;
    return 0;
}

static long pipe_transfer_calls(void)
{
#if defined(__powerpc__)
    enum { pipe2 = 317, splice = 283, tee = 284, vmsplice = 285 };
#else
    enum { pipe2 = 293, splice = 275, tee = 276, vmsplice = 278 };
#endif
    static const char filename[] = "splice-source", text[] = "xyz";
    long fd = call4(N_OPENAT, -100, (long)filename, 0102, 0600);
    int a[2], b[2];
    if (fd < 0 || call4(N_WRITE, fd, (long)text, 3, 0) != 3 || call4(pipe2, (long)a, 04000, 0, 0) || call4(pipe2, (long)b, 04000, 0, 0))
        return 55;
    long long off = 1;
    if (call6(splice, fd, (long)&off, a[1], 0, 2, 2) != 2 || off != 3)
        return 56;
    if (call4(tee, a[0], b[1], 2, 2) != 2)
        return 57;
    char x[2], y[2];
    if (call4(N_READ, a[0], (long)x, 2, 0) != 2 || call4(N_READ, b[0], (long)y, 2, 0) != 2 ||
        x[0] != 'y' || x[1] != 'z' || y[0] != 'y' || y[1] != 'z')
        return 58;
    if (call4(tee, a[0], b[1], 2, 2) != -11)
        return 59;
    struct vec vec = { x, 2 };
    if (call4(vmsplice, b[1], (long)&vec, 1, 2) != 2 || call4(N_READ, b[0], (long)y, 2, 0) != 2 || y[0] != 'y' || y[1] != 'z')
        return 60;
    if (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_CLOSE, a[0], 0, 0, 0) || call4(N_CLOSE, a[1], 0, 0, 0) ||
        call4(N_CLOSE, b[0], 0, 0, 0) || call4(N_CLOSE, b[1], 0, 0, 0))
        return 61;
    return 0;
}

static long path_mutation_calls(void)
{
#if defined(__powerpc__)
    enum { creat = 8, link = 9, linkat = 294, symlink = 83, symlinkat = 295, renameat2 = 357, truncate = 92, readlinkat = 296 };
#else
    enum { creat = 85, link = 86, linkat = 265, symlink = 88, symlinkat = 266, renameat2 = 316, truncate = 76, readlinkat = 267 };
#endif
    static const char dot[] = ".", orig[] = "original", hard[] = "hard", cross[] = "cross", moved[] = "moved";
    static const char sym[] = "sym", sym_at[] = "sym_at", bytes[] = "xyz";
    long fd = call4(creat, (long)orig, 0600, 0, 0);
    if (fd < 0 || call4(N_WRITE, fd, (long)bytes, 3, 0) != 3 || call4(N_CLOSE, fd, 0, 0, 0))
        return 66;
    long dir = call4(N_OPENAT, -100, (long)dot, O_DIRECTORY, 0);
    if (dir < 0 || call4(link, (long)orig, (long)hard, 0, 0) || call4(link, (long)orig, (long)hard, 0, 0) != -17)
        return 67;
    if (call5(linkat, dir, (long)orig, -100, (long)cross, 0) || call5(linkat, -2, (long)orig, dir, (long)moved, 0) != -9)
        return 68;
    if (call5(renameat2, dir, (long)cross, -100, (long)hard, 1) != -17 ||
        call5(renameat2, -100, (long)cross, dir, (long)moved, 1))
        return 69;
    if (call4(symlink, (long)orig, (long)sym, 0, 0) || call4(symlinkat, (long)moved, dir, (long)sym_at, 0))
        return 70;
    char b[16];
    if (call4(readlinkat, dir, (long)sym, (long)b, sizeof b) != sizeof orig - 1 || b[0] != 'o' ||
        call4(readlinkat, -100, (long)sym_at, (long)b, sizeof b) != sizeof moved - 1 || b[0] != 'm')
        return 71;
    if (call4(truncate, (long)moved, -1, 0, 0) != -22 || call4(truncate, (long)moved, 2, 0, 0))
        return 72;
    fd = call4(N_OPENAT, dir, (long)hard, 0, 0);
    if (fd < 0 || call4(N_READ, fd, (long)b, sizeof b, 0) != 2 || b[0] != 'x' || b[1] != 'y' ||
        call4(N_CLOSE, fd, 0, 0, 0))
        return 73;
#if defined(__powerpc__)
    if (call4(193, (long)orig, 0x123, 1, 8192) || call4(193, (long)orig, 0, -1, 8192) != -22)
        return 74;
    fd = call4(N_OPENAT, dir, (long)orig, 0200000, 0);
    unsigned long long end = 0;
    if (fd < 0 || call5(140, fd, 0, 0, (long)&end, 2) || end != (1ULL << 32) + 8192)
        return 75;
#else
    const long end = (long)((1ULL << 32) + 8192);
    if (call4(truncate, (long)orig, end, 0, 0) || call4(truncate, (long)orig, -1, 0, 0) != -22)
        return 74;
    fd = call4(N_OPENAT, dir, (long)orig, 0, 0);
    if (fd < 0 || call4(8, fd, 0, 2, 0) != end)
        return 75;
#endif
    return call4(N_CLOSE, fd, 0, 0, 0) || call4(N_CLOSE, dir, 0, 0, 0) ? 76 : 0;
}

static long mode_owner_calls(void)
{
#if defined(__powerpc__)
    enum { mknod = 14, mknodat = 288, chown = 181, lchown = 16, fchown = 95, fchownat = 289, symlink = 83, statx_nr = 383 };
#else
    enum { mknod = 133, mknodat = 259, chown = 92, lchown = 94, fchown = 93, fchownat = 260, symlink = 88, statx_nr = 332 };
#endif
    static const char dot[] = ".", a[] = "fifo_a", b[] = "fifo_b", link[] = "dangling", none[] = "no-source";
    long dir = call4(N_OPENAT, -100, (long)dot, O_DIRECTORY, 0);
    if (dir < 0 || call4(mknod, (long)a, 010600, 0, 0) || call4(mknod, (long)a, 010600, 0, 0) != -17)
        return 77;
    if (call4(mknodat, dir, (long)b, 010600, 0) || call4(mknodat, -2, (long)none, 010600, 0) != -9)
        return 78;
    unsigned char info[256];
    if (call5(statx_nr, dir, (long)b, 0, 1, (long)info))
        return 79;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    if ((info[28] & 0xf0) != 0x10)
        return 79;
#else
    if ((info[29] & 0xf0) != 0x10)
        return 79;
#endif
    if (call4(chown, (long)a, -1, -1, 0) || call4(chown, (long)none, -1, -1, 0) != -2)
        return 80;
    if (call4(symlink, (long)none, (long)link, 0, 0) || call4(lchown, (long)link, -1, -1, 0) ||
        call4(chown, (long)link, -1, -1, 0) != -2)
        return 81;
    if (call4(fchown, dir, -1, -1, 0) || call4(fchown, -1, -1, -1, 0) != -9)
        return 82;
    if (call5(fchownat, dir, (long)link, -1, -1, 0x100) ||
        call5(fchownat, dir, (long)link, -1, -1, 0) != -2 ||
        call5(fchownat, -100, (long)a, -1, -1, 0))
        return 83;
    return call4(N_CLOSE, dir, 0, 0, 0) ? 84 : 0;
}

static long event_calls(void)
{
#if defined(__powerpc__)
    enum { epoll_create = 236, epoll_ctl = 237, eventfd = 307, fcntl = 55, inotify_init = 275, add_watch = 276, rm_watch = 277 };
    struct ep_event { unsigned events; unsigned long long data; };
    _Static_assert(sizeof(struct ep_event) == 16, "PowerPC epoll_event ABI");
#else
    enum { epoll_create = 213, epoll_ctl = 233, eventfd = 284, fcntl = 72, inotify_init = 253, add_watch = 254, rm_watch = 255 };
    struct __attribute__((packed)) ep_event { unsigned events; unsigned long long data; };
    _Static_assert(sizeof(struct ep_event) == 12, "x86 epoll_event ABI");
#endif
    if (call4(epoll_create, 0, 0, 0, 0) != -22)
        return 85;
    long ep = call4(epoll_create, 4, 0, 0, 0), ev = call4(eventfd, 5, 0x80000000, 0, 0);
    if (ep < 0 || ev < 0 || call4(fcntl, ep, 1, 0, 0) || call4(fcntl, ev, 1, 0, 0))
        return 86;
    const unsigned long long data = 0x123456789abcdef0ULL;
    struct ep_event interest = { 1, data }, got;
    if (call4(epoll_ctl, ep, 1, ev, (long)&interest))
        return 87;
    long long bad[2] = { 0, 1000000000 }, quick[2] = { 0, 0 };
    if (call6(441, ep, (long)&got, 1, (long)bad, 0, 0) != -22 ||
        call6(441, ep, (long)&got, 1, (long)quick, 0, 0) != 1 || got.events != 1 || got.data != data)
        return 88;
    unsigned long long count;
    if (call4(N_READ, ev, (long)&count, sizeof count, 0) != sizeof count || count != 5 ||
        call6(441, ep, (long)&got, 1, (long)quick, 0, 0) || call4(N_CLOSE, ev, 0, 0, 0) || call4(N_CLOSE, ep, 0, 0, 0))
        return 89;
    long infd = call4(inotify_init, 0x80000000, 0, 0, 0);
    if (infd < 0 || call4(fcntl, infd, 1, 0, 0) || call4(fcntl, infd, 4, 04000, 0))
        return 90;
    static const char dot[] = ".", name[] = "notify-file";
    long watch = call4(add_watch, infd, (long)dot, 0x100, 0);
    long file = call4(N_OPENAT, -100, (long)name, 0101, 0600);
    if (watch < 0 || file < 0 || call4(N_CLOSE, file, 0, 0, 0))
        return 91;
    struct { unsigned watch, mask, cookie, len; char name[96]; } event;
    if (call4(N_READ, infd, (long)&event, sizeof event, 0) < (long)(16 + sizeof name) ||
        event.watch != (unsigned)watch || event.mask != 0x100 || event.len < sizeof name)
        return 92;
    for (unsigned i = 0; i < sizeof name; ++i)
        if (event.name[i] != name[i])
            return 93;
    if (call4(rm_watch, infd, watch, 0, 0) || call4(N_READ, infd, (long)&event, sizeof event, 0) != 16 ||
        event.watch != (unsigned)watch || event.mask != 0x8000 || event.len ||
        call4(rm_watch, infd, watch, 0, 0) != -22 || call4(N_CLOSE, infd, 0, 0, 0))
        return 94;
    return 0;
}

static long legacy_select_calls(void)
{
#if defined(__powerpc__)
    enum { select_nr = 142, pipe_nr = 317 };
#else
    enum { select_nr = 23, pipe_nr = 293 };
#endif
    int ends[2];
    if (call4(pipe_nr, (long)ends, 0, 0, 0) || (unsigned)ends[0] >= sizeof(long) * 8)
        return 95;
    char byte = 'x';
    if (call4(N_WRITE, ends[1], (long)&byte, 1, 0) != 1)
        return 96;
    unsigned long fdset = 1UL << ends[0], want = fdset;
    long tv[2] = { 0, 0 };
    if (call5(select_nr, ends[0] + 1, (long)&fdset, 0, 0, (long)tv) != 1 || fdset != want)
        return 97;
#if defined(__powerpc__)
    unsigned long args[5] = { (unsigned long)ends[0] + 1, (unsigned long)&fdset, 0, 0, (unsigned long)tv };
    if (call4(82, (long)args, 0, 0, 0) != 1 || fdset != want || call4(82, 0, 0, 0, 0) != -14)
        return 98;
#endif
    if (call4(N_READ, ends[0], (long)&byte, 1, 0) != 1 ||
        call5(select_nr, ends[0] + 1, (long)&fdset, 0, 0, (long)tv) || fdset ||
        call4(N_CLOSE, ends[0], 0, 0, 0) || call4(N_CLOSE, ends[1], 0, 0, 0))
        return 99;
    return 0;
}

static long aio_calls(void)
{
#if defined(__powerpc__)
    enum { setup = 227, destroy = 228, getevents = 229, submit = 230, cancel = 231, pgetevents = 388, ioprio_set = 273, ioprio_get = 274 };
#else
    enum { setup = 206, destroy = 207, getevents = 208, submit = 209, cancel = 210, pgetevents = 333, ioprio_set = 251, ioprio_get = 252 };
#endif
    unsigned long ctx = 0;
    if (call4(setup, 0, (long)&ctx, 0, 0) != -22 || ctx || call4(setup, 8, (long)&ctx, 0, 0) || !ctx)
        return 100;
    static const char file[] = "aio-source", data[] = "aio";
    long fd = call4(N_OPENAT, -100, (long)file, 0102, 0600);
    if (fd < 0)
        return 101;
    struct {
        unsigned long long token;
        unsigned keys[2];
        unsigned short opcode, priority;
        unsigned fd;
        unsigned long long ptr, len, off, reserved;
        unsigned flags, resfd;
    } req = { .token = 0x123456789abcdeffULL, .opcode = 1, .fd = (unsigned)fd, .ptr = (unsigned long)data, .len = 3, .off = 1 };
    _Static_assert(sizeof req == 64, "Linux iocb ABI");
    void *list[] = { &req };
    if (call4(submit, ctx, 1, (long)list, 0) != 1)
        return 102;
    unsigned long long ev[4];
    if (call5(getevents, ctx, 1, 1, (long)ev, 0) != 1 || ev[0] != req.token || ev[1] != (unsigned long)&req || ev[2] != 3 || ev[3])
        return 103;
    char got[4];
    if (call4(N_READ, fd, (long)got, sizeof got, 0) != 4 || got[0] || got[1] != 'a' || got[2] != 'i' || got[3] != 'o')
        return 104;
    long quick[2] = { 0, 0 };
    if (call6(pgetevents, ctx, 1, 1, (long)ev, (long)quick, 0))
        return 105;
#if defined(__powerpc__)
    long long quick64[2] = { 0, 0 };
    if (call6(416, ctx, 1, 1, (long)ev, (long)quick64, 0))
        return 106;
#endif
    if (call4(cancel, ctx, (long)&req, (long)ev, 0) != -22 || call4(destroy, ctx, 0, 0, 0) ||
        call4(destroy, ctx, 0, 0, 0) != -22 || call4(N_CLOSE, fd, 0, 0, 0))
        return 107;
    long priority = call4(ioprio_get, 1, 0, 0, 0);
    if (priority < 0 || call4(ioprio_set, 1, 0, priority, 0) || call4(ioprio_get, 1, 0, 0, 0) != priority ||
        call4(ioprio_get, 0, 0, 0, 0) != -22 || call4(ioprio_set, 0, 0, 0, 0) != -22)
        return 108;
    return 0;
}

static long vm_calls(void)
{
#if defined(__powerpc__)
    enum { sync = 36, mmap = 192, munmap = 91, msync = 144, mincore = 206, lockall = 152, unlockall = 153,
           remap_pages = 239, membarrier = 365, protect = 125, future = 0x4000, onfault = 0x8000 };
#else
    enum { sync = 162, mmap = 9, munmap = 11, msync = 26, mincore = 27, lockall = 151, unlockall = 152,
           remap_pages = 216, membarrier = 324, protect = 10, future = 2, onfault = 4 };
#endif
    if (call4(sync, -1, -1, -1, -1))
        return 130;
    if (call4(lockall, onfault, 0, 0, 0) != -22 || call4(lockall, future, 0, 0, 0))
        return 131;
    long addr = call6(mmap, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 132;
    volatile char *p = (volatile char *)addr;
    *p = 'a';
    if (call4(msync, addr, 4096, 6, 0) != -16 || call4(unlockall, -1, 0, 0, 0) ||
        call4(msync, addr, 4096, 6, 0) || call4(msync, addr + 1, 1, 4, 0) != -22)
        return 133;
    unsigned char residency[2] = { 0, 0xa7 };
    if (call4(mincore, addr, 1, (long)residency, 0) || !(residency[0] & 1) || residency[1] != 0xa7 ||
        call4(mincore, addr + 1, 1, (long)residency, 0) != -22 || call4(munmap, addr, 4096, 0, 0))
        return 134;
    if (call4(mincore, addr, 1, (long)residency, 0) != -12)
        return 135;
    static const char file[] = "vm-sync-file";
    static const char first[4096] = "a", second[4096] = "b";
    long fd = call4(N_OPENAT, -100, (long)file, 0102, 0600);
    if (fd < 0 || call4(N_WRITE, fd, (long)first, sizeof first, 0) != sizeof first ||
        call4(N_WRITE, fd, (long)second, sizeof second, 0) != sizeof second)
        return 136;
    addr = call6(mmap, 0, 4096, 3, 1, fd, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 137;
    p = (volatile char *)addr;
    if (*p != 'a' || call5(remap_pages, addr, 4096, 1, 1, 0) != -22 || *p != 'a' ||
        call5(remap_pages, addr, 4096, 0, 1, 0) || *p != 'b')
        return 138;
    *p = 'x';
    if (call4(msync, addr, 4096, 4, 0) || call4(munmap, addr, 4096, 0, 0))
        return 139;
    addr = call6(mmap, 0, 8192, 1, 1, fd, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 140;
    p = (volatile char *)addr;
    if (p[0] != 'a' || p[4096] != 'x' || call4(munmap, addr, 8192, 0, 0) || call4(N_CLOSE, fd, 0, 0, 0))
        return 141;
    if ((call4(membarrier, 0, 0, 0, 0) & 24) != 24 || call4(membarrier, 0, 1, 0, 0) != -22 ||
        call4(membarrier, 8, 0, 0, 0) != -1 || call4(membarrier, 16, 0, 0, 0) || call4(membarrier, 8, 0, 0, 0))
        return 142;
    addr = call6(mmap, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 143;
#if defined(__powerpc__)
    if (call4(462, addr, 4096, 0, 0) != -38 || call4(protect, addr, 4096, 1, 0) || call4(munmap, addr, 4096, 0, 0))
        return 144;
#else
    if (call4(462, addr, 4096, 1, 0) != -22 || call4(462, addr, 4096, 0, 0) ||
        call4(protect, addr, 4096, 1, 0) != -1 || call4(munmap, addr, 4096, 0, 0) != -1)
        return 144;
#endif
    return 0;
}

static long stat_calls(void)
{
#if defined(__powerpc__)
    enum { stat_nr = 106, lstat_nr = 107, fstat_nr = 108, statx_nr = 383, large = 0200000 };
    struct stat_record {
        unsigned dev, ino, mode;
        unsigned short links, pad;
        unsigned uid, gid, rdev;
        int size;
        unsigned blksize, blocks, atime, ansec, mtime, mnsec, ctime, cnsec, spare[2];
    };
    _Static_assert(sizeof(struct stat_record) == 72, "PowerPC Linux stat ABI");
    _Static_assert(__builtin_offsetof(struct stat_record, uid) == 16, "PowerPC uid ABI");
    _Static_assert(__builtin_offsetof(struct stat_record, size) == 28, "PowerPC size ABI");
#else
    enum { stat_nr = 4, lstat_nr = 6, fstat_nr = 5, statx_nr = 332, large = 0 };
    struct stat_record {
        unsigned long dev, ino, links;
        unsigned mode, uid, gid, pad;
        unsigned long rdev;
        long size, blksize, blocks, atime, ansec, mtime, mnsec, ctime, cnsec, spare[3];
    };
    _Static_assert(sizeof(struct stat_record) == 144, "x86-64 Linux stat ABI");
#endif
    static const char file[] = "compat-stat-file", link[] = "compat-stat-link", missing[] = "compat-stat-missing";
    static const char inches[] = "123";
    long fd = call4(N_OPENAT, -100, (long)file, 0102 | large, 0600);
    if (fd < 0 || call4(N_WRITE, fd, (long)inches, 3, 0) != 3)
        return 145;
#if defined(__powerpc__)
    const long symlink_nr = 83;
#else
    const long symlink_nr = 88;
#endif
    if (call4(symlink_nr, (long)file, (long)link, 0, 0))
        return 145;
    struct { unsigned mask, blksize; unsigned long long attributes; unsigned links, uid, gid; unsigned short mode, pad;
             unsigned long long ino, size; unsigned char rest[208]; } sx;
    _Static_assert(sizeof sx == 256, "statx ABI");
    struct { struct stat_record st; unsigned guard; } a, b, l;
    a.guard = b.guard = l.guard = 0xa17ff8ef;
    if (call5(statx_nr, -100, (long)file, 0, 0x7ff, (long)&sx))
        return 146;
    long expected = sizeof(long) == 4 && sx.ino > 0xffffffffULL ? -75 : 0;
    if (call4(stat_nr, (long)link, (long)&a.st, 0, 0) != expected)
        return 147;
    if (call4(fstat_nr, fd, (long)&b.st, 0, 0) != expected || a.guard != 0xa17ff8ef || b.guard != 0xa17ff8ef)
        return 148;
    if (!expected && (a.st.ino != sx.ino || b.st.ino != sx.ino || a.st.mode != sx.mode || b.st.mode != sx.mode ||
        a.st.size != 3 || b.st.size != 3 || a.st.links != sx.links || a.st.uid != sx.uid || a.st.gid != sx.gid ||
        a.st.blksize != sx.blksize || a.st.pad || a.st.spare[0] || a.st.spare[1] || (unsigned long)a.st.mnsec >= 1000000000UL))
        return 149;
    if (call5(statx_nr, -100, (long)link, 0x100, 0x7ff, (long)&sx))
        return 150;
    expected = sizeof(long) == 4 && sx.ino > 0xffffffffULL ? -75 : 0;
    if (call4(lstat_nr, (long)link, (long)&l.st, 0, 0) != expected || l.guard != 0xa17ff8ef ||
        (!expected && (l.st.ino != sx.ino || (l.st.mode & 0170000) != 0120000 || l.st.size != sizeof file - 1)))
        return 151;
    if (call4(stat_nr, (long)missing, (long)&a.st, 0, 0) != -2 || call4(fstat_nr, -1, (long)&b.st, 0, 0) != -9)
        return 152;
#if defined(__powerpc__)
    if (call4(193, (long)file, 0, 1, 8192) || call4(fstat_nr, fd, (long)&b.st, 0, 0) != -75 || b.guard != 0xa17ff8ef)
        return 153;
#else
    const long end = (1ULL << 32) + 8192;
    if (call4(76, (long)file, end, 0, 0) || call4(fstat_nr, fd, (long)&b.st, 0, 0) || b.st.size != end || b.guard != 0xa17ff8ef)
        return 153;
#endif
    return call4(N_CLOSE, fd, 0, 0, 0) ? 154 : 0;
}

static long file_attr_calls(void)
{
    static const char file[] = "file-attr-fixture", data[4096] = "cache";
    long fd = call4(N_OPENAT, -100, (long)file, 0102, 0600);
    if (fd < 0 || call4(N_WRITE, fd, (long)data, sizeof data, 0) != sizeof data)
        return 155;
    const unsigned long long range[2] = { 1ULL << 32, 4096 };
    struct { unsigned long long info[5], guard; } stats = { { 8, 7, 6, 5, 4 }, 0x0123456789abcdefULL };
    if (call4(451, fd, (long)range, (long)&stats, 0) || stats.guard != 0x0123456789abcdefULL)
        return 156;
    for (unsigned i = 0; i < 5; ++i)
        if (stats.info[i])
            return 157;
    if (call4(451, fd, (long)range, (long)&stats, 1) != -22 || call4(451, fd, 1, (long)&stats, 0) != -14)
        return 158;
    struct attr { unsigned long long flags; unsigned hint, nextents, project, cow_hint; };
    struct { struct attr a; unsigned long long tail, guard; } attrs;
    _Static_assert(sizeof(struct attr) == 24, "file_attr ABI");
    attrs.tail = attrs.guard = 0x13579bdf2468ace0ULL;
    if (call5(468, -100, (long)file, (long)&attrs, 32, 0) || attrs.tail || attrs.guard != 0x13579bdf2468ace0ULL)
        return 159;
    attrs.a.flags |= 0x80;
    if (call5(469, fd, 0, (long)&attrs.a, 24, 0x1000) ||
        call5(468, fd, 0, (long)&attrs.a, 24, 0x1000) || !(attrs.a.flags & 0x80))
        return 160;
    attrs.tail = 1;
    if (call5(469, fd, 0, (long)&attrs.a, 32, 0x1000) != -7 ||
        call5(468, fd, 0, (long)&attrs.a, 16, 0x1000) != -22 || call4(N_CLOSE, fd, 0, 0, 0))
        return 161;
    return 0;
}

static long file_handle_calls(void)
{
#if defined(__powerpc__)
    enum { name_nr = 345, open_nr = 346 };
#elif defined(__riscv)
    enum { name_nr = 264, open_nr = 265 };
#else
    enum { name_nr = 303, open_nr = 304 };
#endif
    struct { unsigned bytes, type; unsigned char payload[128]; unsigned guard; } h;
    h.bytes = 0;
    h.type = 0xc42ee961;
    h.guard = 0xfb58a71d;
    int mount = -1;
    static const char path[] = "handle-fixture", cwd[] = ".";
    long r = call6(name_nr, -100, (long)path, (long)&h, (long)&mount, 4, 0);
    if (r != -22)
        return 162;
    r = call6(name_nr, -100, (long)path, (long)&h, (long)&mount, 0, 0);
    if (r != -2)
        return 163;
    long fd = call4(N_OPENAT, -100, (long)path, 0102, 0600);
    long mfd = call4(N_OPENAT, -100, (long)cwd, 0, 0);
    if (fd < 0 || mfd < 0)
        return 164;
    r = call6(name_nr, -100, (long)path, (long)&h, (long)&mount, 0, 0);
#if defined(__x86_64__)
    if (r == -95)
        return call4(N_CLOSE, fd, 0, 0, 0) || call4(N_CLOSE, mfd, 0, 0, 0) ? 165 : 0;
#endif
    if (r != -75 || h.bytes == 0 || h.bytes > sizeof h.payload || h.guard != 0xfb58a71d)
        return 165;
    if (call6(name_nr, -100, (long)path, (long)&h, (long)&mount, 0, 0) || mount < 0 || h.guard != 0xfb58a71d)
        return 166;
    r = call4(open_nr, mfd, (long)&h, 0, 0);
    if (r >= 0) {
        if (call4(N_CLOSE, r, 0, 0, 0))
            return 167;
    } else if (r != -1) {
        return 167;
    }
    return call4(N_CLOSE, fd, 0, 0, 0) || call4(N_CLOSE, mfd, 0, 0, 0) ? 168 : 0;
}

static long run(void)
{
    static const char dir[] = "basic-ppc-dir";
    static const char filename[] = "file";
    static const char content[] = "read";
    if (call4(N_MKDIRAT, -100, (long)dir, 0700, 0))
        return 1;
    long fd = call4(N_OPENAT, -100, (long)dir, O_DIRECTORY, 0);
    if (fd < 0)
        return 2;
    long dfd = fd;
#if !defined(OMIT_FCHDIR)
    if (call4(N_FCHDIR, dfd, 0, 0, 0))
        return 2;
#endif
    if (call4(N_FACCESSAT2, -100, (long)filename, 0, 0) != -2)
        return 3;
    fd = call4(N_OPENAT, -100, (long)filename, 0101, 0600);
    if (fd < 0 || call4(N_WRITE, fd, (long)content, 4, 0) != 4)
        return 4;
    if (call4(N_FACCESSAT2, dfd, (long)filename, 0, 0))
        return 8;
    static const char dot[] = ".";
    static const unsigned long long how[] = { O_DIRECTORY | 02000000, 0, 0x0c };
    if (call4(437, dfd, (long)dot, (long)how, 16) != -22)
        return 23;
    long sub = call4(437, dfd, (long)dot, (long)how, sizeof how);
    if (sub < 0 || call4(N_CLOSE, sub, 0, 0, 0) || call4(437, dfd, (long)filename, (long)how, sizeof how) != -20 ||
        call4(N_CLOSE, dfd, 0, 0, 0))
        return 24;
    if (call4(N_FTRUNCATE, fd, -1, 0, 0) != -22 || call4(N_FTRUNCATE, fd, 2, 0, 0) || call4(N_CLOSE, fd, 0, 0, 0))
        return 5;
    if (call4(N_FACCESSAT2, -100, (long)filename, 0, 0) || call4(N_FACCESSAT2, -100, (long)filename, 0, 0x80000000) != -22)
        return 6;
    fd = call4(N_OPENAT, -100, (long)filename, 0, 0);
    char buf[4];
    if (fd < 0 || call4(N_READ, fd, (long)buf, 4, 0) != 2 || buf[0] != 'r' || buf[1] != 'e')
        return 7;
    long rc = xattr_calls(filename, fd);
    if (!rc)
        rc = xattrat_calls(filename, fd);
    if (rc)
        return rc;
#if defined(__powerpc__)
    const long copy_range = 379;
#else
    const long copy_range = 326;
#endif
    static const char output[] = "copy";
    long out = call4(N_OPENAT, -100, (long)output, 0102, 0600);
    if (out < 0)
        return 25;
    long long from = 0, to = 1;
    if (call6(copy_range, fd, (long)&from, out, (long)&to, 2, 1) != -22 || from || to != 1)
        return 26;
    if (call6(copy_range, fd, (long)&from, out, (long)&to, 2, 0) != 2 || from != 2 || to != 3)
        return 27;
    if (call4(N_READ, fd, (long)buf, 1, 0) || call4(N_READ, out, (long)buf, 3, 0) != 3 || buf[0] ||
        buf[1] != 'r' || buf[2] != 'e' || call4(N_CLOSE, out, 0, 0, 0))
        return 28;
#if defined(__powerpc__)
    const long sendfile64 = 226;
#else
    const long sendfile64 = 40;
#endif
    static const char sent[] = "sent";
    out = call4(N_OPENAT, -100, (long)sent, 0102, 0600);
    if (out < 0)
        return 29;
    from = -1;
    if (call4(sendfile64, out, fd, (long)&from, 1) != -22 || from != -1)
        return 30;
    from = 1;
    if (call4(sendfile64, out, fd, (long)&from, 1) != 1 || from != 2)
        return 31;
    if (call4(N_CLOSE, out, 0, 0, 0) || call4(N_READ, fd, (long)buf, 1, 0))
        return 32;
    out = call4(N_OPENAT, -100, (long)sent, 0, 0);
    if (out < 0 || call4(N_READ, out, (long)buf, 2, 0) != 1 || buf[0] != 'e' || call4(N_CLOSE, out, 0, 0, 0))
        return 33;
#if defined(__powerpc__)
    const long sendfile_native = 186;
    struct { int off; unsigned guard; } arg = { 1, 0x13579bdf };
#else
    const long sendfile_native = 40;
    struct { long long off; unsigned guard; } arg = { 1, 0x13579bdf };
#endif
    static const char sent32[] = "sent32";
    out = call4(N_OPENAT, -100, (long)sent32, 0102, 0600);
    if (out < 0 || call4(sendfile_native, out, fd, (long)&arg.off, 1) != 1 || arg.off != 2 || arg.guard != 0x13579bdf)
        return 34;
    if (call4(N_CLOSE, out, 0, 0, 0) || call4(N_READ, fd, (long)buf, 1, 0))
        return 35;
    out = call4(N_OPENAT, -100, (long)sent32, 0, 0);
    if (out < 0 || call4(N_READ, out, (long)buf, 2, 0) != 1 || buf[0] != 'e' || call4(N_CLOSE, out, 0, 0, 0))
        return 36;
    if (call4(N_CLOSE, fd, 0, 0, 0))
        return 9;
    rc = memory_lock_calls();
    if (!rc)
        rc = file_allocation_calls();
    if (!rc)
        rc = vector_file_calls();
    if (!rc)
        rc = pipe_transfer_calls();
    if (!rc)
        rc = path_mutation_calls();
    if (!rc)
        rc = mode_owner_calls();
    if (!rc)
        rc = event_calls();
    if (!rc)
        rc = legacy_select_calls();
    if (!rc)
        rc = aio_calls();
    if (!rc)
        rc = vm_calls();
    if (!rc)
        rc = stat_calls();
    return rc ? rc : file_attr_calls();
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    long rc = file_handle_calls();
    call4(N_EXIT, rc ? rc : run(), 0, 0, 0);
    __builtin_unreachable();
}
