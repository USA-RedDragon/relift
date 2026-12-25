/**
 * @file dos.c
 * @brief The HLE D: handler (os.h): files of a DOS 2.0S-compatible disk on
 * a mounted drive, through the same SIO path as SIOV. The layout is DOS
 * 2's public one (Atari DOS 2.0S manual, De Re Atari chapter 9, Mapping
 * the Atari): the VTOC at sector 360 (bitmap from byte 10, a set bit is a
 * free sector), the directory in sectors 361-368 (eight 16-byte entries:
 * flags, sector count, first sector, name, extension), data sectors ending
 * in three bytes (file number and the next sector's high bits, its low
 * byte, the bytes used). OPEN reads (4), the directory (6), writes (8) and
 * appends (9); GET and PUT; CLOSE; STATUS; and the XIO commands RENAME
 * (32), ERASE (33), LOCK (35), UNLOCK (36), POINT (37) and NOTE (38).
 * Update mode (12) and FORMAT (254) answer "not implemented".
 */
#include "os_int.h"

#define VTOC 360u
#define DIR_FIRST 361u
#define DIR_SECTORS 8u
#define F_INUSE 0x40u
#define F_DOS2 0x02u
#define F_OUTPUT 0x01u
#define F_LOCKED 0x20u
#define F_DELETED 0x80u

/** @brief The disk the call works on. */
typedef struct dsk {
    os_run *r;
    uint8_t unit;
    const rl_a8_disk *d;
    int *pend;
} dsk;

static uint16_t sector_size(const dsk *k, uint16_t sector) { return sector <= 3u ? 128u : k->d->sector_size; }

static uint16_t data_len(const dsk *k) { return (uint16_t)(k->d->sector_size - 3u); }

static uint8_t sector_io(dsk *k, uint16_t sector, uint8_t *buf, bool write)
{
    uint16_t n = sector_size(k, sector);
    uint8_t st = os_sio_xfer(k->r, (uint8_t)(0x30u + k->unit), write ? 0x57 : 0x52, sector, buf, n, write, k->pend);
    return *k->pend != RL_OK ? ST_DEVERR : st;
}

/** @brief Splits "Dn:NAME.EXT" at addr into the 11-character directory form, '?' for wildcard positions. */
static bool parse_name(os_run *r, uint16_t addr, char out[11])
{
    memset(out, ' ', 11);
    uint16_t a = addr;
    unsigned guard = 0;
    while (rd(r, a) != ':' && guard++ < 4)
        a++;
    if (rd(r, a) != ':')
        return false;
    a++;
    unsigned i = 0, lim = 8;
    for (unsigned n = 0; n < 16; n++, a++) {
        uint8_t ch = rd(r, a);
        if (ch == '.') {
            i = 8;
            lim = 11;
            continue;
        }
        if (ch == '*') {
            while (i < lim)
                out[i++] = '?';
            continue;
        }
        bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '?';
        if (!ok)
            break;
        if (i < lim)
            out[i++] = (char)ch;
    }
    return true;
}

static bool match(const char *pat, const uint8_t *name)
{
    for (unsigned i = 0; i < 11; i++)
        if (pat[i] != '?' && (uint8_t)pat[i] != name[i])
            return false;
    return true;
}

static bool wild(const char *pat) { return memchr(pat, '?', 11) != NULL; }

/** @brief Finds the first entry from slot from matching pat: its slot, or -1; reads its directory sector into sec. */
static int find(dsk *k, const char *pat, unsigned from, uint8_t sec[256], uint8_t *st)
{
    *st = ST_OK;
    for (unsigned s = from; s < 64; s++) {
        if (s == from || s % 8u == 0) {
            *st = sector_io(k, (uint16_t)(DIR_FIRST + s / 8u), sec, false);
            if (*st != ST_OK)
                return -1;
        }
        const uint8_t *e = sec + 16u * (s % 8u);
        if (e[0] == 0)
            return -1;
        if ((e[0] & F_INUSE) && !(e[0] & F_DELETED) && match(pat, e + 5))
            return (int)s;
    }
    return -1;
}

