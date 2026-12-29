typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

enum { missing = 2, bad_fd = 9, not_tty = 25, read_only = 30, no_seek = 29 };
#define SCE(error) (0x80020000u + (error))

struct path_data {
    char payload[32];
    char folder[32];
    char missing[32];
    char unmounted[32];
    char marker[8];
};

struct file_stat {
    u8 before_mode[8];
    unsigned short mode;
    u8 before_size[62];
    u64 size;
    u8 tail[40];
    u64 guard;
};

_Static_assert(__builtin_offsetof(struct file_stat, mode) == 8, "mode");
_Static_assert(__builtin_offsetof(struct file_stat, size) == 72, "size");
_Static_assert(__builtin_offsetof(struct file_stat, guard) == 120, "guard");

struct imports {
    int (*open)(const char *, int, int);
    int (*close)(int);
    long (*lseek)(int, long, int);
    int (*fstat)(int, struct file_stat *);
    int (*ioctl)(int, unsigned, void *);
    volatile int *(*error)(void);
    long (*write)(int, const void *, u64);
    void (*exit)(int);
#ifdef PS5
    int (*under_open)(const char *, int, int);
    int (*under_close)(int);
    long (*under_read)(int, void *, u64);
    int (*posix_stat)(const char *, struct file_stat *);
    int (*posix_unlink)(const char *);
    int (*posix_rmdir)(const char *);
    int (*k_open)(const char *, int, int);
    int (*k_close)(int);
    int (*k_fstat)(int, struct file_stat *);
    int (*k_stat)(const char *, struct file_stat *);
    long (*k_seek)(int, long, int);
    long (*k_read)(int, void *, u64);
    long (*k_pread)(int, void *, u64, long);
    long (*k_write)(int, const void *, u64);
    long (*k_pwrite)(int, const void *, u64, long);
    long (*k_getdents)(int, void *, u32);
    int (*k_mkdir)(const char *, int);
    int (*k_rmdir)(const char *);
    int (*k_rename)(const char *, const char *);
    int (*k_unlink)(const char *);
    int (*k_truncate)(const char *, long);
    int (*k_chmod)(const char *, int);
#endif
};

extern long unsupported_fcntl(int fd);

static int stat_ok(const struct file_stat *s)
{
    return s->size == 6 && (s->mode & 0170000) == 0100000 && s->guard == 0x12345678u;
}

static int common(const struct imports *api, const struct path_data *paths)
{
    struct file_stat s;
    s.guard = 0x12345678u;
    int fd = api->open(paths->payload, 0, 0);
    if (fd < 3) return 40;
    if (api->fstat(fd, &s) || !stat_ok(&s)) return 41;
    if (api->lseek(fd, 2, 0) != 2 || api->lseek(fd, -1, 2) != 5) return 42;
    if (api->ioctl(fd, 0, 0) != -1 || *api->error() != not_tty) return 43;
    if (api->close(fd)) return 44;
    if (api->lseek(fd, 0, 0) != -1 || *api->error() != bad_fd) return 45;
    return 37;
}

#ifdef PS5
static int kernel_files(const struct imports *api, const struct path_data *paths)
{
    struct file_stat s;
    u8 bytes[64];
    s.guard = 0x12345678u;
    int fd = api->k_open(paths->payload, 0, 0);
    if (fd < 3) return 50;
    if (api->k_fstat(fd, &s) || !stat_ok(&s)) return 51;
    s.size = 0;
    if (api->k_stat(paths->payload, &s) || !stat_ok(&s)) return 52;
    if (api->k_seek(fd, 2, 0) != 2 || api->k_read(fd, bytes, 2) != 2 || bytes[0] != 'y' || bytes[1] != 'z') return 53;
    if (api->k_pread(fd, bytes, 2, 0) != 2 || bytes[0] != 'w' || bytes[1] != 'x') return 54;
    if (api->k_seek(fd, 0, 1) != 4 || api->k_close(fd)) return 55;
    if ((u32)api->k_open(paths->missing, 0, 0) != SCE(missing)) return 56;
    fd = api->k_open(paths->folder, 0x20000, 0);
    if (fd < 3) return 57;
    if (api->k_getdents(fd, bytes, sizeof bytes) != 16 || bytes[4] != 16 || bytes[5] || bytes[6] != 8 || bytes[7] != 7) return 58;
    if (bytes[8] != 'p' || bytes[9] != 'a' || bytes[10] != 'y' || bytes[11] != 'l' || bytes[12] != 'o' || bytes[13] != 'a' || bytes[14] != 'd' || bytes[15]) return 59;
    if (api->k_getdents(fd, bytes, sizeof bytes) || api->k_close(fd)) return 60;
    if (api->k_write(1, paths->marker, 5) != 5 || (u32)api->k_pwrite(1, paths->marker, 5, 0) != SCE(no_seek)) return 61;
    return 37;
}

static int aliases_and_readonly(const struct imports *api, const struct path_data *paths)
{
    struct file_stat s;
    u8 b[2];
    s.guard = 0x12345678u;
    int fd = api->under_open(paths->payload, 0, 0);
    if (fd < 3 || api->under_read(fd, b, 2) != 2 || b[0] != 'w' || b[1] != 'x' || api->under_close(fd)) return 65;
    if (api->under_read(fd, b, 1) != -1 || *api->error() != bad_fd) return 66;
    if (api->posix_stat(paths->payload, &s) || !stat_ok(&s)) return 67;
    if (api->posix_unlink(paths->payload) != -1 || *api->error() != read_only) return 68;
    if (api->posix_rmdir(paths->folder) != -1 || *api->error() != read_only) return 69;
    if ((u32)api->k_unlink(paths->payload) != SCE(read_only)) return 70;
    if ((u32)api->k_rename(paths->payload, paths->missing) != SCE(read_only)) return 71;
    if ((u32)api->k_mkdir(paths->folder, 0700) != SCE(read_only) || (u32)api->k_rmdir(paths->folder) != SCE(read_only)) return 72;
    if ((u32)api->k_truncate(paths->payload, 1) != SCE(read_only) || (u32)api->k_chmod(paths->payload, 0) != SCE(read_only)) return 73;
    return 37;
}
#endif

void file_main(u64 argc, const struct imports *api, const struct path_data *paths)
{
    int rc = 90;
    if (argc == 1) rc = common(api, paths);
#ifdef PS5
    if (argc == 3) rc = kernel_files(api, paths);
    if (argc == 4) rc = aliases_and_readonly(api, paths);
#endif
    if (argc == 2) {
        int fd = api->open(paths->payload, 0, 0);
        if (fd < 3 || api->write(1, paths->marker, 5) != 5) api->exit(91);
#ifdef PS5
        api->k_mkdir(paths->unmounted, 0700);
#else
        unsupported_fcntl(fd);
#endif
        rc = 92;
    }
    api->exit(rc);
}
