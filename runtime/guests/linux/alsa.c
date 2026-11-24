/**
 * @file alsa.c
 * @brief The ALSA kernel ioctls of /dev/snd/pcmC*, /dev/snd/controlC* for an
 * i386 guest on a 64-bit Linux host, translated the way the kernel's compat
 * layer (sound/core/pcm_compat.c, control_compat.c) does: the guest's
 * libasound is lifted i386 code that passes the i386 layouts, in which `long`
 * and pointers are 4 bytes, and the host kernel wants its own x86-64 layouts.
 *
 * A table gives every request (type 'A' for PCM, 'U' for control, and the
 * request number) the layouts on both sides; a request whose layouts are the
 * same on both (no `long`, no pointer) passes through. The other requests
 * copy field by field, widening `long` (signed or unsigned), turning guest
 * pointers into host pointers into the guest window, and widening the
 * integer values of a control by its element type.
 *
 * Not translated (they fail with ENOTTY, and libasound falls back): the
 * variants with 32-bit time structures (a libasound built with a 32-bit
 * time_t), SNDRV_PCM_IOCTL_WRITEN_FRAMES and READN_FRAMES (a pointer array of
 * unknown length), and mmap of the PCM's status, control and data pages.
 */
#include "linux_priv.h"

#include <string.h>

#if defined(__linux__) && __has_include(<sound/asound.h>)
#include <sound/asound.h>
#include <sys/ioctl.h>
#define LX_HAVE_ALSA 1
#endif

#include "alsa.h"

#ifdef LX_HAVE_ALSA

/** @brief One field copy between the guest layout and the host layout. */
typedef struct field {
    uint16_t g, h;
    /** @brief Bytes in the guest and in the host (4 and 8 for a long or a pointer). */
    uint16_t gn, hn;
    /** @brief 0 plain bytes, 1 signed long, 2 unsigned long, 3 pointer into the guest window. */
    uint8_t kind;
} field;

#define PLAIN(g, h, n) { g, h, n, n, 0 }
#define SLONG(g, h) { g, h, 4, 8, 1 }
#define ULONG(g, h) { g, h, 4, 8, 2 }
#define PTR(g, h) { g, h, 4, 8, 3 }

typedef struct layout {
    uint16_t gsize, hsize;
    const field *f;
    unsigned nf;
} layout;

static const field sw_params_f[] = {
    PLAIN(0, 0, 12), ULONG(12, 16), ULONG(16, 24), ULONG(20, 32), ULONG(24, 40),
    ULONG(28, 48), ULONG(32, 56), ULONG(36, 64), PLAIN(40, 72, 8), PLAIN(48, 80, 56),
};
static const field status_f[] = {
    PLAIN(0, 0, 4), PLAIN(8, 8, 16), PLAIN(24, 24, 16), ULONG(40, 40), ULONG(44, 48), SLONG(48, 56),
    ULONG(52, 64), ULONG(56, 72), ULONG(60, 80), PLAIN(64, 88, 8), PLAIN(72, 96, 16),
    PLAIN(88, 112, 16), PLAIN(104, 128, 4), PLAIN(108, 132, 20),
};
static const field hw_params_f[] = { PLAIN(0, 0, 536), ULONG(536, 536), PLAIN(556, 560, 48) };
static const field channel_info_f[] = { PLAIN(0, 0, 4), SLONG(4, 8), PLAIN(8, 16, 8) };
static const field xferi_f[] = { SLONG(0, 0), PTR(4, 8), ULONG(8, 16) };
static const field elem_list_f[] = { PLAIN(0, 0, 16), PTR(16, 16), PLAIN(20, 24, 50) };
static const field long_f[] = { SLONG(0, 0) };
static const field ulong_f[] = { ULONG(0, 0) };

#define LAYOUT(gs, hs, tbl) { gs, hs, tbl, sizeof tbl / sizeof *tbl }

static const layout L_SW = LAYOUT(104, 136, sw_params_f);
static const layout L_STATUS = LAYOUT(128, 152, status_f);
static const layout L_HW = LAYOUT(604, 608, hw_params_f);
static const layout L_CHAN = LAYOUT(16, 24, channel_info_f);
static const layout L_XFER = LAYOUT(12, 24, xferi_f);
static const layout L_ELIST = LAYOUT(72, 80, elem_list_f);
static const layout L_SLONG = LAYOUT(4, 8, long_f);
static const layout L_ULONG = LAYOUT(4, 8, ulong_f);