static bool vtoc_free(const uint8_t *v, uint16_t s) { return (v[10u + s / 8u] >> (7u - s % 8u)) & 1u; }

static void vtoc_set(uint8_t *v, uint16_t s, bool free)
{
    uint8_t bit = (uint8_t)(0x80u >> (s % 8u));
    uint16_t count = (uint16_t)(v[3] | v[4] << 8);
    if (free && !vtoc_free(v, s)) {
        v[10u + s / 8u] |= bit;
        count++;
    } else if (!free && vtoc_free(v, s)) {
        v[10u + s / 8u] &= (uint8_t)~bit;
        count--;
    }
    v[3] = (uint8_t)count;
    v[4] = (uint8_t)(count >> 8);
}

static uint16_t next_of(const dsk *k, const uint8_t *buf)
{
    uint16_t n = data_len(k);
    return (uint16_t)((buf[n] & 3u) << 8 | buf[n + 1u]);
}

/** @brief Frees the sectors of the file starting at first. */
static uint8_t free_chain(dsk *k, uint16_t first)
{
    uint8_t v[256], b[256];
    uint8_t st = sector_io(k, VTOC, v, false);
    for (uint16_t s = first, n = 0; st == ST_OK && s && n < 1024; n++) {
        st = sector_io(k, s, b, false);
        if (st != ST_OK)
            break;
        vtoc_set(v, s, true);
        s = next_of(k, b);
    }
    return st == ST_OK ? sector_io(k, VTOC, v, true) : st;
}

static uint16_t allocate(dsk *k, uint8_t *st)
{
    uint8_t v[256];
    *st = sector_io(k, VTOC, v, false);
    if (*st != ST_OK)
        return 0;
    uint16_t total = (uint16_t)(v[1] | v[2] << 8);
    uint16_t limit = (uint16_t)(total + 13u < k->d->sectors ? total + 13u : k->d->sectors);
    for (uint16_t s = 4; s <= limit && s < 720u + 300u; s++) {
        if (s >= VTOC && s < DIR_FIRST + DIR_SECTORS)
            continue;
        if (vtoc_free(v, s)) {
            vtoc_set(v, s, false);
            *st = sector_io(k, VTOC, v, true);
            return *st == ST_OK ? s : 0;
        }
    }
    *st = ST_FULL;
    return 0;
}

static uint8_t write_entry(dsk *k, unsigned slot, uint8_t flags, uint16_t count, uint16_t first, const char *name)
{
    uint8_t sec[256];
    uint16_t at = (uint16_t)(DIR_FIRST + slot / 8u);
    uint8_t st = sector_io(k, at, sec, false);
    if (st != ST_OK)
        return st;
    uint8_t *e = sec + 16u * (slot % 8u);
    e[0] = flags;
    e[1] = (uint8_t)count;
    e[2] = (uint8_t)(count >> 8);
    e[3] = (uint8_t)first;
    e[4] = (uint8_t)(first >> 8);
    if (name)
        memcpy(e + 5, name, 11);
    return sector_io(k, at, sec, true);
}

/** @brief Writes the open file's current sector with its link and byte count. */
static uint8_t flush(dsk *k, rl_a8_os_file *f, uint16_t next)
{
    uint16_t n = data_len(k);
    f->buf[n] = (uint8_t)(f->fileno << 2 | (next >> 8 & 3u));
    f->buf[n + 1u] = (uint8_t)next;
    f->buf[n + 2u] = (uint8_t)f->pos;
    f->dirty = false;
    return sector_io(k, f->sector, f->buf, true);
}

static uint8_t load(dsk *k, rl_a8_os_file *f, uint16_t sector)
{
    uint8_t st = sector_io(k, sector, f->buf, false);
    if (st != ST_OK)
        return st;
    if ((f->buf[data_len(k)] >> 2) != f->fileno)
        return ST_FILENUM;
    f->sector = sector;
    f->pos = 0;
    f->len = f->buf[data_len(k) + 2u];
    return ST_OK;
}

