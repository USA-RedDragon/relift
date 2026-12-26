/**
 * @file blockdev.c
 * @brief The storage of the DSi's SD/MMC host behind one interface (rl_nds_blockdev): an image file read and written
 * in place, or a host folder presented as a FAT volume (fatdir.c), and the check that an eMMC image is a decrypted
 * NAND. relift reads only decrypted inputs: the check looks at the structure in the clear (the MBR signature, the
 * partition table and the first partition's FAT boot sector) and never tries a decryption or guesses from the data.
 *
 * Fresh C from GBATEK ("DSi SD/MMC Partition Table", "DSi SD/MMC Filesystem (FAT)").
 */
#include "nds_int.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hostio_win.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

/** @brief An image file: the descriptor and the sector count (a trailing part sector is not used). */
typedef struct image_dev {
    rl_nds_blockdev b;
    int fd;
} image_dev;

static int image_read(rl_nds_blockdev *d, uint64_t lba, uint32_t count, uint8_t *out)
{
    image_dev *f = (image_dev *)d;
    memset(out, 0, (size_t)count * 512u);
    if (lba >= d->sectors)
        return 0;
    uint64_t n = d->sectors - lba < count ? d->sectors - lba : count;
    size_t want = (size_t)n * 512u, got = 0;
    while (got < want) {
        ssize_t r = pread(f->fd, out + got, want - got, (off_t)(lba * 512u + got));
        if (r <= 0)
            return r == 0 ? 0 : -1;
        got += (size_t)r;
    }
    return 0;
}

static int image_write(rl_nds_blockdev *d, uint64_t lba, uint32_t count, const uint8_t *in)
{
    image_dev *f = (image_dev *)d;
    if (d->readonly || lba >= d->sectors)
        return -1;
    uint64_t n = d->sectors - lba < count ? d->sectors - lba : count;
    size_t want = (size_t)n * 512u, put = 0;
    while (put < want) {
        ssize_t r = pwrite(f->fd, in + put, want - put, (off_t)(lba * 512u + put));
        if (r <= 0)
            return -1;
        put += (size_t)r;
    }
    return n == count ? 0 : -1;
}

static int image_flush(rl_nds_blockdev *d) { return d->readonly || fsync(((image_dev *)d)->fd) == 0 ? 0 : -1; }

static void image_close(rl_nds_blockdev *d)
{
    image_dev *f = (image_dev *)d;
    image_flush(d);
    close(f->fd);
    free(f);
}

static void say(char *err, size_t errlen, const char *fmt, ...)
{
    if (!err || !errlen)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

/** @brief Opens an image file for reading and writing, or for reading only when the file does not allow writes. */
static rl_nds_blockdev *image_open(const char *path, char *err, size_t errlen)
{
    bool ro = false;
    int fd = open(path, O_RDWR | O_BINARY);
    if (fd < 0 && (errno == EACCES || errno == EROFS || errno == EPERM)) {
        fd = open(path, O_RDONLY | O_BINARY);
        ro = true;
    }
    if (fd < 0) {
        say(err, errlen, "cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 512) {
        say(err, errlen, "%s is not a disk image (shorter than one sector)", path);
        close(fd);
        return NULL;
    }
    image_dev *f = calloc(1, sizeof *f);
    if (!f) {
        close(fd);
        say(err, errlen, "out of memory");
        return NULL;
    }
    f->fd = fd;
    f->b = (rl_nds_blockdev){.sectors = (uint64_t)st.st_size / 512u,
                             .readonly = ro,
                             .read = image_read,
                             .write = image_write,
                             .flush = image_flush,
                             .close = image_close};
    return &f->b;
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static bool fat_type(uint8_t t) { return t == 0x01 || t == 0x04 || t == 0x06 || t == 0x0B || t == 0x0C || t == 0x0E; }

/**
 * coverage: nds/dsi sdmmc.emmc.image sdmmc.emmc.layout
 */
int rl_nds_nand_check(rl_nds_blockdev *d, char *err, size_t errlen)
{
    static const char head[] = "relift needs a decrypted NAND image";
    uint8_t mbr[512], vbr[512];
    if (!d || d->sectors < 2 || d->read(d, 0, 1, mbr) != 0) {
        say(err, errlen, "%s: the image cannot be read", head);
        return -1;
    }
    if (mbr[0x1FE] != 0x55 || mbr[0x1FF] != 0xAA) {
        say(err, errlen, "%s: no MBR signature 55AAh at offset 1FEh (found %02Xh %02Xh)", head, mbr[0x1FE], mbr[0x1FF]);
        return -1;
    }
    unsigned used = 0;
    for (unsigned i = 0; i < 4; i++) {
        const uint8_t *e = mbr + 0x1BE + 16 * i;
        uint32_t first = le32(e + 8), size = le32(e + 12);
        if (e[4] == 0 && first == 0 && size == 0)
            continue;
        if ((e[0] & 0x7F) != 0 || !fat_type(e[4])) {
            say(err, errlen, "%s: partition %u has status %02Xh and type %02Xh, not a FAT partition", head, i + 1, e[0], e[4]);
            return -1;
        }
        if (first == 0 || size == 0 || (uint64_t)first + size > d->sectors) {
            say(err, errlen, "%s: partition %u (sectors %u to %u) does not lie inside the %llu-sector disk", head, i + 1, first,
                first + size, (unsigned long long)d->sectors);
            return -1;
        }
        used++;
    }
    if (!used) {
        say(err, errlen, "%s: the partition table is empty", head);
        return -1;
    }
    uint32_t first = le32(mbr + 0x1BE + 8);
    if (mbr[0x1BE + 4] == 0 || d->read(d, first, 1, vbr) != 0) {
        say(err, errlen, "%s: the first partition's boot sector cannot be read", head);
        return -1;
    }
    unsigned spc = vbr[0x0D];
    if (vbr[0x1FE] != 0x55 || vbr[0x1FF] != 0xAA || le16(vbr + 0x0B) != 512 || !spc || (spc & (spc - 1)) || !le16(vbr + 0x0E) ||
        !vbr[0x10] || vbr[0x10] > 2 || (vbr[0x15] != 0xF8 && vbr[0x15] < 0xF0)) {
        say(err, errlen, "%s: the first partition (sector %u) has no FAT boot sector (signature, 512-byte sectors, cluster size, FAT count)",
            head, first);
        return -1;
    }
    return 0;
}

rl_nds_blockdev *rl_nds_blockdev_open(const char *path, int slot, char *err, size_t errlen)
{
    if (!path || !*path || (slot != RL_NDS_STORAGE_SD && slot != RL_NDS_STORAGE_EMMC)) {
        say(err, errlen, "no storage path");
        return NULL;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        say(err, errlen, "cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    rl_nds_blockdev *d = S_ISDIR(st.st_mode) ? nds_fatdir_open(path, slot == RL_NDS_STORAGE_EMMC, err, errlen) : image_open(path, err, errlen);
    if (d && slot == RL_NDS_STORAGE_EMMC && rl_nds_nand_check(d, err, errlen) != 0) {
        d->close(d);
        return NULL;
    }
    return d;
}
