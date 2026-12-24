/**
 * @file io.c
 * @brief The firmware's file functions (IoFileMgrForUser) over host
 * directories mounted as PSP devices (ms0:, umd0:, disc0:, host0:, as
 * rl_psp_mount sets them): open, read, write, seek and close of files,
 * directory listings in name order, file status, the current directory, and
 * the emulator device controls pspautotests send their output through.
 * Descriptors 0 to 2 are stdin, stdout and stderr; writes to 1 and 2 go to
 * the sink. A path with a ".." part is refused.
 *
 * Facts: pspsdk's pspiofilemgr.h, pspiofilemgr_fcntl.h and
 * pspiofilemgr_stat.h (BSD).
 */
#include "psp_int.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#else
#include <unistd.h>
#endif

enum {
    PSP_O_RDONLY = 0x0001,
    PSP_O_WRONLY = 0x0002,
    PSP_O_APPEND = 0x0100,
    PSP_O_CREAT = 0x0200,
    PSP_O_TRUNC = 0x0400,
    PSP_O_EXCL = 0x0800,
    FIRST_FD = 3,
};

/** @brief A directory listing: names in order, and the next to give. */
typedef struct listing {
    char **names;
    size_t n, next;
} listing;

bool rl_psp_mount(rl_psp *m, const char *dev, const char *dir)
{
    for (uint32_t i = 0; i < m->nmounts; i++)
        if (!strcmp(m->mount_dev[i], dev)) {
            snprintf(m->mount_dir[i], sizeof m->mount_dir[i], "%s", dir);
            return true;
        }
    if (m->nmounts == RL_PSP_MOUNTS || strlen(dev) >= sizeof m->mount_dev[0])
        return false;
    snprintf(m->mount_dev[m->nmounts], sizeof m->mount_dev[0], "%s", dev);
    snprintf(m->mount_dir[m->nmounts], sizeof m->mount_dir[0], "%s", dir);
    m->nmounts++;
    return true;
}

/** @brief The host path of a guest path, or false when no mount holds it or it climbs out. */
static bool host_path(rl_psp *m, const char *guest, char *out, size_t n)
{
    char full[600];
    if (!strchr(guest, ':')) {
        if (!m->cwd[0])
            return false;
        snprintf(full, sizeof full, "%s/%s", m->cwd, guest);
    } else
        snprintf(full, sizeof full, "%s", guest);
    char *colon = strchr(full, ':');
    char dev[16];
    size_t dl = (size_t)(colon - full) + 1;
    if (dl >= sizeof dev)
        return false;
    memcpy(dev, full, dl);
    dev[dl] = 0;
    for (char *p = dev; *p; p++)
        if (*p >= 'A' && *p <= 'Z')
            *p = (char)(*p - 'A' + 'a');
    const char *dir = NULL;
    for (uint32_t i = 0; i < m->nmounts; i++)
        if (!strcmp(m->mount_dev[i], dev))
            dir = m->mount_dir[i];
    if (!dir)
        return false;
    const char *rest = colon + 1;
    for (const char *p = rest; *p;) {
        while (*p == '/' || *p == '\\')
            p++;
        const char *e = p;
        while (*e && *e != '/' && *e != '\\')
            e++;
        if (e - p == 2 && p[0] == '.' && p[1] == '.')
            return false;
        p = e;
    }
    while (*rest == '/')
        rest++;
    int k = snprintf(out, n, "%s/%s", dir, rest);
    return k > 0 && (size_t)k < n;
}

static int new_fd(rl_psp *m)
{
    for (unsigned i = 0; i < RL_PSP_FILES; i++)
        if (!m->files[i].used) {
            memset(&m->files[i], 0, sizeof m->files[i]);
            m->files[i].used = true;
            return (int)i + FIRST_FD;
        }
    return -1;
}

static rl_psp_file *file(rl_psp *m, uint32_t fd)
{
    if (fd < FIRST_FD || fd - FIRST_FD >= RL_PSP_FILES || !m->files[fd - FIRST_FD].used)
        return NULL;
    return &m->files[fd - FIRST_FD];
}