static void dir_line(rl_a8_os_file *f, const uint8_t *e)
{
    uint16_t n = (uint16_t)(e[1] | e[2] << 8);
    uint8_t *l = f->line;
    l[0] = (e[0] & F_LOCKED) ? '*' : ' ';
    l[1] = ' ';
    memcpy(l + 2, e + 5, 11);
    l[13] = ' ';
    l[14] = (uint8_t)('0' + n / 100u % 10u);
    l[15] = (uint8_t)('0' + n / 10u % 10u);
    l[16] = (uint8_t)('0' + n % 10u);
    l[17] = 0x9B;
    f->line_len = 18;
    f->line_pos = 0;
}

static uint8_t dir_next_line(dsk *k, rl_a8_os_file *f)
{
    uint8_t sec[256], st = ST_OK;
    if (f->dir_free) {
        f->dir_done = true;
        return ST_EOF;
    }
    int s = f->dir_next < 64 ? find(k, f->pattern, f->dir_next, sec, &st) : -1;
    if (st != ST_OK)
        return st;
    if (s >= 0) {
        dir_line(f, sec + 16u * ((unsigned)s % 8u));
        f->dir_next = (uint8_t)(s + 1);
        return ST_OK;
    }
    st = sector_io(k, VTOC, sec, false);
    if (st != ST_OK)
        return st;
    uint16_t n = (uint16_t)(sec[3] | sec[4] << 8);
    uint8_t *l = f->line;
    l[0] = (uint8_t)('0' + n / 100u % 10u);
    l[1] = (uint8_t)('0' + n / 10u % 10u);
    l[2] = (uint8_t)('0' + n % 10u);
    memcpy(l + 3, " FREE SECTORS", 13);
    l[16] = 0x9B;
    f->line_len = 17;
    f->line_pos = 0;
    f->dir_free = true;
    return ST_OK;
}

static uint8_t open_file(dsk *k, rl_a8_os_file *f, uint8_t mode, const char *name)
{
    uint8_t sec[256], st;
    memset(f, 0, sizeof *f);
    f->mode = mode;
    f->unit = k->unit;
    if (mode == 6) {
/// coverage: a8/os dos:open.dir
        memcpy(f->pattern, name, 11);
        return dir_next_line(k, f);
    }
    int slot = find(k, name, 0, sec, &st);
    if (st != ST_OK)
        return st;
    if (mode == 4 || mode == 9) {
/// coverage: a8/os dos:open.read dos:open.append
        if (slot < 0)
            return ST_NOTFOUND;
        const uint8_t *e = sec + 16u * ((unsigned)slot % 8u);
        if (mode == 9 && (e[0] & F_LOCKED))
            return ST_LOCKED;
        f->fileno = (uint8_t)slot;
        f->slot = (uint8_t)slot;
        f->first = (uint16_t)(e[3] | e[4] << 8);
        f->sectors = (uint16_t)(e[1] | e[2] << 8);
        memcpy(f->pattern, e + 5, 11);
        if (!f->first) {
            f->eof = true;
            return ST_OK;
        }
        st = load(k, f, f->first);
        if (mode == 4 || st != ST_OK)
            return st;
        while (next_of(k, f->buf)) {
            st = load(k, f, next_of(k, f->buf));
            if (st != ST_OK)
                return st;
        }
        f->pos = f->len;
        return ST_OK;
    }
    if (mode != 8)
        return ST_NOTIMPL;
/// coverage: a8/os dos:open.write
    if (wild(name))
        return ST_NAME;
    if (slot >= 0) {
        const uint8_t *e = sec + 16u * ((unsigned)slot % 8u);
        if (e[0] & F_LOCKED)
            return ST_LOCKED;
        st = free_chain(k, (uint16_t)(e[3] | e[4] << 8));
        if (st != ST_OK)
            return st;
    } else {
        for (unsigned s = 0; s < 64 && slot < 0; s++) {
            if (s % 8u == 0) {
                st = sector_io(k, (uint16_t)(DIR_FIRST + s / 8u), sec, false);
                if (st != ST_OK)
                    return st;
            }
            uint8_t fl = sec[16u * (s % 8u)];
            if (fl == 0 || (fl & F_DELETED))
                slot = (int)s;
        }
        if (slot < 0)
            return ST_FILES;
    }
    uint16_t first = allocate(k, &st);
    if (!first)
        return st;
    f->fileno = (uint8_t)slot;
    f->slot = (uint8_t)slot;
    f->first = first;
    f->sector = first;
    f->sectors = 1;
    memcpy(f->pattern, name, 11);
    memset(f->buf, 0, sizeof f->buf);
    f->dirty = true;
    return write_entry(k, (unsigned)slot, F_INUSE | F_DOS2 | F_OUTPUT, 1, first, name);
}

