#if defined(__riscv)
#define N_OPENAT 56
#define N_CLOSE 57
#define N_READ 63
#define N_WRITE 64
#define N_DUP 23
#define N_EXIT 93
#define N_MMAP 222
#define N_MPROTECT 226
#define N_MUNMAP 215
#define N_BRK 214
#define N_MREMAP 216
#define N_MSYNC 227
#define N_MINCORE 232
#define N_MADVISE 233
#define N_GETCWD 17
#define N_MKDIRAT 34
#define N_UNLINKAT 35
#define N_SYMLINKAT 36
#define N_CHDIR 49
#define N_FCHDIR 50
#define N_GETDENTS64 61
#define N_READLINKAT 78
#define N_RENAMEAT2 276
#define N_STATX 291
#define N_FACCESSAT2 439
#define N_EVENTFD2 19
#define N_EPOLL_CREATE1 20
#define N_EPOLL_CTL 21
#define N_EPOLL_PWAIT 22
#define N_DUP3 24
#define N_FCNTL 25
#define N_IOCTL 29
#define N_PIPE2 59
#define N_READV 65
#define N_WRITEV 66
#define N_CLOSE_RANGE 436
#define N_LSEEK 62
#define N_PREAD64 67
#define N_PWRITE64 68
#define N_FTRUNCATE 46
#define N_FSYNC 82
#define N_FDATASYNC 83
#define N_LINKAT 37
#define N_FACCESSAT 48
#define N_FCHMODAT 53
#define N_STATFS 43
#define N_FSTATFS 44
#define N_PREADV 69
#define N_PWRITEV 70
#define N_PREADV2 286
#define N_PWRITEV2 287
#define N_SENDFILE 71
#define N_COPY_FILE_RANGE 285
#define N_FALLOCATE 47
#define N_SYNC_FILE_RANGE 84
#define N_SYNCFS 267
#define N_MLOCK 228
#define N_MUNLOCK 229
#define N_MLOCK2 284
#define N_READAHEAD 213
#define N_FADVISE 223
#define N_XATTR_FIRST 5
#define N_INOTIFY_INIT1 26
#define N_INOTIFY_ADD 27
#define N_INOTIFY_RM 28
#if __riscv_xlen == 32
#define MMAP_OFF 1
#else
#define MMAP_OFF 4096
#endif

static long call6(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long a0 __asm__("a0") = p0;
    register long a1 __asm__("a1") = p1;
    register long a2 __asm__("a2") = p2;
    register long a3 __asm__("a3") = p3;
    register long a4 __asm__("a4") = p4;
    register long a5 __asm__("a5") = p5;
    register long a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
#define N_OPENAT 257
#define N_CLOSE 3
#define N_READ 0
#define N_WRITE 1
#define N_DUP 32
#define N_EXIT 60
#define N_MMAP 9
#define N_MPROTECT 10
#define N_MUNMAP 11
#define N_BRK 12
#define N_MREMAP 25
#define N_MSYNC 26
#define N_MINCORE 27
#define N_MADVISE 28
#define N_GETCWD 79
#define N_MKDIRAT 258
#define N_UNLINKAT 263
#define N_SYMLINKAT 266
#define N_CHDIR 80
#define N_FCHDIR 81
#define N_GETDENTS64 217
#define N_READLINKAT 267
#define N_RENAMEAT2 316
#define N_STATX 332
#define N_FACCESSAT2 439
#define N_EVENTFD2 290
#define N_EPOLL_CREATE1 291
#define N_EPOLL_CTL 233
#define N_EPOLL_PWAIT 281
#define N_DUP3 292
#define N_FCNTL 72
#define N_IOCTL 16
#define N_PIPE2 293
#define N_READV 19
#define N_WRITEV 20
#define N_CLOSE_RANGE 436
#define N_LSEEK 8
#define N_PREAD64 17
#define N_PWRITE64 18
#define N_FTRUNCATE 77
#define N_FSYNC 74
#define N_FDATASYNC 75
#define N_LINKAT 265
#define N_FACCESSAT 269
#define N_FCHMODAT 268
#define N_STATFS 137
#define N_FSTATFS 138
#define N_PREADV 295
#define N_PWRITEV 296
#define N_PREADV2 327
#define N_PWRITEV2 328
#define N_SENDFILE 40
#define N_COPY_FILE_RANGE 326
#define N_FALLOCATE 285
#define N_SYNC_FILE_RANGE 277
#define N_SYNCFS 306
#define N_MLOCK 149
#define N_MUNLOCK 150
#define N_MLOCK2 325
#define N_READAHEAD 187
#define N_FADVISE 221
#define N_XATTR_FIRST 188
#define N_INOTIFY_INIT1 294
#define N_INOTIFY_ADD 254
#define N_INOTIFY_RM 255
#define MMAP_OFF 4096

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
    return call6(nr, p0, p1, p2, p3, 0, 0);
}

static long memory_calls(void)
{
    long heap = call4(N_BRK, 0, 0, 0, 0);
    if (heap <= 0 || call4(N_BRK, heap + 4096, 0, 0, 0) != heap + 4096)
        return 12;
    *(volatile char *)(heap + 4095) = 'h';
    if (*(volatile char *)(heap + 4095) != 'h' || call4(N_BRK, heap, 0, 0, 0) != heap)
        return 13;
    long map = call6(N_MMAP, 0, 4096, 3, 0x22, -1, 0);
    if (map < 0 && map >= -4095)
        return 14;
    *(volatile char *)map = 'm';
    long area = call4(N_MREMAP, map, 4096, 8192, 1);
    if ((area < 0 && area >= -4095) || *(volatile char *)area != 'm')
        return 15;
    *(volatile char *)(area + 4096) = 'p';
    unsigned char residency[2] = { 0, 0 };
    if (call4(N_MINCORE, area, 8192, (long)residency, 0) || !(residency[0] & 1) || !(residency[1] & 1))
        return 16;
    if (call4(N_MSYNC, area, 8192, 5, 0) != -22 || call4(N_MSYNC, area, 8192, 4, 0))
        return 17;
    if (call4(N_MADVISE, area + 4096, 4096, 4, 0) || *(volatile char *)(area + 4096) != 0 || *(volatile char *)area != 'm')
        return 18;
    if (call4(N_MUNMAP, area, 8192, 0, 0) || call4(N_MINCORE, area, 8192, (long)residency, 0) != -12)
        return 19;
    return 0;
}