static uint32_t err_of(int e) { return e == ENOENT ? PSP_ENOENT : 0x80010000u | (uint32_t)(e & 0xFFFF); }

static int32_t io_open(rl_psp *m, rl_ctx *c)
{
    char g[512], h[600];
    if (!rl_psp_str(m, rl_psp_arg(c, 0), g, sizeof g))
        return (int32_t)PSP_ILLEGAL_ADDR;
    if (!host_path(m, g, h, sizeof h))
        return (int32_t)PSP_ENODEV;
    uint32_t fl = rl_psp_arg(c, 1);
    const char *mode;
    bool w = fl & PSP_O_WRONLY, r = fl & PSP_O_RDONLY;
    if (w && (fl & PSP_O_EXCL) && (fl & PSP_O_CREAT)) {
        FILE *x = fopen(h, "rb");
        if (x) {
            fclose(x);
            return (int32_t)(0x80010000u | 17u);
        }
    }
    if (!w)
        mode = "rb";
    else if (fl & PSP_O_APPEND)
        mode = r ? "a+b" : "ab";
    else if (fl & PSP_O_TRUNC)
        mode = r ? "w+b" : "wb";
    else {
        FILE *x = fopen(h, "r+b");
        if (!x && (fl & PSP_O_CREAT))
            x = fopen(h, "w+b");
        if (!x)
            return (int32_t)err_of(errno);
        int fd = new_fd(m);
        if (fd < 0) {
            fclose(x);
            return (int32_t)PSP_EMFILE;
        }
        m->files[fd - FIRST_FD].f = x;
        snprintf(m->files[fd - FIRST_FD].path, sizeof m->files[0].path, "%s", h);
        return fd;
    }
    if (w && !(fl & PSP_O_CREAT)) {
        FILE *x = fopen(h, "rb");
        if (!x)
            return (int32_t)PSP_ENOENT;
        fclose(x);
    }
    FILE *f = fopen(h, mode);
    if (!f)
        return (int32_t)err_of(errno);
    struct stat st;
    if (stat(h, &st) == 0 && S_ISDIR(st.st_mode)) {
        fclose(f);
        return (int32_t)PSP_ENOENT;
    }
    int fd = new_fd(m);
    if (fd < 0) {
        fclose(f);
        return (int32_t)PSP_EMFILE;
    }
    m->files[fd - FIRST_FD].f = f;
    snprintf(m->files[fd - FIRST_FD].path, sizeof m->files[0].path, "%s", h);
    return fd;
}

static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int32_t io_dopen(rl_psp *m, rl_ctx *c)
{
    char g[512], h[600];
    if (!rl_psp_str(m, rl_psp_arg(c, 0), g, sizeof g))
        return (int32_t)PSP_ILLEGAL_ADDR;
    if (!host_path(m, g, h, sizeof h))
        return (int32_t)PSP_ENODEV;
    DIR *d = opendir(h);
    if (!d)
        return (int32_t)PSP_ENOENT;
    listing *l = calloc(1, sizeof *l);
    size_t cap = 0;
    for (struct dirent *e; l && (e = readdir(d));) {
        if (l->n == cap) {
            cap = cap ? 2 * cap : 16;
            char **nn = realloc(l->names, cap * sizeof *nn);
            if (!nn)
                break;
            l->names = nn;
        }
        l->names[l->n] = strdup(e->d_name);
        if (l->names[l->n])
            l->n++;
    }
    closedir(d);
    if (!l)
        return (int32_t)PSP_EMFILE;
    qsort(l->names, l->n, sizeof *l->names, cmp);
    int fd = new_fd(m);
    if (fd < 0) {
        for (size_t i = 0; i < l->n; i++)
            free(l->names[i]);
        free(l->names);
        free(l);
        return (int32_t)PSP_EMFILE;
    }
    m->files[fd - FIRST_FD].dir = l;
    snprintf(m->files[fd - FIRST_FD].path, sizeof m->files[0].path, "%s", h);
    return fd;
}