/** @brief How a request is handled. */
enum mode { PASS, TRANSLATE, ELEM_INFO, ELEM_VALUE, TLV };

typedef struct entry {
    uint8_t type, nr, dir;
    uint16_t size;
    uint8_t mode;
    const layout *l;
} entry;

#define IOC_R 2u
#define IOC_W 1u

/** @brief The requests and the size of the guest's argument. A passthrough has the same size on both sides. */
static const entry table[] = {
    { 'A', 0x00, IOC_R, 4, PASS, 0 },
    { 'A', 0x01, IOC_R, 288, PASS, 0 },
    { 'A', 0x02, IOC_W, 4, PASS, 0 },
    { 'A', 0x03, IOC_W, 4, PASS, 0 },
    { 'A', 0x04, IOC_W, 4, PASS, 0 },
    { 'A', 0x10, IOC_R | IOC_W, 604, TRANSLATE, &L_HW },
    { 'A', 0x11, IOC_R | IOC_W, 604, TRANSLATE, &L_HW },
    { 'A', 0x12, 0, 0, PASS, 0 },
    { 'A', 0x13, IOC_R | IOC_W, 104, TRANSLATE, &L_SW },
    { 'A', 0x20, IOC_R, 128, TRANSLATE, &L_STATUS },
    { 'A', 0x21, IOC_R, 4, TRANSLATE, &L_SLONG },
    { 'A', 0x22, 0, 0, PASS, 0 },
    { 'A', 0x23, IOC_R | IOC_W, 136, PASS, 0 },
    { 'A', 0x24, IOC_R | IOC_W, 128, TRANSLATE, &L_STATUS },
    { 'A', 0x32, IOC_R, 16, TRANSLATE, &L_CHAN },
    { 'A', 0x40, 0, 0, PASS, 0 },
    { 'A', 0x41, 0, 0, PASS, 0 },
    { 'A', 0x42, 0, 0, PASS, 0 },
    { 'A', 0x43, 0, 0, PASS, 0 },
    { 'A', 0x44, 0, 0, PASS, 0 },
    { 'A', 0x45, IOC_W, 4, PASS, 0 },
    { 'A', 0x46, IOC_W, 4, TRANSLATE, &L_ULONG },
    { 'A', 0x47, 0, 0, PASS, 0 },
    { 'A', 0x48, 0, 0, PASS, 0 },
    { 'A', 0x49, IOC_W, 4, TRANSLATE, &L_ULONG },
    { 'A', 0x50, IOC_W, 12, TRANSLATE, &L_XFER },
    { 'A', 0x51, IOC_R, 12, TRANSLATE, &L_XFER },
    { 'A', 0x60, IOC_W, 4, PASS, 0 },
    { 'A', 0x61, 0, 0, PASS, 0 },
    { 'U', 0x00, IOC_R, 4, PASS, 0 },
    { 'U', 0x01, IOC_R, 376, PASS, 0 },
    { 'U', 0x10, IOC_R | IOC_W, 72, TRANSLATE, &L_ELIST },
    { 'U', 0x11, IOC_R | IOC_W, 272, ELEM_INFO, 0 },
    { 'U', 0x12, IOC_R | IOC_W, 708, ELEM_VALUE, 0 },
    { 'U', 0x13, IOC_R | IOC_W, 708, ELEM_VALUE, 0 },
    { 'U', 0x14, IOC_W, 64, PASS, 0 },
    { 'U', 0x15, IOC_W, 64, PASS, 0 },
    { 'U', 0x16, IOC_R | IOC_W, 4, PASS, 0 },
    { 'U', 0x17, IOC_R | IOC_W, 272, ELEM_INFO, 0 },
    { 'U', 0x18, IOC_R | IOC_W, 272, ELEM_INFO, 0 },
    { 'U', 0x19, IOC_R | IOC_W, 64, PASS, 0 },
    { 'U', 0x1a, IOC_R | IOC_W, 8, TLV, 0 },
    { 'U', 0x1b, IOC_R | IOC_W, 8, TLV, 0 },
    { 'U', 0x1c, IOC_R | IOC_W, 8, TLV, 0 },
    { 'U', 0x20, IOC_R | IOC_W, 4, PASS, 0 },
    { 'U', 0x21, IOC_R, 220, PASS, 0 },
    { 'U', 0x30, IOC_R, 4, PASS, 0 },
    { 'U', 0x31, IOC_R | IOC_W, 288, PASS, 0 },
    { 'U', 0x32, IOC_W, 4, PASS, 0 },
    { 'U', 0x40, IOC_R | IOC_W, 4, PASS, 0 },
    { 'U', 0x41, IOC_R | IOC_W, 268, PASS, 0 },
    { 'U', 0x42, IOC_W, 4, PASS, 0 },
    { 'U', 0xd0, IOC_R | IOC_W, 4, PASS, 0 },
    { 'U', 0xd1, IOC_R, 4, PASS, 0 },
};