static long path_calls(void)
{
    static const char dir[] = "basic-path-fixture", old[] = "a", new[] = "b", link[] = "s", parent[] = "..";
    static unsigned char cwd[1024], entries[1024], stx[256];
    if (call4(N_MKDIRAT, -100, (long)dir, 0700, 0))
        return 20;
    long dfd = call4(N_OPENAT, -100, (long)dir, 0200000, 0);
    if (dfd < 0 || call4(N_FCHDIR, dfd, 0, 0, 0))
        return 21;
    long n = call4(N_GETCWD, (long)cwd, sizeof cwd, 0, 0);
    if (n < (long)sizeof dir + 1 || n > sizeof cwd || cwd[n - sizeof dir - 1] != '/')
        return 22;
    for (unsigned i = 0; i < sizeof dir; ++i)
        if (cwd[n - sizeof dir + i] != dir[i])
            return 22;
    long fd = call4(N_OPENAT, -100, (long)old, 0101, 0600);
    if (fd < 0 || call4(N_CLOSE, fd, 0, 0, 0))
        return 23;
    if (call6(N_RENAMEAT2, dfd, (long)old, dfd, (long)new, 1, 0) ||
        call4(N_FACCESSAT2, dfd, (long)new, 0, 0) || call4(N_FACCESSAT2, dfd, (long)old, 0, 0) != -2)
        return 24;
    if (call4(N_SYMLINKAT, (long)new, dfd, (long)link, 0))
        return 25;
    char target[2] = { 0, '!' };
    if (call4(N_READLINKAT, dfd, (long)link, (long)target, sizeof target) != 1 || target[0] != 'b' || target[1] != '!')
        return 26;
    if (call6(N_STATX, dfd, (long)link, 0x100, 0x7ff, (long)stx, 0) || (stx[29] & 0xf0) != 0xa0 || stx[40] != 1)
        return 27;
    n = call4(N_GETDENTS64, dfd, (long)entries, sizeof entries, 0);
    if (n < 0 || n > sizeof entries)
        return 28;
    unsigned found = 0;
    for (long pos = 0; pos < n;) {
        if (n - pos < 21)
            return 29;
        const unsigned char *entry = entries + pos;
        unsigned len = entry[16] | ((unsigned)entry[17] << 8);
        if (len < 21 || len > n - pos)
            return 29;
        if (entry[20] == 0) {
            if (entry[19] == 'b') found |= 1;
            if (entry[19] == 's') found |= 2;
        }
        pos += len;
    }
    if (found != 3 || call4(N_UNLINKAT, dfd, (long)link, 0, 0) || call4(N_UNLINKAT, dfd, (long)new, 0, 0))
        return 30;
    if (call4(N_CHDIR, (long)parent, 0, 0, 0) || call4(N_CLOSE, dfd, 0, 0, 0) ||
        call4(N_UNLINKAT, -100, (long)dir, 0x200, 0))
        return 31;
    return 0;
}

struct vector {
    void *address;
    unsigned long length;
};

struct
#if defined(__x86_64__)
__attribute__((packed))
#endif
epoll_record {
    unsigned events;
    unsigned long long data;
};

static long descriptor_calls(void)
{
    int fds[2];
    if (call4(N_PIPE2, (long)fds, 02004000, 0, 0) || call4(N_FCNTL, fds[0], 1, 0, 0) != 1)
        return 32;
    long efd = call4(N_EPOLL_CREATE1, 02000000, 0, 0, 0);
    struct epoll_record event, result;
    event.events = 1;
    event.data = 0x0102030405060708ULL;
    if (efd < 0 || call4(N_EPOLL_CTL, efd, 1, fds[0], (long)&event) ||
        call6(N_EPOLL_PWAIT, efd, (long)&result, 1, 0, 0, 0) != 0)
        return 33;
    char first[2] = { 'x', 'y' }, last = 'z';
    struct vector send[2] = { { first, sizeof first }, { &last, 1 } };
    if (call4(N_WRITEV, fds[1], (long)send, 2, 0) != 3)
        return 34;
    int waiting = 0;
    if (call4(N_IOCTL, fds[0], 0x541b, (long)&waiting, 0) || waiting != 3)
        return 35;
    if (call6(N_EPOLL_PWAIT, efd, (long)&result, 1, 0, 0, 0) != 1 || result.events != 1 || result.data != event.data)
        return 36;
    if (call4(N_DUP3, fds[0], fds[0], 0, 0) != -22 || call4(N_DUP3, fds[0], 17, 02000000, 0) != 17 ||
        call4(N_FCNTL, 17, 1, 0, 0) != 1)
        return 37;
    char a, b[2];
    struct vector recv[2] = { { &a, 1 }, { b, sizeof b } };
    if (call4(N_READV, 17, (long)recv, 2, 0) != 3 || a != 'x' || b[0] != 'y' || b[1] != 'z')
        return 38;
    if (call4(N_CLOSE_RANGE, 17, 17, 0, 0) || call4(N_READ, 17, (long)&a, 1, 0) != -9 ||
        call4(N_READ, fds[0], (long)&a, 1, 0) != -11)
        return 39;
    if (call4(N_CLOSE, fds[0], 0, 0, 0) || call4(N_CLOSE, fds[1], 0, 0, 0) || call4(N_CLOSE, efd, 0, 0, 0))
        return 40;
    long eventfd = call4(N_EVENTFD2, 0, 04000, 0, 0);
    unsigned long long count = 3;
    if (eventfd < 0 || call4(N_READ, eventfd, (long)&count, sizeof count, 0) != -11 ||
        call4(N_WRITE, eventfd, (long)&count, sizeof count, 0) != sizeof count)
        return 41;
    count = 0;
    if (call4(N_READ, eventfd, (long)&count, sizeof count, 0) != sizeof count || count != 3 || call4(N_CLOSE, eventfd, 0, 0, 0))
        return 42;
    return 0;
}

static long seek_to(long fd, unsigned long long off, long whence, unsigned long long expected)
{
#if __SIZEOF_LONG__ == 4
    unsigned long long n = 0;
    if (call6(N_LSEEK, fd, (long)(off >> 32), (long)off, (long)&n, whence, 0))
        return -1;
    return n == expected ? 0 : -1;
#else
    return call4(N_LSEEK, fd, (long)off, whence, 0) == (long)expected ? 0 : -1;
#endif
}

static long position_io(long nr, long fd, const void *p, unsigned long long offset)
{
    return call6(nr, fd, (long)p, 1, (long)offset, (long)(offset >> 32), 0);
}