static void put_time(uint8_t *p, time_t t)
{
    struct tm tm;
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    uint16_t v[] = {(uint16_t)(tm.tm_year + 1900), (uint16_t)(tm.tm_mon + 1), (uint16_t)tm.tm_mday,
                    (uint16_t)tm.tm_hour, (uint16_t)tm.tm_min, (uint16_t)tm.tm_sec};
    memcpy(p, v, sizeof v);
    memset(p + 12, 0, 4);
}

/** @brief Writes a SceIoStat (88 bytes) for the host file h at guest va. */
static bool put_stat(rl_psp *m, const char *h, uint32_t va)
{
    struct stat st;
    if (stat(h, &st) != 0)
        return false;
    uint8_t *p = rl_psp_ptr(m, va, 88);
    if (!p)
        return true;
    memset(p, 0, 88);
    bool dir = S_ISDIR(st.st_mode);
    uint32_t mode = (dir ? 0x1000u : 0x2000u) | 0x1FFu, attr = dir ? 0x10u : 0x20u;
    int64_t size = dir ? 0 : (int64_t)st.st_size;
    memcpy(p, &mode, 4);
    memcpy(p + 4, &attr, 4);
    memcpy(p + 8, &size, 8);
    put_time(p + 16, st.st_ctime);
    put_time(p + 32, st.st_atime);
    put_time(p + 48, st.st_mtime);
    return true;
}

static int32_t io_dread(rl_psp *m, rl_psp_file *f, uint32_t va)
{
    listing *l = f->dir;
    if (!l)
        return (int32_t)PSP_EBADF;
    if (l->next >= l->n)
        return 0;
    const char *name = l->names[l->next++];
    char h[1100];
    snprintf(h, sizeof h, "%s/%s", f->path, name);
    uint8_t *p = rl_psp_ptr(m, va, 88 + 256);
    if (!p)
        return (int32_t)PSP_ILLEGAL_ADDR;
    put_stat(m, h, va);
    memset(p + 88, 0, 256);
    snprintf((char *)p + 88, 256, "%s", name);
    return 1;
}

static void close_file(rl_psp_file *f)
{
    if (f->f)
        fclose(f->f);
    listing *l = f->dir;
    if (l) {
        for (size_t i = 0; i < l->n; i++)
            free(l->names[i]);
        free(l->names);
        free(l);
    }
    memset(f, 0, sizeof *f);
}

static int32_t emulator_devctl(rl_psp *m, rl_ctx *c)
{
    uint32_t cmd = rl_psp_arg(c, 1), in = rl_psp_arg(c, 2), inlen = rl_psp_arg(c, 3), out = rl_psp_arg(c, 4);
    switch (cmd) {
    case 1:
        if (out)
            rl_psp_wr32(m, out, 0);
        return 0;
    case 2: {
        uint8_t *p = rl_psp_ptr(m, in, inlen);
        if (p && inlen)
            m->sink(m->sink_user, 1, p, inlen);
        return 0;
    }
    case 3:
    case 0x10:
    case 0x20:
        return 0;
    default:
        return (int32_t)PSP_EINVAL;
    }
}

#define RET(v)                                                                                                         \
    do {                                                                                                               \
        rl_psp_ret(c, (uint32_t)(v));                                                                                  \
        return true;                                                                                                   \
    } while (0)