static uint64_t rd(const uint8_t *p, unsigned n, bool sign)
{
    if (n == 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        return v;
    }
    uint32_t v;
    memcpy(&v, p, 4);
    return sign ? (uint64_t)(int64_t)(int32_t)v : v;
}

static void wr(uint8_t *p, unsigned n, uint64_t v) { memcpy(p, &v, n); }

/** @brief Guest layout to host layout. */
static void to_host(const layout *l, const uint8_t *g, uint8_t *h, uint8_t *mem)
{
    memset(h, 0, l->hsize);
    for (unsigned i = 0; i < l->nf; i++) {
        const field *f = &l->f[i];
        if (f->kind == 0) {
            memcpy(h + f->h, g + f->g, f->gn);
        } else if (f->kind == 3) {
            uint32_t a;
            memcpy(&a, g + f->g, 4);
            wr(h + f->h, 8, a ? (uint64_t)(uintptr_t)(mem + a) : 0);
        } else {
            wr(h + f->h, 8, rd(g + f->g, 4, f->kind == 1));
        }
    }
}

/** @brief Host layout back to guest layout (a pointer field keeps what the guest passed). */
static void to_guest(const layout *l, const uint8_t *h, uint8_t *g)
{
    for (unsigned i = 0; i < l->nf; i++) {
        const field *f = &l->f[i];
        if (f->kind == 0)
            memcpy(g + f->g, h + f->h, f->gn);
        else if (f->kind != 3)
            wr(g + f->g, 4, rd(h + f->h, 8, false));
    }
}

/** @brief The host request number for entry e. */
static unsigned long host_req(const entry *e, unsigned hsize)
{
    return ((unsigned long)e->dir << 30) | ((unsigned long)hsize << 16) | ((unsigned long)e->type << 8) | e->nr;
}

static const entry *find(uint32_t req)
{
    unsigned type = (req >> 8) & 0xff, nr = req & 0xff, dir = req >> 30, size = (req >> 16) & 0x3fff;
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++) {
        const entry *e = &table[i];
        if (e->type == type && e->nr == nr && e->dir == dir && e->size == size)
            return e;
    }
    return NULL;
}

/** @brief Control element types of the kernel's SNDRV_CTL_ELEM_TYPE_*. */
enum { ELEM_INTEGER = 2 };

static int64_t do_info(lx_alsa_host_ioctl *io, void *ctx, const entry *e, uint8_t *gbuf)
{
    uint8_t h[272];
    memcpy(h, gbuf, 272);
    uint32_t type;
    memcpy(&type, gbuf + 64, 4);
    if (type == ELEM_INTEGER && e->nr >= 0x17) {
        for (int i = 0; i < 3; i++)
            wr(h + 80 + 8 * i, 8, rd(gbuf + 80 + 4 * i, 4, true));
    }
    int64_t rc = io(ctx, host_req(e, 272), h);
    if (rc < 0)
        return rc;
    memcpy(&type, h + 64, 4);
    memcpy(gbuf, h, 272);
    if (type == ELEM_INTEGER)
        for (int i = 0; i < 3; i++)
            wr(gbuf + 80 + 4 * i, 4, rd(h + 80 + 8 * i, 8, true));
    return rc;
}

/** @brief The element type of the control element id, asked of the host with ELEM_INFO. */
static int64_t elem_type(lx_alsa_host_ioctl *io, void *ctx, const uint8_t *id, uint32_t *type, uint32_t *count)
{
    uint8_t info[272];
    memset(info, 0, sizeof info);
    memcpy(info, id, 64);
    int64_t rc = io(ctx, (unsigned long)SNDRV_CTL_IOCTL_ELEM_INFO, info);
    if (rc < 0)
        return rc;
    memcpy(type, info + 64, 4);
    memcpy(count, info + 72, 4);
    return 0;
}