static long offset_calls(void)
{
    static const char name[] = "offset-fd-fixture", value[] = "q";
    const unsigned long long offset = (1ULL << 32) + 3;
    long fd = call4(N_OPENAT, -100, (long)name, 0102, 0600);
    if (fd < 0 || position_io(N_PWRITE64, fd, value, offset) != 1)
        return 43;
    char b = 1;
    if (call4(N_READ, fd, (long)&b, 1, 0) != 1 || b != 0 ||
        position_io(N_PREAD64, fd, &b, offset) != 1 || b != 'q' ||
        position_io(N_PREAD64, fd, &b, ~0ULL) != -22)
        return 44;
    if (seek_to(fd, offset, 0, offset) || call4(N_READ, fd, (long)&b, 1, 0) != 1 || b != 'q')
        return 45;
    if (call4(N_FTRUNCATE, fd, (long)offset, (long)(offset >> 32), 0) || seek_to(fd, 0, 2, offset) ||
        position_io(N_PREAD64, fd, &b, offset) != 0)
        return 46;
    if (call4(N_FSYNC, fd, 0, 0, 0) || call4(N_FDATASYNC, fd, 0, 0, 0))
        return 47;
    if (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)name, 0, 0))
        return 48;
    return 0;
}

static long hard_link_calls(void)
{
    static const char file[] = "hardlink-source", alias[] = "hardlink-alias", text[] = "marker";
    long fd = call4(N_OPENAT, -100, (long)file, 0101, 0600);
    if (fd < 0 || call4(N_WRITE, fd, (long)text, 1, 0) != 1 || call4(N_CLOSE, fd, 0, 0, 0))
        return 49;
    if (call6(N_LINKAT, -100, (long)file, -100, (long)alias, 0, 0) ||
        call6(N_LINKAT, -100, (long)file, -100, (long)alias, 0, 0) != -17)
        return 50;
    if (call4(N_FACCESSAT, -100, (long)alias, 0, 0) || call4(N_FCHMODAT, -100, (long)alias, 0640, 0))
        return 51;
    static unsigned char stx[256];
    if (call6(N_STATX, -100, (long)file, 0, 0x7ff, (long)stx, 0) || stx[16] != 2 || stx[28] != 0xa0)
        return 52;
    if (call4(N_UNLINKAT, -100, (long)file, 0, 0) || call4(N_FACCESSAT, -100, (long)file, 0, 0) != -2)
        return 53;
    fd = call4(N_OPENAT, -100, (long)alias, 0, 0);
    char byte;
    if (fd < 0 || call4(N_READ, fd, (long)&byte, 1, 0) != 1 || byte != 'm' ||
        call4(N_CLOSE, fd, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)alias, 0, 0))
        return 54;
    return 0;
}

struct fs_info {
    unsigned long type, bsize;
    unsigned long long blocks, bfree, bavail, files, ffree;
    unsigned int fsid[2];
    unsigned long namelen, frsize, flags, spare[4];
};

static int valid_fs(const struct fs_info *p)
{
    if (!p->type || p->bsize < 512 || (p->bsize & (p->bsize - 1)) || !p->frsize ||
        (p->frsize & (p->frsize - 1)) || !p->blocks || p->bfree > p->blocks || p->bavail > p->bfree ||
        p->ffree > p->files || p->namelen < 14 || p->namelen > 4096)
        return 0;
    return !(p->spare[0] | p->spare[1] | p->spare[2] | p->spare[3]);
}

static long file_system_info(void)
{
    static const char dir[] = ".";
    static struct { struct fs_info info; unsigned char guard; } by_path, by_fd;
    by_path.info.spare[3] = by_fd.info.spare[3] = ~0UL;
    by_path.guard = 55;
    by_fd.guard = 56;
    long fd = call4(N_OPENAT, -100, (long)dir, 0200000, 0);
    if (fd < 0)
        return 55;
#if __SIZEOF_LONG__ == 4
    _Static_assert(sizeof(struct fs_info) == 88, "statfs64 ABI size");
    if (call4(N_STATFS, (long)dir, 84, (long)&by_path, 0) != -22 ||
        call4(N_STATFS, (long)dir, sizeof by_path.info, (long)&by_path, 0))
        return 56;
    if (call4(N_FSTATFS, fd, 84, (long)&by_fd, 0) != -22 ||
        call4(N_FSTATFS, fd, sizeof by_fd.info, (long)&by_fd, 0))
        return 57;
#else
    _Static_assert(sizeof(struct fs_info) == 120, "statfs ABI size");
    if (call4(N_STATFS, (long)dir, (long)&by_path, 0, 0))
        return 56;
    if (call4(N_FSTATFS, fd, (long)&by_fd, 0, 0))
        return 57;
#endif
    const struct fs_info *p = &by_path.info, *f = &by_fd.info;
    if (!valid_fs(p) || !valid_fs(f) || p->type != f->type || p->bsize != f->bsize ||
        p->frsize != f->frsize || p->fsid[0] != f->fsid[0] || p->fsid[1] != f->fsid[1] ||
        p->blocks != f->blocks || !p->namelen || p->namelen != f->namelen ||
        by_path.guard != 55 || by_fd.guard != 56)
        return 58;
    return call4(N_CLOSE, fd, 0, 0, 0) == 0 ? 0 : 59;
}

static long vector_io(long nr, long fd, const void *vec, unsigned long long off)
{
    return call6(nr, fd, (long)vec, 2, (long)off, (long)(off >> 32), 0);
}

static long positioned_vector_calls(void)
{
    static const char name[] = "vector-fd-fixture", p[] = "a", q[] = "bc";
    const unsigned long long offset = (1ULL << 32) + 19;
    long fd = call4(N_OPENAT, -100, (long)name, 0102, 0600);
    long out[2][2] = { { (long)p, 1 }, { (long)q, 2 } };
    if (fd < 0 || vector_io(N_PWRITEV, fd, out, offset) != 3)
        return 60;
    char a = 0, b[2];
    long in[2][2] = { { (long)&a, 1 }, { (long)b, 2 } };
    if (vector_io(N_PREADV, fd, in, offset) != 3 || a != 'a' || b[0] != 'b' || b[1] != 'c' ||
        call4(N_READ, fd, (long)&a, 1, 0) != 1 || a != 0)
        return 61;
    if (seek_to(fd, 0, 2, offset + 3) || position_io(N_PREAD64, fd, &a, offset + 2) != 1 || a != 'c' ||
        vector_io(N_PREADV, fd, in, offset - 1) != 3 || a || b[0] != 'a' || b[1] != 'b')
        return 90;
    if (call6(N_PWRITEV2, fd, (long)out, 2, 1, 0, 16) != 3 || seek_to(fd, 0, 2, offset + 6) ||
        position_io(N_PREAD64, fd, &a, offset + 4) != 1 || a != 'b' ||
        call6(N_PREADV2, fd, (long)in, 2, 0, 0, 0x40000000) != -95)
        return 91;
    if (seek_to(fd, offset + 3, 0, offset + 3) || vector_io(N_PWRITEV2, fd, out, ~0ULL) != 3 ||
        seek_to(fd, offset + 3, 0, offset + 3) || vector_io(N_PREADV2, fd, in, ~0ULL) != 3 ||
        a != 'a' || b[0] != 'b' || b[1] != 'c' || call4(N_READ, fd, (long)&a, 1, 0) != 0)
        return 62;
    return (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)name, 0, 0)) ? 63 : 0;
}