bool rl_psp_io_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc)
{
    *rc = 0;
    uint32_t a0 = rl_psp_arg(c, 0), a1 = rl_psp_arg(c, 1), a2 = rl_psp_arg(c, 2);
    switch (id) {
    case RL_PSP_HLE_IO_WRITE: {
        uint8_t *p = rl_psp_ptr(m, a1, a2);
        if (a2 && !p)
            RET(PSP_ILLEGAL_ADDR);
        if (a0 == 1 || a0 == 2) {
            if (a2)
                m->sink(m->sink_user, (int)a0, p, a2);
            RET(a2);
        }
        rl_psp_file *f = file(m, a0);
        if (!f || !f->f)
            RET(PSP_EBADF);
        size_t n = a2 ? fwrite(p, 1, a2, f->f) : 0;
        fflush(f->f);
        RET(n);
    }
    case RL_PSP_HLE_IO_READ: {
        if (a0 == 0)
            RET(0);
        rl_psp_file *f = file(m, a0);
        if (!f || !f->f)
            RET(PSP_EBADF);
        uint8_t *p = rl_psp_ptr(m, a1, a2);
        if (a2 && !p)
            RET(PSP_ILLEGAL_ADDR);
        RET(a2 ? fread(p, 1, a2, f->f) : 0);
    }
    case RL_PSP_HLE_IO_OPEN:
        RET(io_open(m, c));
    case RL_PSP_HLE_IO_CLOSE:
    case RL_PSP_HLE_IO_DCLOSE: {
        rl_psp_file *f = file(m, a0);
        if (!f || (id == RL_PSP_HLE_IO_DCLOSE) != (f->dir != NULL))
            RET(PSP_EBADF);
        close_file(f);
        RET(0);
    }
    case RL_PSP_HLE_IO_LSEEK:
    case RL_PSP_HLE_IO_LSEEK32: {
        rl_psp_file *f = file(m, a0);
        bool wide = id == RL_PSP_HLE_IO_LSEEK;
        int64_t off = wide ? (int64_t)((uint64_t)a2 | (uint64_t)rl_psp_arg(c, 3) << 32) : (int32_t)a1;
        uint32_t whence = wide ? rl_psp_arg(c, 4) : a2;
        if (!f || !f->f) {
            c->r[3] = wide ? 0xFFFFFFFFu : c->r[3];
            RET(PSP_EBADF);
        }
        if (whence > 2 || fseeko(f->f, (off_t)off, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END) != 0) {
            c->r[3] = wide ? 0xFFFFFFFFu : c->r[3];
            RET(PSP_EINVAL);
        }
        int64_t pos = (int64_t)ftello(f->f);
        if (wide)
            c->r[3] = (uint32_t)((uint64_t)pos >> 32);
        RET(pos);
    }
    case RL_PSP_HLE_IO_DOPEN:
        RET(io_dopen(m, c));
    case RL_PSP_HLE_IO_DREAD: {
        rl_psp_file *f = file(m, a0);
        if (!f)
            RET(PSP_EBADF);
        RET(io_dread(m, f, a1));
    }
    case RL_PSP_HLE_IO_GETSTAT: {
        char g[512], h[600];
        if (!rl_psp_str(m, a0, g, sizeof g))
            RET(PSP_ILLEGAL_ADDR);
        if (!host_path(m, g, h, sizeof h))
            RET(PSP_ENODEV);
        RET(put_stat(m, h, a1) ? 0 : PSP_ENOENT);
    }
    case RL_PSP_HLE_IO_REMOVE:
    case RL_PSP_HLE_IO_RMDIR:
    case RL_PSP_HLE_IO_MKDIR: {
        char g[512], h[600];
        if (!rl_psp_str(m, a0, g, sizeof g))
            RET(PSP_ILLEGAL_ADDR);
        if (!host_path(m, g, h, sizeof h))
            RET(PSP_ENODEV);
        int r;
        if (id == RL_PSP_HLE_IO_REMOVE)
            r = remove(h);
        else if (id == RL_PSP_HLE_IO_RMDIR)
            r = rmdir(h);
        else
#if defined(_WIN32)
            r = mkdir(h);
#else
            r = mkdir(h, 0777);
#endif
        RET(r == 0 ? 0 : err_of(errno));
    }
    case RL_PSP_HLE_IO_CHDIR: {
        char g[512], h[600];
        if (!rl_psp_str(m, a0, g, sizeof g))
            RET(PSP_ILLEGAL_ADDR);
        if (!host_path(m, g, h, sizeof h))
            RET(PSP_ENODEV);
        snprintf(m->cwd, sizeof m->cwd, "%s", g);
        RET(0);
    }
    case RL_PSP_HLE_IO_DEVCTL: {
        char dev[32];
        rl_psp_str(m, a0, dev, sizeof dev);
        if (!strcmp(dev, "emulator:") || !strcmp(dev, "kemulator:"))
            RET(emulator_devctl(m, c));
        RET(PSP_ENODEV);
    }
    case RL_PSP_HLE_IO_IOCTL:
        RET(PSP_EINVAL);
    default:
        return false;
    }
}