static int64_t do_value(lx_alsa_host_ioctl *io, void *ctx, const entry *e, uint8_t *gbuf)
{
    uint32_t type, count;
    int64_t rc = elem_type(io, ctx, gbuf, &type, &count);
    if (rc < 0)
        return rc;
    uint8_t h[1224];
    memset(h, 0, sizeof h);
    memcpy(h, gbuf, 68);
    if (type == ELEM_INTEGER) {
        if (count > 128)
            return -L_EINVAL;
        for (uint32_t i = 0; i < count; i++)
            wr(h + 72 + 8 * i, 8, rd(gbuf + 68 + 4 * i, 4, true));
    } else {
        memcpy(h + 72, gbuf + 68, 512);
    }
    memcpy(h + 1096, gbuf + 580, 128);
    rc = io(ctx, host_req(e, 1224), h);
    if (rc < 0)
        return rc;
    memcpy(gbuf, h, 68);
    if (type == ELEM_INTEGER)
        for (uint32_t i = 0; i < count; i++)
            wr(gbuf + 68 + 4 * i, 4, rd(h + 72 + 8 * i, 8, true));
    else
        memcpy(gbuf + 68, h + 72, 512);
    memcpy(gbuf + 580, h + 1096, 128);
    return rc;
}

int64_t lx_alsa_ioctl_with(lx_alsa_host_ioctl *io, void *ctx, uint8_t *mem, uint32_t req, uint64_t arg)
{
    const entry *e = find(req);
    if (!e)
        return -L_ENOTTY;
    if (e->size == 0 || e->mode == PASS) {
        if (e->size == 0)
            return io(ctx, host_req(e, 0), NULL);
        if (!lx_ok(arg, e->size, ((e->dir & IOC_W) ? RL_VM_R : 0) | ((e->dir & IOC_R) ? RL_VM_W : 0)))
            return -L_EFAULT;
        return io(ctx, host_req(e, e->size), mem + arg);
    }
    uint8_t g[1024], h[2048];
    if (e->mode == TLV) {
        uint32_t len;
        if (!lx_get(&len, arg + 4, 4) || len > 4096)
            return -L_EFAULT;
        uint8_t *buf = malloc(8 + (size_t)len);
        if (!buf)
            return -L_ENOMEM;
        if (!lx_get(buf, arg, 8 + (uint64_t)len)) {
            free(buf);
            return -L_EFAULT;
        }
        int64_t rc = io(ctx, host_req(e, 8), buf);
        if (rc >= 0 && !lx_put(arg, buf, 8 + (uint64_t)len))
            rc = -L_EFAULT;
        free(buf);
        return rc;
    }
    if (e->size > sizeof g || !lx_get(g, arg, e->size))
        return -L_EFAULT;
    int64_t rc;
    if (e->mode == ELEM_INFO) {
        rc = do_info(io, ctx, e, g);
    } else if (e->mode == ELEM_VALUE) {
        rc = do_value(io, ctx, e, g);
    } else {
        to_host(e->l, g, h, mem);
        rc = io(ctx, host_req(e, e->l->hsize), h);
        if (rc >= 0)
            to_guest(e->l, h, g);
    }
    if (rc < 0)
        return rc;
    if ((e->dir & IOC_R) && !lx_put(arg, g, e->size))
        return -L_EFAULT;
    return rc;
}

static int64_t host_io(void *ctx, unsigned long req, void *buf) { return hio_ioctl(*(int *)ctx, req, buf); }

int64_t lx_alsa_ioctl(int host_fd, uint8_t *mem, uint32_t req, uint64_t arg)
{
    return lx_alsa_ioctl_with(host_io, &host_fd, mem, req, arg);
}

bool lx_alsa_request(uint32_t req)
{
    unsigned t = (req >> 8) & 0xff;
    return t == 'A' || t == 'U';
}

#else

int64_t lx_alsa_ioctl_with(lx_alsa_host_ioctl *io, void *ctx, uint8_t *mem, uint32_t req, uint64_t arg)
{
    (void)io;
    (void)ctx;
    (void)mem;
    (void)req;
    (void)arg;
    return -L_ENOTTY;
}

int64_t lx_alsa_ioctl(int host_fd, uint8_t *mem, uint32_t req, uint64_t arg)
{
    (void)host_fd;
    (void)mem;
    (void)req;
    (void)arg;
    return -L_ENOTTY;
}

bool lx_alsa_request(uint32_t req)
{
    (void)req;
    return false;
}

#endif