static long copy_calls(void)
{
    static const char source[] = "copy-source", dest[] = "copy-dest", data[] = "abcde";
    long in = call4(N_OPENAT, -100, (long)source, 0102, 0600);
    long out = call4(N_OPENAT, -100, (long)dest, 0102, 0600);
    if (in < 0 || out < 0 || call4(N_WRITE, in, (long)data, 5, 0) != 5 || seek_to(in, 0, 0, 0))
        return 64;
    unsigned long long from = 1, to = 2;
    long alias = call4(N_OPENAT, -100, (long)source, 2, 0);
    char original[5];
    if (alias < 0 || call6(N_COPY_FILE_RANGE, in, (long)&from, alias, (long)&to, 3, 0) != -22 ||
        from != 1 || to != 2 || call4(N_READ, alias, (long)original, 5, 0) != 5 ||
        original[0] != 'a' || original[1] != 'b' || original[2] != 'c' || original[3] != 'd' || original[4] != 'e' ||
        call4(N_CLOSE, alias, 0, 0, 0))
        return 92;
    if (call4(N_SENDFILE, out, in, (long)&from, 2) != 2 || from != 3)
        return 65;
    if (call6(N_COPY_FILE_RANGE, in, (long)&from, out, (long)&to, 2, 0) != 2 || from != 5 || to != 4)
        return 66;
    char bytes[4];
    if (call4(N_READ, in, (long)bytes, 1, 0) != 1 || bytes[0] != 'a' ||
        call4(N_READ, out, (long)bytes, 2, 0) != 2 || bytes[0] != 'd' || bytes[1] != 'e' ||
        seek_to(out, 0, 0, 0) || call4(N_READ, out, (long)bytes, 4, 0) != 4 ||
        bytes[0] != 'b' || bytes[1] != 'c' || bytes[2] != 'd' || bytes[3] != 'e')
        return 67;
    if (call4(N_CLOSE, in, 0, 0, 0) || call4(N_CLOSE, out, 0, 0, 0) ||
        call4(N_UNLINKAT, -100, (long)source, 0, 0) || call4(N_UNLINKAT, -100, (long)dest, 0, 0))
        return 68;
    return 0;
}

static long allocation_calls(void)
{
    static const char name[] = "allocation-fixture";
    const unsigned long long offset = (1ULL << 32) + 4096;
    long fd = call4(N_OPENAT, -100, (long)name, 0102, 0600);
    if (fd < 0)
        return 69;
#if __SIZEOF_LONG__ == 4
    if (call6(N_FALLOCATE, fd, 0, 0, 0, 4096, 0))
        return 93;
    long rc = call6(N_FALLOCATE, fd, 0, (long)offset, (long)(offset >> 32), 4096, 0);
#else
    if (call4(N_FALLOCATE, fd, 0, 0, 4096))
        return 93;
    long rc = call4(N_FALLOCATE, fd, 0, (long)offset, 4096);
#endif
    if (rc || seek_to(fd, 0, 2, offset + 4096))
        return 70;
#if __SIZEOF_LONG__ == 4
    rc = call6(N_SYNC_FILE_RANGE, fd, (long)offset, (long)(offset >> 32), 4096, 0, 7);
#else
    rc = call4(N_SYNC_FILE_RANGE, fd, (long)offset, 4096, 7);
#endif
    if (rc || call4(N_SYNCFS, fd, 0, 0, 0))
        return 71;
    if (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)name, 0, 0))
        return 72;
    return 0;
}

static long memory_lock_calls(void)
{
    long map = call6(N_MMAP, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)map >= (unsigned long)-4095)
        return 73;
    long rc = call4(N_MLOCK, map, 4096, 0, 0);
    if (rc)
        return rc < 0 && rc >= -125 ? 100 - rc : 77;
    volatile char *byte = (volatile char *)map;
    *byte = 'x';
    if (call4(N_MADVISE, map, 4096, 4, 0) != -22 || *byte != 'x' || call4(N_MUNLOCK, map, 4096, 0, 0))
        return 74;
    if (call4(N_MLOCK2, map, 4096, 2, 0) != -22 || call4(N_MLOCK2, map, 4096, 1, 0) ||
        call4(N_MADVISE, map, 4096, 4, 0) != -22 || call4(N_MUNLOCK, map, 4096, 0, 0))
        return 75;
    if (call4(N_MADVISE, map, 4096, 4, 0) || *byte != 0 || call4(N_MUNMAP, map, 4096, 0, 0))
        return 76;
    map = call6(N_MMAP, 0, 12288, 3, 0x22, -1, 0);
    if ((unsigned long)map >= (unsigned long)-4095 || call4(N_MLOCK, map, 12288, 0, 0) ||
        call4(N_MUNLOCK, map + 4096, 4096, 0, 0) || call4(N_MADVISE, map + 4096, 4096, 4, 0) ||
        call4(N_MADVISE, map, 4096, 4, 0) != -22 || call4(N_MADVISE, map + 8192, 4096, 4, 0) != -22 ||
        call4(N_MUNLOCK, map, 12288, 0, 0) || call4(N_MUNMAP, map, 12288, 0, 0))
        return 94;
    static const char name[] = "basic-fd-fixture";
    long fd = call4(N_OPENAT, -100, (long)name, 0, 0);
    map = call6(N_MMAP, 0, 4096, 1, 2, fd, 0);
    if (fd < 0 || (unsigned long)map >= (unsigned long)-4095 || call4(N_CLOSE, fd, 0, 0, 0) ||
        call4(N_MLOCK, map, 4096, 0, 0) || *(volatile const char *)map != 'f' ||
        call4(N_MADVISE, map, 4096, 4, 0) != -22 || call4(N_MUNLOCK, map, 4096, 0, 0) ||
        call4(N_MADVISE, map, 4096, 4, 0) || call4(N_MUNMAP, map, 4096, 0, 0))
        return 95;
    return 0;
}

static long fadvise(long fd, unsigned long long offset, unsigned long long len, long advice)
{
#if __SIZEOF_LONG__ == 4
    return call6(N_FADVISE, fd, (long)offset, (long)(offset >> 32), (long)len, (long)(len >> 32), advice);
#else
    return call4(N_FADVISE, fd, (long)offset, (long)len, advice);
#endif
}