static uint8_t get_byte(dsk *k, rl_a8_os_file *f, uint8_t *out)
{
/// coverage: a8/os dos:get
    if (f->mode == 6) {
        if (f->dir_done)
            return ST_EOF;
        if (f->line_pos >= f->line_len) {
            uint8_t st = dir_next_line(k, f);
            if (st != ST_OK)
                return st;
        }
        *out = f->line[f->line_pos++];
        return ST_OK;
    }
    if (!(f->mode & 4u))
        return ST_WRONLY;
    for (;;) {
        if (f->eof)
            return ST_EOF;
        if (f->pos < f->len) {
            *out = f->buf[f->pos++];
            return ST_OK;
        }
        uint16_t next = next_of(k, f->buf);
        if (!next) {
            f->eof = true;
            continue;
        }
        uint8_t st = load(k, f, next);
        if (st != ST_OK)
            return st;
    }
}

static uint8_t put_byte(dsk *k, rl_a8_os_file *f, uint8_t v)
{
/// coverage: a8/os dos:put
    if (!(f->mode & 8u))
        return ST_RDONLY;
    if (f->pos >= data_len(k)) {
        uint8_t st;
        uint16_t next = allocate(k, &st);
        if (!next)
            return st;
        st = flush(k, f, next);
        if (st != ST_OK)
            return st;
        memset(f->buf, 0, sizeof f->buf);
        f->sector = next;
        f->pos = 0;
        f->sectors++;
    }
    f->buf[f->pos++] = v;
    f->dirty = true;
    return ST_OK;
}

static uint8_t close_file(dsk *k, rl_a8_os_file *f)
{
/// coverage: a8/os dos:close
    uint8_t st = ST_OK;
    if (f->mode & 8u) {
        st = flush(k, f, 0);
        if (st == ST_OK)
            st = write_entry(k, f->slot, F_INUSE | F_DOS2, f->sectors, f->first, NULL);
    }
    memset(f, 0, sizeof *f);
    return st;
}