static long readahead(long fd, unsigned long long offset)
{
#if __SIZEOF_LONG__ == 4
    return call4(N_READAHEAD, fd, (long)offset, (long)(offset >> 32), 4096);
#else
    return call4(N_READAHEAD, fd, (long)offset, 4096, 0);
#endif
}

static long file_advice_calls(void)
{
    static const char name[] = "advice-fixture", value[] = "p";
    const unsigned long long offset = (1ULL << 32) + 4096;
    long fd = call4(N_OPENAT, -100, (long)name, 0102, 0600);
    if (fd < 0 || position_io(N_PWRITE64, fd, "q", 4096) != 1 || position_io(N_PWRITE64, fd, value, offset) != 1)
        return 78;
    if (fadvise(fd, offset, 4096, 2) != 0 || fadvise(fd, offset, ~0ULL, 2) != -22 || fadvise(fd, offset, 4096, 99) != -22)
        return 79;
    if (readahead(fd, offset) || readahead(-1, offset) != -9)
        return 80;
    char b = 1;
    if (call4(N_READ, fd, (long)&b, 1, 0) != 1 || b != 0 || position_io(N_PREAD64, fd, &b, 4096) != 1 || b != 'q' ||
        position_io(N_PREAD64, fd, &b, offset) != 1 || b != 'p')
        return 81;
    return (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)name, 0, 0)) ? 82 : 0;
}

static long xattr_calls(void)
{
    static const char name[] = "xattr-fixture", key[] = "user.relift_fixture", value[] = "xyz";
    long fd = call4(N_OPENAT, -100, (long)name, 0102, 0600);
    if (fd < 0)
        return 83;
    for (long form = 0; form < 3; ++form) {
        long arg = form < 2 ? (long)name : fd;
        long nr = N_XATTR_FIRST + form;
        if (call6(nr, arg, (long)key, (long)value, 3, 1, 0) ||
            call6(nr, arg, (long)key, (long)value, 3, 1, 0) != -17)
            return 84 + form;
        if (call6(nr, arg, (long)key, 0, 65537, 0, 0) != -7 ||
            call6(nr, arg, (long)key, 0, 65537, 4, 0) != -22)
            return 106 + form;
        if (call6(nr, arg, (long)key, (long)value, 3, 4, 0) != -22 ||
            call6(nr, arg, (long)key, (long)value, 3, 2, 0))
            return 97 + form;
        char b[128];
        for (unsigned j = 0; j < sizeof b; j++)
            b[j] = '!';
        if (call4(nr + 3, arg, (long)key, 0, 0) != 3 || call4(nr + 3, arg, (long)key, (long)(b + 1), 2) != -34 ||
            call4(nr + 6, arg, (long)(b + 1), 1, 0) != -34)
            return 100 + form;
        for (unsigned j = 0; j < sizeof b; j++)
            if (b[j] != '!')
                return 103 + form;
        if (call4(nr + 3, arg, (long)key, (long)(b + 1), 3) != 3 || b[0] != '!' || b[1] != 'x' ||
            b[2] != 'y' || b[3] != 'z' || b[4] != '!')
            return 87 + form;
        long size = call4(nr + 6, arg, (long)b, sizeof b, 0);
        int found = 0;
        for (long i = 0; size >= 0 && (unsigned long)size <= sizeof b && i + (long)sizeof key <= size; i++) {
            if (i && b[i - 1])
                continue;
            unsigned j = 0;
            while (j < sizeof key && b[i + j] == key[j])
                ++j;
            if (j == sizeof key)
                found = 1;
        }
        if (!found)
            return 90 + form;
        if (call4(nr + 9, arg, (long)key, 0, 0) || call4(nr + 3, arg, (long)key, 0, 0) != -61)
            return 93 + form;
    }
    return (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)name, 0, 0)) ? 96 : 0;
}

static long xattrat_calls(void)
{
    static const char dir[] = "xattr-at-dir", file[] = "file", key[] = "user.relift_at", value[] = "abc", empty[] = "";
    if (call4(N_MKDIRAT, -100, (long)dir, 0700, 0))
        return 97;
    long root = call4(N_OPENAT, -100, (long)dir, 0200000, 0);
    long fd = call4(N_OPENAT, root, (long)file, 0102, 0600);
    if (root < 0 || fd < 0)
        return 98;
    struct { unsigned long long value; unsigned int size, flags; } args = { (unsigned long)value, 3, 1 };
    _Static_assert(sizeof args == 16, "xattr_args");
    args.flags = 4;
    for (long nr = 463; nr <= 464; ++nr) {
        if (call6(nr, root, (long)file, 0, (long)key, 0, 8) != -22 ||
            call6(nr, root, (long)file, 0, (long)key, 0, 8192) != -7 ||
            call6(nr, root, (long)file, 0, (long)key, (long)&args, sizeof args) != -22)
            return 109 + nr - 463;
    }
    args.flags = 1;
    if (call6(463, root, (long)file, 0, (long)key, (long)&args, 8) != -22 ||
        call6(463, root, (long)file, 0, (long)key, (long)&args, sizeof args))
        return 99;
    char buf[128];
    args.value = (unsigned long)buf;
    args.size = sizeof buf;
    args.flags = 0;
    if (call6(464, fd, (long)empty, 0x1000, (long)key, (long)&args, sizeof args) != 3 ||
        buf[0] != 'a' || buf[1] != 'b' || buf[2] != 'c')
        return 100;
    long n = call6(465, root, (long)file, 0, (long)buf, sizeof buf, 0);
    if (n < (long)sizeof key || n > (long)sizeof buf)
        return 101;
    int found = 0;
    for (long i = 0; i + (long)sizeof key <= n; i++) {
        if (i && buf[i - 1])
            continue;
        unsigned j = 0;
        while (j < sizeof key && buf[i + j] == key[j])
            ++j;
        if (j == sizeof key)
            found = 1;
    }
    if (!found || call4(466, fd, (long)empty, 0x1000, (long)key) ||
        call6(464, root, (long)file, 0, (long)key, (long)&args, sizeof args) != -61)
        return 102;
    if (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_UNLINKAT, root, (long)file, 0, 0) ||
        call4(N_CLOSE, root, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)dir, 0x200, 0))
        return 103;
    return 0;
}

static long inotify_calls(void)
{
    static const char dir[] = "inotify-fixture", file[] = "inotify-fixture/flag";
    struct { int wd; unsigned mask, cookie, len; char name[32]; } event;
    long notify = call4(N_INOTIFY_INIT1, 02004000, 0, 0, 0);
    if (notify < 0 || call4(N_FCNTL, notify, 1, 0, 0) != 1 ||
        call4(N_READ, notify, (long)&event, sizeof event, 0) != -11)
        return 111;
    if (call4(N_MKDIRAT, -100, (long)dir, 0700, 0))
        return 112;
    long watch = call4(N_INOTIFY_ADD, notify, (long)dir, 0x100, 0);
    if (watch < 0)
        return 113;
    long fd = call4(N_OPENAT, -100, (long)file, 0102, 0600);
    if (fd < 0 || call4(N_CLOSE, fd, 0, 0, 0))
        return 114;
    long n = call4(N_READ, notify, (long)&event, sizeof event, 0);
    if (n < 21 || event.len != (unsigned)n - 16 || event.wd != watch || event.mask != 0x100 || event.cookie || event.len < 5 ||
        event.name[0] != 'f' || event.name[1] != 'l' || event.name[2] != 'a' || event.name[3] != 'g' || event.name[4])
        return 115;
    if (call4(N_INOTIFY_RM, notify, watch, 0, 0) || call4(N_INOTIFY_RM, notify, watch, 0, 0) != -22 ||
        call4(N_READ, notify, (long)&event, sizeof event, 0) != 16 || event.wd != watch || event.mask != 0x8000 || event.cookie || event.len)
        return 116;
    if (call4(N_CLOSE, notify, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)file, 0, 0) ||
        call4(N_UNLINKAT, -100, (long)dir, 0x200, 0))
        return 117;
    return 0;
}

static long openat2_calls(void)
{
    static const char dir[] = "openat2-dir", file[] = "file", alias[] = "alias", value[] = "a";
    enum { N_OPENAT2 = 437 };
    if (call4(N_MKDIRAT, -100, (long)dir, 0700, 0))
        return 118;
    long root = call4(N_OPENAT, -100, (long)dir, 0200000, 0);
    long fd = call4(N_OPENAT, root, (long)file, 0101, 0600);
    if (root < 0 || fd < 0 || call4(N_WRITE, fd, (long)value, 1, 0) != 1 || call4(N_CLOSE, fd, 0, 0, 0) ||
        call4(N_SYMLINKAT, (long)file, root, (long)alias, 0))
        return 119;
    static const unsigned long long unknown[3] = { 0, 0, 1ULL << 63 };
    static const unsigned long long extended[4] = { 0, 0, 0, 1ULL << 56 };
    if (call4(N_OPENAT2, root, (long)file, (long)unknown, sizeof unknown) != -22 ||
        call4(N_OPENAT2, root, (long)file, (long)extended, sizeof extended) != -7)
        return 123;
    static const unsigned long long how[3] = { 02000000, 0, 4 | 8 };
    if (call4(N_OPENAT2, root, (long)file, (long)how, 16) != -22 ||
        call4(N_OPENAT2, root, (long)alias, (long)how, sizeof how) != -40)
        return 120;
    fd = call4(N_OPENAT2, root, (long)file, (long)how, sizeof how);
    char byte;
    if (fd < 0 || call4(N_FCNTL, fd, 1, 0, 0) != 1 || call4(N_READ, fd, (long)&byte, 1, 0) != 1 || byte != 'a' ||
        call4(N_CLOSE, fd, 0, 0, 0))
        return 121;
    if (call4(N_UNLINKAT, root, (long)alias, 0, 0) || call4(N_UNLINKAT, root, (long)file, 0, 0) ||
        call4(N_CLOSE, root, 0, 0, 0) || call4(N_UNLINKAT, -100, (long)dir, 0x200, 0))
        return 122;
    return 0;
}

static long fs_mode_calls(void)
{
#if defined(__riscv)
    enum { mknodat = 33, truncate = 45, fchmod = 52, fchownat = 54, fchown = 55, umask = 166 };
#else
    enum { mknodat = 259, truncate = 76, fchmod = 91, fchownat = 260, fchown = 93, umask = 95 };
#endif
    static const char dot[] = ".", fifo[] = "rv-fifo", file[] = "rv-truncate", empty[] = "";
    long dfd = call4(N_OPENAT, -100, (long)dot, 0, 0);
    if (dfd < 0 || call4(mknodat, dfd, (long)fifo, 010600, 0) || call4(mknodat, -100, (long)fifo, 010600, 0) != -17)
        return 114;
    long old = call4(umask, 0077, 0, 0, 0);
    if (old < 0 || call4(umask, 0022, 0, 0, 0) != 0077 || call4(umask, old, 0, 0, 0) != 0022)
        return 115;
    long fd = call4(N_OPENAT, dfd, (long)file, 0102, 0600);
    if (fd < 0 || call4(fchmod, fd, 0640, 0, 0) || call4(fchmod, -1, 0640, 0, 0) != -9)
        return 116;
    unsigned char st[256];
    if (call6(N_STATX, dfd, (long)file, 0, 2, (long)st, 0) || (st[28] | ((unsigned)st[29] << 8)) != 0100640)
        return 117;
    if (call4(452, fd, (long)empty, 0600, 0x1000) || call4(452, fd, (long)empty, 0600, 0x40000000) != -22 ||
        call6(N_STATX, dfd, (long)file, 0, 2, (long)st, 0) || (st[28] | ((unsigned)st[29] << 8)) != 0100600)
        return 118;
    if (call4(fchown, fd, -1, -1, 0) || call4(fchown, -1, -1, -1, 0) != -9 ||
        call6(fchownat, -100, (long)file, -1, -1, 0, 0) || call6(fchownat, -2, (long)file, -1, -1, 0, 0) != -9)
        return 119;
    const unsigned long long offset = (1ULL << 32) + 8192;
#if defined(__riscv) && __riscv_xlen == 32
    if (call4(truncate, (long)file, 8192, 1, 0) || call4(truncate, (long)file, 8192, -1, 0) != -22)
        return 120;
    unsigned long long end;
    if (call6(N_LSEEK, fd, 0, 0, (long)&end, 2, 0) || end != offset)
        return 121;
#else
    if (call4(truncate, (long)file, (long)offset, 0, 0) || call4(truncate, (long)file, -1, 0, 0) != -22)
        return 120;
    if ((unsigned long long)call4(N_LSEEK, fd, 0, 2, 0) != offset)
        return 121;
#endif
    return call4(N_CLOSE, fd, 0, 0, 0) || call4(N_CLOSE, dfd, 0, 0, 0) ? 122 : 0;
}