/** @brief The XIO commands on the file named at ICBAL (or on the open file for NOTE and POINT). */
static uint8_t special(dsk *k, rl_a8_os_file *f, uint8_t cmd, uint8_t x)
{
    os_run *r = k->r;
    uint16_t iocb = (uint16_t)(V_IOCB + x);
    if (cmd == 38) {
/// coverage: a8/os dos:xio.38
        if (!f->mode)
            return ST_NOTOPEN;
        wrw(r, (uint16_t)(iocb + 12u), f->sector);
        wr(r, (uint16_t)(iocb + 14u), (uint8_t)f->pos);
        return ST_OK;
    }
    if (cmd == 37) {
/// coverage: a8/os dos:xio.37
        if (!f->mode)
            return ST_NOTOPEN;
        uint16_t s = rdw(r, (uint16_t)(iocb + 12u));
        uint8_t pos = rd(r, (uint16_t)(iocb + 14u));
        uint8_t st = load(k, f, s);
        if (st != ST_OK)
            return st == ST_FILENUM ? ST_POINT : st;
        if (pos > f->len)
            return ST_POINT;
        f->pos = pos;
        f->eof = false;
        return ST_OK;
    }
    char name[11];
    if (!parse_name(r, rdw(r, Z_ICBALZ), name))
        return ST_NAME;
    uint8_t sec[256], st;
    int slot = find(k, name, 0, sec, &st);
    if (st != ST_OK)
        return st;
    if (slot < 0)
        return ST_NOTFOUND;
    switch (cmd) {
    case 32: {
/// coverage: a8/os dos:xio.32
        uint16_t a = rdw(r, Z_ICBALZ);
        unsigned guard = 0;
        while (rd(r, a) != ',' && guard++ < 32)
            a++;
        char to[11];
        uint8_t keep = rd(r, a);
        wr(r, a, ':');
        bool ok = parse_name(r, a, to);
        wr(r, a, keep);
        if (!ok || keep != ',')
            return ST_NAME;
        for (int s = slot; s >= 0; s = find(k, name, (unsigned)s + 1u, sec, &st)) {
            uint8_t *e = sec + 16u * ((unsigned)s % 8u);
            if (e[0] & F_LOCKED)
                return ST_LOCKED;
            for (unsigned i = 0; i < 11; i++)
                if (to[i] != '?')
                    e[5 + i] = (uint8_t)to[i];
            st = sector_io(k, (uint16_t)(DIR_FIRST + (unsigned)s / 8u), sec, true);
            if (st != ST_OK)
                return st;
        }
        return st;
    }
    case 33:
/// coverage: a8/os dos:xio.33
        for (int s = slot; s >= 0; s = find(k, name, (unsigned)s + 1u, sec, &st)) {
            uint8_t *e = sec + 16u * ((unsigned)s % 8u);
            if (e[0] & F_LOCKED)
                return ST_LOCKED;
            uint16_t first = (uint16_t)(e[3] | e[4] << 8);
            e[0] = F_DELETED;
            st = sector_io(k, (uint16_t)(DIR_FIRST + (unsigned)s / 8u), sec, true);
            if (st == ST_OK && first)
                st = free_chain(k, first);
            if (st != ST_OK)
                return st;
            (void)sector_io(k, (uint16_t)(DIR_FIRST + (unsigned)s / 8u), sec, false);
        }
        return st;
    case 35:
    case 36:
/// coverage: a8/os dos:xio.35 dos:xio.36
        for (int s = slot; s >= 0; s = find(k, name, (unsigned)s + 1u, sec, &st)) {
            uint8_t *e = sec + 16u * ((unsigned)s % 8u);
            e[0] = cmd == 35 ? (uint8_t)(e[0] | F_LOCKED) : (uint8_t)(e[0] & ~F_LOCKED);
            st = sector_io(k, (uint16_t)(DIR_FIRST + (unsigned)s / 8u), sec, true);
            if (st != ST_OK)
                return st;
        }
        return st;
    default:
        return ST_NOTIMPL;
    }
}

uint8_t os_dos(os_run *r, unsigned fn, uint8_t x, uint8_t *byte, int *pend)
{
/// coverage: a8/os table:0xE4C0
    uint8_t unit = rd(r, Z_ICDNOZ);
    if (unit < 1 || unit > RL_A8_SIO_DRIVES)
        return ST_DRIVE;
    const rl_a8_disk *d = &r->os->h->m->sio.disk[unit - 1u];
    if (!d->mounted)
        return ST_TIMEOUT;
    dsk k = {r, unit, d, pend};
    rl_a8_os_file *f = &r->os->file[x >> 4 & 7u];
    charge(r, 60);
    switch (fn) {
    case 0: {
        char name[11];
        if (!parse_name(r, rdw(r, Z_ICBALZ), name))
            return ST_NAME;
        uint8_t mode = rd(r, Z_ICAX1Z);
        uint8_t st = open_file(&k, f, mode, name);
        if (st & 0x80u)
            memset(f, 0, sizeof *f);
        return st;
    }
    case 1:
        return close_file(&k, f);
    case 2:
        return get_byte(&k, f, byte);
    case 3:
        return put_byte(&k, f, *byte);
    case 4:
        return ST_OK;
    case 5:
        return special(&k, f, rd(r, Z_ICCOMZ), x);
    default:
        return ST_OK;
    }
}