static long pipe_transfer_calls(void)
{
#if defined(__riscv)
    enum { splice = 76, tee = 77, vmsplice = 75, memfd = 279 };
#else
    enum { splice = 275, tee = 276, vmsplice = 278, memfd = 319 };
#endif
    static const char name[] = "rv-pipe-source", bytes[] = "abc";
    long fd = call4(memfd, (long)name, 3, 0, 0);
    if (fd < 0 || call4(memfd, (long)name, 0x80000000u, 0, 0) != -22 ||
        call4(N_FCNTL, fd, 1, 0, 0) != 1 || call4(N_WRITE, fd, (long)bytes, 3, 0) != 3)
        return 123;
    int src[2], dst[2];
    if (call4(N_PIPE2, (long)src, 04000, 0, 0) || call4(N_PIPE2, (long)dst, 04000, 0, 0))
        return 124;
    long long offset = 1;
    if (call6(splice, fd, (long)&offset, src[1], 0, 2, 2) != 2 || offset != 3 || call4(tee, src[0], dst[1], 2, 2) != 2)
        return 125;
    char a[2], b[2];
    if (call4(N_READ, src[0], (long)a, 2, 0) != 2 || a[0] != 'b' || a[1] != 'c' ||
        call4(N_READ, dst[0], (long)b, 2, 0) != 2 || b[0] != 'b' || b[1] != 'c' || call4(tee, src[0], dst[1], 2, 2) != -11)
        return 126;
    struct vector iov = { a, sizeof a };
    if (call4(vmsplice, dst[1], (long)&iov, 1, 2) != 2 || call4(N_READ, dst[0], (long)b, 2, 0) != 2 ||
        b[0] != 'b' || b[1] != 'c')
        return 127;
    if (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_CLOSE, src[0], 0, 0, 0) || call4(N_CLOSE, src[1], 0, 0, 0) ||
        call4(N_CLOSE, dst[0], 0, 0, 0) || call4(N_CLOSE, dst[1], 0, 0, 0))
        return 127;
    return 0;
}

static long file_wait_calls(void)
{
#if defined(__riscv) && __riscv_xlen == 32
    enum { pselect = 413, ppoll = 414 };
#elif defined(__riscv)
    enum { pselect = 72, ppoll = 73 };
#else
    enum { pselect = 270, ppoll = 271 };
#endif
    int ends[2];
    if (call4(N_PIPE2, (long)ends, 04000, 0, 0) || (unsigned)ends[0] >= sizeof(long) * 8)
        return 97;
    struct { int fd; short events, revents; } pf = { ends[0], 1, -1 };
    long long ts[2] = { 0, 0 };
    unsigned long want = 1UL << ends[0], set = want;
    if (call6(ppoll, (long)&pf, 1, (long)ts, 0, 0, 0) || pf.revents ||
        call6(pselect, ends[0] + 1, (long)&set, 0, 0, (long)ts, 0) || set)
        return 98;
    char ch = 'p';
    if (call4(N_WRITE, ends[1], (long)&ch, 1, 0) != 1)
        return 99;
    set = want;
    if (call6(ppoll, (long)&pf, 1, (long)ts, 0, 0, 0) != 1 || pf.revents != 1 ||
        call6(pselect, ends[0] + 1, (long)&set, 0, 0, (long)ts, 0) != 1 || set != want)
        return 99;
    long ep = call4(N_EPOLL_CREATE1, 0, 0, 0, 0);
    const unsigned long long token = 0x0807060504030201ULL;
    struct epoll_record watch = { 1, token }, got;
    if (ep < 0 || call4(N_EPOLL_CTL, ep, 1, ends[0], (long)&watch) ||
        call6(441, ep, (long)&got, 1, (long)ts, 0, 0) != 1 || got.events != 1 || got.data != token)
        return 110;
    ts[1] = 1000000000;
    if (call6(441, ep, (long)&got, 1, (long)ts, 0, 0) != -22 || call4(N_CLOSE, ep, 0, 0, 0) ||
        call4(N_CLOSE, ends[0], 0, 0, 0) || call4(N_CLOSE, ends[1], 0, 0, 0))
        return 111;
    return 0;
}

static long aio_calls(void)
{
#if defined(__riscv)
    enum { setup = 0, destroy = 1, getevents = 4, submit = 2, cancel = 3, ioprio_set = 30, ioprio_get = 31 };
#if __riscv_xlen == 32
    enum { pgetevents = 416 };
#else
    enum { pgetevents = 292 };
#endif
#else
    enum { setup = 206, destroy = 207, getevents = 208, submit = 209, cancel = 210, pgetevents = 333, ioprio_set = 251, ioprio_get = 252 };
#endif
    unsigned long ctx = 0;
    if (call4(setup, 0, (long)&ctx, 0, 0) != -22 || ctx || call4(setup, 8, (long)&ctx, 0, 0) || !ctx)
        return 109;
    static const char file[] = "aio-source", data[] = "aio";
    long fd = call4(N_OPENAT, -100, (long)file, 0102, 0600);
    if (fd < 0)
        return 120;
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
        return 121;
    unsigned long long ev[4];
#if defined(__riscv) && __riscv_xlen == 32
    long completed = call6(pgetevents, ctx, 1, 1, (long)ev, 0, 0);
#else
    long completed = call6(getevents, ctx, 1, 1, (long)ev, 0, 0);
#endif
    if (completed != 1 || ev[0] != req.token || ev[1] != (unsigned long)&req || ev[2] != 3 || ev[3])
        return 122;
    char got[4];
    if (call4(N_READ, fd, (long)got, sizeof got, 0) != 4 || got[0] || got[1] != 'a' || got[2] != 'i' || got[3] != 'o')
        return 123;
    long long quick[2] = { 0, 0 };
    if (call6(pgetevents, ctx, 1, 1, (long)ev, (long)quick, 0))
        return 124;
    if (call4(cancel, ctx, (long)&req, (long)ev, 0) != -22 || call4(destroy, ctx, 0, 0, 0) ||
        call4(destroy, ctx, 0, 0, 0) != -22 || call4(N_CLOSE, fd, 0, 0, 0))
        return 125;
    long priority = call4(ioprio_get, 1, 0, 0, 0);
    if (priority < 0 || call4(ioprio_set, 1, 0, priority, 0) || call4(ioprio_get, 1, 0, 0, 0) != priority ||
        call4(ioprio_get, 0, 0, 0, 0) != -22 || call4(ioprio_set, 0, 0, 0, 0) != -22)
        return 126;
    return 0;
}

#if __SIZEOF_LONG__ == 4
static long mseal_32bit(void)
{
    long addr = call6(N_MMAP, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)addr >= (unsigned long)-4095 || call4(462, addr, 4096, 0, 0) != -38 ||
        call4(N_MPROTECT, addr, 4096, 1, 0) || call4(N_MUNMAP, addr, 4096, 0, 0))
        return 144;
    return 0;
}
#endif

static long vm_calls(void)
{
#if defined(__riscv)
    enum { sync = 81, msync = 227, mincore = 232, lockall = 230, unlockall = 231,
           remap_pages = 234, membarrier = 283 };
#else
    enum { sync = 162, msync = 26, mincore = 27, lockall = 151, unlockall = 152,
           remap_pages = 216, membarrier = 324 };
#endif
    if (call4(sync, -1, -1, -1, -1))
        return 130;
    if (call4(lockall, 4, 0, 0, 0) != -22 || call4(lockall, 2, 0, 0, 0))
        return 131;
    long addr = call6(N_MMAP, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 132;
    volatile char *p = (volatile char *)addr;
    *p = 'a';
    if (call4(msync, addr, 4096, 6, 0) != -16 || call4(unlockall, -1, 0, 0, 0) ||
        call4(msync, addr, 4096, 6, 0) || call4(msync, addr + 1, 1, 4, 0) != -22)
        return 133;
    unsigned char residency[2] = { 0, 0xa7 };
    if (call4(mincore, addr, 1, (long)residency, 0) || !(residency[0] & 1) || residency[1] != 0xa7 ||
        call4(mincore, addr + 1, 1, (long)residency, 0) != -22 || call4(N_MUNMAP, addr, 4096, 0, 0))
        return 134;
    if (call4(mincore, addr, 1, (long)residency, 0) != -12)
        return 135;
    static const char file[] = "vm-sync-file";
    static const char first[4096] = "a", second[4096] = "b";
    long fd = call4(N_OPENAT, -100, (long)file, 0102, 0600);
    if (fd < 0 || call4(N_WRITE, fd, (long)first, sizeof first, 0) != sizeof first ||
        call4(N_WRITE, fd, (long)second, sizeof second, 0) != sizeof second)
        return 136;
    addr = call6(N_MMAP, 0, 4096, 3, 1, fd, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 137;
    p = (volatile char *)addr;
    if (*p != 'a' || call5(remap_pages, addr, 4096, 1, 1, 0) != -22 || *p != 'a' ||
        call5(remap_pages, addr, 4096, 0, 1, 0) || *p != 'b')
        return 138;
    *p = 'x';
    if (call4(msync, addr, 4096, 4, 0) || call4(N_MUNMAP, addr, 4096, 0, 0))
        return 139;
    addr = call6(N_MMAP, 0, 8192, 1, 1, fd, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 140;
    p = (volatile char *)addr;
    if (p[0] != 'a' || p[4096] != 'x' || call4(N_MUNMAP, addr, 8192, 0, 0) || call4(N_CLOSE, fd, 0, 0, 0))
        return 141;
    if ((call4(membarrier, 0, 0, 0, 0) & 24) != 24 || call4(membarrier, 0, 1, 0, 0) != -22 ||
        call4(membarrier, 8, 0, 0, 0) != -1 || call4(membarrier, 16, 0, 0, 0) || call4(membarrier, 8, 0, 0, 0))
        return 142;
#if __SIZEOF_LONG__ == 8
    addr = call6(N_MMAP, 0, 4096, 3, 0x22, -1, 0);
    if ((unsigned long)addr >= (unsigned long)-4095)
        return 143;
    if (call4(462, addr, 4096, 1, 0) != -22 || call4(462, addr, 4096, 0, 0) ||
        call4(N_MPROTECT, addr, 4096, 1, 0) != -1 || call4(N_MUNMAP, addr, 4096, 0, 0) != -1)
        return 144;
#endif
    return 0;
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
    static const char content[4096] = "file";
    static const char next[] = "next";
    static const char filename[] = "basic-fd-fixture";
    char buf = 0;
    long fd = call4(N_OPENAT, -100, (long)filename, 0101, 0600);
    if (fd < 0)
        return 1;
    if (call4(N_WRITE, fd, (long)content, sizeof content, 0) != sizeof content ||
        call4(N_WRITE, fd, (long)next, sizeof next, 0) != sizeof next || call4(N_CLOSE, fd, 0, 0, 0))
        return 2;
    fd = call4(N_OPENAT, -100, (long)filename, 0, 0);
    if (fd < 0)
        return 3;
    long copy = call4(N_DUP, fd, 0, 0, 0);
    if (copy < 0 || copy == fd)
        return 4;
    if (call4(N_READ, fd, (long)&buf, 1, 0) != 1 || buf != 'f')
        return 5;
    if (call4(N_CLOSE, fd, 0, 0, 0) || call4(N_READ, fd, (long)&buf, 1, 0) != -9)
        return 6;
    if (call4(N_READ, copy, (long)&buf, 1, 0) != 1 || buf != 'i')
        return 7;
    long map = call6(N_MMAP, 0, 4096, 1, 2, copy, MMAP_OFF);
    if (map < 0 && map >= -4095)
        return 8;
    if (call4(N_CLOSE, copy, 0, 0, 0) || *(volatile const char *)map != 'n')
        return 9;
    if (call4(N_MPROTECT, map + 1, 4096, 0, 0) != -22 ||
        call4(N_MPROTECT, map, 4096, 0, 0) || call4(N_MPROTECT, map, 4096, 1, 0))
        return 10;
    if (*(volatile const char *)map != 'n' || call4(N_MUNMAP, map, 4096, 0, 0))
        return 11;
    long rc = memory_calls();
    if (!rc)
        rc = path_calls();
    if (!rc)
        rc = descriptor_calls();
    if (!rc)
        rc = offset_calls();
    if (!rc)
        rc = hard_link_calls();
    if (!rc)
        rc = file_system_info();
    if (!rc)
        rc = positioned_vector_calls();
    if (!rc)
        rc = copy_calls();
    if (!rc)
        rc = allocation_calls();
    if (!rc)
        rc = memory_lock_calls();
    if (!rc)
        rc = file_advice_calls();
    if (!rc)
        rc = xattr_calls();
    if (!rc)
        rc = xattrat_calls();
    if (!rc)
        rc = inotify_calls();
    if (!rc)
        rc = openat2_calls();
    if (!rc)
        rc = fs_mode_calls();
    long transfer = rc ? 0 : pipe_transfer_calls();
    long wait = rc ? 0 : file_wait_calls();
    if (transfer && wait)
        return 112;
    if (rc || transfer || wait)
        return rc ? rc : transfer ? transfer : wait;
    rc = aio_calls();
#if __SIZEOF_LONG__ == 4
    if (!rc)
        rc = mseal_32bit();
#endif
    if (!rc)
        rc = vm_calls();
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
