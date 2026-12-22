/** @file kernel_card.c
 * @brief BIOS file calls on the card already inserted in each SIO slot.
 * Layout: psx-spx, "Memory Card Data Format" and "BIOS File Functions".
 * Event timing follows the relift card4/card5 BIOS-oracle observations:
 * synchronous file completions are software events at the call; sector and
 * async file operations complete in the vblank service instead. Mixed raw
 * and BIOS writes are not specified by that oracle: reject stale metadata
 * and overlapping pending writes with the BIOS's general I/O error event
 * rather than applying a write to a different file or losing the raw write.
 */
#include "ps1run.h"

#include <string.h>

enum { SECTOR_BYTES = 128, BLOCK_BYTES = 8192, BLOCKS = PS1_CARD_FILE_BLOCKS, NAME_BYTES = 20 };
enum { DIR_FIRST = 0x51, DIR_MIDDLE = 0x52, DIR_LAST = 0x53, DIR_FREE = 0xA0, DELETED = 0x50 };
enum { F_READ = 1, F_WRITE = 2, F_CREATE = 0x200, F_ASYNC = 0x8000, FD_FIRST = 3, FD_END = 16 };
enum { NOENT = 2, BADF = 9, IOERR = 5, BUSY = 0x10, EXISTS = 0x11, XDEV = 0x12,
       NODEV = 0x13, INVAL = 0x16, MFILE = 0x18, NOSPC = 0x1C };
enum { CARD_SOFT = 0xF0000011u, CARD_HW = 0xF4000001u };
enum { CARD_DONE = 4, CARD_ABSENT = 0x100, CARD_NEW = 0x2000, CARD_ERROR = 0x8000 };
enum { REQ_NONE, REQ_READ, REQ_WRITE, REQ_INFO, REQ_SECTOR_READ, REQ_SECTOR_WRITE, REQ_PROBE, REQ_LOAD };
enum { ST_READY = 1, ST_READ = 2, ST_WRITE = 4, ST_INFO = 8, ST_TIMEOUT = 0x11, ST_ERROR = 0x21 };

typedef struct card_path {
    uint8_t slot;
    char name[NAME_BYTES + 1];
} card_path;

static uint8_t *guest_ram(rl_ps1 *m, uint32_t addr, uint32_t size)
{
    uint32_t off = addr & 0x1FFFFFFFu;
    return addr && off < RL_PS1_RAM_SIZE && size <= RL_PS1_RAM_SIZE - off ? rl_ps1_ram(m) + off : NULL;
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void write_le32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(v >> (i * 8));
}

static int path_read(rl_ps1 *m, uint32_t addr, card_path *out)
{
    const uint8_t *p = guest_ram(m, addr, 5);
    if (!p || p[0] != 'b' || p[1] != 'u' || p[2] < '0' || p[2] > '1' ||
        p[3] < '0' || p[3] > '3' || p[4] != ':')
        return NODEV;
    if (p[3] != '0')
        return BUSY; /* No multitap slots. */
    *out = (card_path){.slot = (uint8_t)(p[2] - '0')};
    for (unsigned i = 0; i <= NAME_BYTES; ++i) {
        const uint8_t *ch = guest_ram(m, addr + 5 + i, 1);
        if (!ch)
            return INVAL;
        if (!*ch)
            return 0;
        if (i < NAME_BYTES)
            out->name[i] = (char)*ch;
    }
    return INVAL;
}

static bool exact_name(const char *name) { return name[0] && !strpbrk(name, "*?"); }

static bool formatted(const uint8_t *image) { return image && image[0] == 'M' && image[1] == 'C'; }

static const uint8_t *directory(rl_ps1 *m, const ps1_card_bios *bios, unsigned slot, const uint8_t *image)
{
    if (image && bios->loaded[slot].insertion == rl_ps1_card_insertion(m, slot) &&
        bios->loaded[slot].writes == rl_ps1_card_writes(m, slot))
        return bios->loaded[slot].bytes;
    return image;
}

static int card_present(const uint8_t *image) { return !image ? BUSY : !formatted(image) ? IOERR : 0; }

static const uint8_t *entry(const uint8_t *image, unsigned block) { return image + block * SECTOR_BYTES; }

static bool store_entry(rl_ps1 *m, unsigned slot, unsigned block, uint8_t frame[SECTOR_BYTES])
{
    uint8_t sum = 0;
    for (unsigned i = 0; i < SECTOR_BYTES - 1; ++i)
        sum ^= frame[i];
    frame[SECTOR_BYTES - 1] = sum;
    return rl_ps1_card_write_bytes(m, slot, block * SECTOR_BYTES, frame, SECTOR_BYTES);
}

static unsigned find_name(const uint8_t *image, const char *name, unsigned state)
{
    for (unsigned i = 1; i <= BLOCKS; ++i) {
        const uint8_t *f = entry(image, i);
        if (f[0] == state && strncmp((const char *)f + 10, name, NAME_BYTES) == 0)
            return i;
    }
    return 0;
}

/* Validate the entire chain before performing a read, write, erase or restore.
 * On disk, a next-link is zero based, unlike its directory frame number. */
static bool chain_read(const uint8_t *image, unsigned head, bool deleted, ps1_card_chain *out)
{
    if (!head || head > BLOCKS)
        return false;
    uint32_t size = read_le32(entry(image, head) + 4);
    if (!size || size > BLOCKS * BLOCK_BYTES)
        return false;
    out->size = size;
    out->count = (size + BLOCK_BYTES - 1) / BLOCK_BYTES;
    uint32_t seen = 0;
    for (unsigned i = 0; i < out->count; ++i) {
        if (head > BLOCKS || (seen & (1u << head)))
            return false;
        seen |= 1u << head;
        out->block[i] = (uint8_t)head;
        const uint8_t *f = entry(image, head);
        bool last = i + 1 == out->count;
        unsigned state = i == 0 ? DIR_FIRST : last ? DIR_LAST : DIR_MIDDLE;
        if (f[0] != state + (deleted ? DELETED : 0))
            return false;
        unsigned next = f[8] | (unsigned)f[9] << 8;
        if (last)
            return next == 0xFFFF;
        head = next + 1;
    }
    return false;
}

static int create_file(rl_ps1 *m, const uint8_t *image, const card_path *path, unsigned count)
{
    if (!count || count > BLOCKS)
        return -NOSPC;
    uint8_t blocks[BLOCKS];
    unsigned n = 0, used = 0;
    for (unsigned i = 1; i <= BLOCKS && n < count; ++i) {
        unsigned state = entry(image, i)[0];
        if (state >= DIR_FREE && state <= DIR_LAST + DELETED) {
            blocks[n++] = (uint8_t)i;
            used |= 1u << i;
        }
    }
    if (n != count)
        return -NOSPC;

    /* Reusing any block of a tombstone invalidates its head permanently. A
     * later delete of the new file must not make that old chain restorable. */
    for (unsigned i = 1; i <= BLOCKS; ++i) {
        if ((used & (1u << i)) || entry(image, i)[0] != DIR_FIRST + DELETED)
            continue;
        ps1_card_chain old;
        bool intact = chain_read(image, i, true, &old);
        for (unsigned j = 0; intact && j < old.count; ++j)
            intact = (used & (1u << old.block[j])) == 0;
        if (!intact) {
            uint8_t free_frame[SECTOR_BYTES] = {[0] = DIR_FREE, [8] = 0xFF, [9] = 0xFF};
            if (!store_entry(m, path->slot, i, free_frame))
                return -IOERR;
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        bool last = i + 1 == n;
        unsigned next = last ? 0xFFFF : blocks[i + 1] - 1u;
        uint8_t f[SECTOR_BYTES] = {0};
        f[0] = i == 0 ? DIR_FIRST : last ? DIR_LAST : DIR_MIDDLE;
        f[8] = (uint8_t)next;
        f[9] = (uint8_t)(next >> 8);
        if (!i) {
            write_le32(f + 4, n * BLOCK_BYTES);
            memcpy(f + 10, path->name, NAME_BYTES);
        }
        if (!store_entry(m, path->slot, blocks[i], f))
            return -IOERR;
    }
    return blocks[0];
}

static void signal_card(rl_ctx *c, uint8_t *mem, uint32_t spec, bool both)
{
    ps1_kernel_signal(c, mem, CARD_SOFT, spec);
    if (both)
        ps1_kernel_signal(c, mem, CARD_HW, spec);
}

static bool file_result(rl_ctx *c, uint8_t *mem, ps1_card_bios *bios, uint32_t ret, int error, bool event)
{
    if (error)
        bios->error = (uint32_t)error;
    c->r[2] = ret;
    if (event)
        signal_card(c, mem, error == BUSY ? CARD_ABSENT : error == IOERR ? CARD_ERROR : CARD_DONE, false);
    return true;
}

static int open_file(rl_ps1 *m, ps1_card_bios *bios, const uint8_t *image, const card_path *path, uint32_t mode)
{
    if (!exact_name(path->name))
        return -INVAL;
    unsigned fd = FD_FIRST;
    while (fd < FD_END && bios->fd[fd].insertion)
        ++fd;
    if (fd == FD_END)
        return -MFILE;
    unsigned head = find_name(image, path->name, DIR_FIRST);
    if (mode & F_CREATE) {
        if (head)
            return -EXISTS;
        int created = create_file(m, image, path, mode >> 16);
        if (created < 0)
            return created;
        head = (unsigned)created;
        image = rl_ps1_card_image(m, path->slot);
    } else if (!head) {
        return -NOENT;
    }
    ps1_card_chain chain = {0};
    if (!chain_read(image, head, false, &chain))
        return -IOERR;
    bios->fd[fd] = (ps1_card_fd){.chain = chain, .insertion = rl_ps1_card_insertion(m, path->slot),
                                .validated_at_raw = rl_ps1_card_raw_generation(m, path->slot),
                                .mode = mode, .slot = path->slot};
    return (int)fd;
}

static uint32_t extent(const ps1_card_chain *chain, uint32_t pos, uint32_t len, uint32_t *offset)
{
    uint32_t within = pos % BLOCK_BYTES;
    uint32_t bytes = BLOCK_BYTES - within;
    *offset = chain->block[pos / BLOCK_BYTES] * BLOCK_BYTES + within;
    return bytes < len ? bytes : len;
}

static int transfer_file(rl_ps1 *m, ps1_card_fd *file, uint32_t addr, uint32_t len, bool write,
                         const ps1_card_request *request)
{
    if (!file->insertion || !(file->mode & (write ? F_WRITE : F_READ)))
        return -BADF;
    const uint8_t *image = rl_ps1_card_image(m, file->slot);
    if (!image || rl_ps1_card_insertion(m, file->slot) != file->insertion)
        return -BUSY;
    if (file->stale)
        return -IOERR;
    const ps1_card_chain *chain = &file->chain;
    uint64_t raw = rl_ps1_card_raw_generation(m, file->slot);
    if (file->validated_at_raw != raw) {
        /* BIOS unlink/format invalidate descriptors directly; raw writes
         * may have touched the chain without changing its insertion. */
        file->stale = !formatted(image);
        for (unsigned i = 0; !file->stale && i < chain->count; ++i)
            file->stale = rl_ps1_card_raw_changed(m, file->slot, chain->block[i], 1, file->validated_at_raw);
        if (file->stale)
            return -IOERR;
        file->validated_at_raw = raw;
    }
    if (file->pos % SECTOR_BYTES || len % SECTOR_BYTES || file->pos > chain->size)
        return -INVAL;
    if (len > chain->size - file->pos)
        len = chain->size - file->pos;
    if (!len)
        return 0;
    uint8_t *buf = guest_ram(m, addr, len);
    if (!buf)
        return -INVAL;
    /* If raw activity overlapped a pending request, inspect every extent
     * before touching any: a conflict in the last block rejects it all. */
    if (write && request && request->submitted_at_raw != raw) {
        for (uint32_t n = 0; n < len;) {
            uint32_t offset;
            uint32_t bytes = extent(chain, file->pos + n, len - n, &offset);
            if (rl_ps1_card_raw_changed(m, file->slot, offset / SECTOR_BYTES,
                    (bytes + SECTOR_BYTES - 1) / SECTOR_BYTES, request->submitted_at_raw))
                return -IOERR;
            n += bytes;
        }
    }
    for (uint32_t n = 0; n < len;) {
        uint32_t offset;
        uint32_t bytes = extent(chain, file->pos + n, len - n, &offset);
        if (write) {
            if (!rl_ps1_card_write_bytes(m, file->slot, offset, buf + n, bytes))
                return -IOERR;
        } else {
            memcpy(buf + n, image + offset, bytes);
        }
        n += bytes;
    }
    file->pos += len;
    return (int)len;
}

static bool glob_match(const char *pattern, const uint8_t *name)
{
    for (unsigned i = 0; i <= NAME_BYTES; ++i) {
        unsigned ch = i < NAME_BYTES ? name[i] : 0;
        if (pattern[i] == '*') /* The BIOS ignores anything after '*'. */
            return true;
        if (pattern[i] != '?' && (unsigned char)pattern[i] != ch)
            return false;
        if (!ch)
            return true;
    }
    return false;
}

static uint32_t dir_next(rl_ps1 *m, ps1_card_bios *bios, uint32_t addr)
{
    uint8_t *out = guest_ram(m, addr, 40);
    if (!out || !bios->dir.next)
        return 0;
    const uint8_t *image = directory(m, bios, bios->dir.slot, rl_ps1_card_image(m, bios->dir.slot));
    if (!formatted(image) || rl_ps1_card_insertion(m, bios->dir.slot) != bios->dir.insertion) {
        bios->dir.next = 0;
        return 0;
    }
    for (unsigned i = bios->dir.next; i <= BLOCKS; ++i) {
        const uint8_t *f = entry(image, i);
        if (f[0] != DIR_FIRST + (bios->find_mode == 1 ? DELETED : 0) || !glob_match(bios->dir.pattern, f + 10))
            continue;
        memset(out, 0, 40);
        memcpy(out, f + 10, NAME_BYTES);
        write_le32(out + 20, 0x50);
        write_le32(out + 24, read_le32(f + 4));
        write_le32(out + 32, i * (BLOCK_BYTES / SECTOR_BYTES));
        bios->dir.next = (uint8_t)(i + 1);
        return addr;
    }
    bios->dir.next = 0;
    return 0;
}

static void invalidate_fds(ps1_card_bios *bios, unsigned slot, unsigned head)
{
    for (unsigned fd = FD_FIRST; fd < FD_END; ++fd) {
        if (bios->fd[fd].slot != slot || (head && bios->fd[fd].chain.block[0] != head))
            continue;
        bios->fd[fd].insertion = 0;
        /* Keep the scheduled failure event, but never follow a recycled fd. */
        if ((bios->pending.op == REQ_READ || bios->pending.op == REQ_WRITE) && bios->pending.fd == fd)
            bios->pending.fd = FD_END;
    }
}

static bool format_card(rl_ps1 *m, ps1_card_bios *bios, unsigned slot)
{
    if (!rl_ps1_card_format_inserted(m, slot))
        return false;
    invalidate_fds(bios, slot, 0);
    if (bios->dir.slot == slot)
        bios->dir.next = 0;
    return true;
}

static int change_file(rl_ps1 *m, ps1_card_bios *bios, const uint8_t *image, const card_path *path, uint32_t fn, uint32_t dest)
{
    if (!exact_name(path->name))
        return INVAL;
    bool undelete = fn == 0x46;
    unsigned head = find_name(image, path->name, DIR_FIRST);
    if (undelete && head)
        return EXISTS;
    if (undelete)
        head = find_name(image, path->name, DIR_FIRST + DELETED);
    if (!head)
        return NOENT;
    if (fn == 0x44) {
        card_path new_path;
        int err = path_read(m, dest, &new_path);
        if (err)
            return err;
        if (new_path.slot != path->slot)
            return XDEV;
        if (!exact_name(new_path.name))
            return INVAL;
        if (find_name(image, new_path.name, DIR_FIRST))
            return EXISTS;
        uint8_t f[SECTOR_BYTES];
        memcpy(f, entry(image, head), sizeof f);
        memcpy(f + 10, new_path.name, NAME_BYTES + 1);
        if (!store_entry(m, path->slot, head, f))
            return IOERR;
    } else {
        ps1_card_chain chain;
        if (!chain_read(image, head, undelete, &chain))
            return IOERR;
        for (unsigned i = 0; i < chain.count; ++i) {
            uint8_t f[SECTOR_BYTES];
            memcpy(f, entry(image, chain.block[i]), sizeof f);
            f[0] = (uint8_t)(undelete ? f[0] - DELETED : f[0] + DELETED);
            if (!store_entry(m, path->slot, chain.block[i], f))
                return IOERR;
        }
        if (!undelete)
            invalidate_fds(bios, path->slot, head);
    }
    return 0;
}

static bool files(rl_ctx *c, uint8_t *mem, ps1_card_bios *bios, uint32_t fn)
{
    uint32_t a = c->r[4], b = c->r[5], d = c->r[6];
    rl_ps1 *m = c->machine;
    switch (fn) {
    case 0x32: case 0x41: case 0x42: case 0x44: case 0x45: case 0x46: {
        uint32_t fail = fn == 0x32 ? UINT32_MAX : 0;
        if (fn == 0x42)
            bios->dir.next = 0;
        card_path path;
        int err = path_read(m, a, &path);
        if (err)
            return file_result(c, mem, bios, fail, err, err != NODEV);
        const uint8_t *image = rl_ps1_card_image(m, path.slot);
        if (fn == 0x41) { /* format */
            if (path.name[0])
                return file_result(c, mem, bios, 0, INVAL, true);
            if (!format_card(m, bios, path.slot))
                return file_result(c, mem, bios, 0, image ? IOERR : BUSY, true);
            return file_result(c, mem, bios, 1, 0, true);
        }
        if (image && !formatted(image) && bios->auto_format && !bios->pending.op && format_card(m, bios, path.slot))
            image = rl_ps1_card_image(m, path.slot);
        if ((err = card_present(image)))
            return file_result(c, mem, bios, fail, err, true);
        image = directory(m, bios, path.slot, image);
        if (fn == 0x32) { /* open / create */
            int got = open_file(m, bios, image, &path, b);
            return file_result(c, mem, bios, got < 0 ? fail : (uint32_t)got, got < 0 ? -got : 0, true);
        }
        if (fn == 0x42) { /* firstfile2 */
            bios->dir.slot = path.slot;
            bios->dir.insertion = rl_ps1_card_insertion(m, path.slot);
            bios->dir.next = 1;
            memcpy(bios->dir.pattern, path.name, sizeof bios->dir.pattern);
            return file_result(c, mem, bios, dir_next(m, bios, b), 0, true);
        }
        err = change_file(m, bios, image, &path, fn, b);
        return file_result(c, mem, bios, err ? 0 : 1, err, true);
    }
    case 0x43: /* nextfile */
        c->r[2] = dir_next(m, bios, a);
        return true;
    case 0x54: /* _get_errno */
        c->r[2] = bios->error;
        return true;
    case 0x55:
        c->r[2] = a >= FD_FIRST && a < FD_END && bios->fd[a].insertion ? 0u : UINT32_MAX;
        return true;
    case 0x33: case 0x34: case 0x35: case 0x36: case 0x3A: case 0x3B: {
        uint32_t fd = fn == 0x3B ? b : a;
        ps1_card_fd *f = fd >= FD_FIRST && fd < FD_END ? &bios->fd[fd] : NULL;
        if (!f || !f->insertion) {
            if (fn == 0x35 && (fd == 1 || fd == 2))
                return false; /* Preserve the kernel's existing console write. */
            return file_result(c, mem, bios, UINT32_MAX, BADF, false);
        }
        if (fn == 0x3A || fn == 0x3B) /* Single-byte card I/O has no effect or event. */
            return file_result(c, mem, bios, fn == 0x3A ? UINT32_MAX : 0, 0, false);
        bool io_pending = bios->pending.op == REQ_READ || bios->pending.op == REQ_WRITE;
        if ((io_pending && bios->pending.fd == fd) || ((fn == 0x34 || fn == 0x35) && bios->pending.op))
            return file_result(c, mem, bios, UINT32_MAX, BUSY, false);
        if (fn == 0x33) { /* lseek: BIOS treats seek from end as from start. */
            if (d > 2)
                return file_result(c, mem, bios, UINT32_MAX, INVAL, false);
            int64_t pos = (int32_t)b;
            if (d == 1)
                pos += f->pos;
            if (pos < 0 || pos > INT32_MAX)
                return file_result(c, mem, bios, UINT32_MAX, INVAL, false);
            f->pos = (uint32_t)pos;
            return file_result(c, mem, bios, f->pos, 0, false);
        }
        if (fn == 0x36) { /* close */
            f->insertion = 0;
            return file_result(c, mem, bios, fd, 0, false);
        }
        bool write = fn == 0x35;
        if (f->mode & F_ASYNC) {
            if (!bios->started)
                return file_result(c, mem, bios, UINT32_MAX, BUSY, false);
            bios->pending = (ps1_card_request){.op = write ? REQ_WRITE : REQ_READ, .slot = f->slot,
                                                .fd = fd, .addr = b, .size = d, .insertion = f->insertion,
                                                .submitted_vblank = rl_ps1_vblanks(m),
                                                .submitted_at_raw = rl_ps1_card_raw_generation(m, f->slot)};
            return file_result(c, mem, bios, 0, 0, false);
        }
        int got = transfer_file(m, f, b, d, write, NULL);
        return file_result(c, mem, bios, got < 0 ? UINT32_MAX : (uint32_t)got, got < 0 ? -got : 0, true);
    }
    default:
        return false;
    }
}

static void start_card(rl_ctx *c, ps1_card_bios *bios)
{
    bios->started = true;
    ps1_kernel_enable_card_irq(c);
}

static uint32_t card_status(const ps1_card_bios *bios, uint32_t slot)
{
    if (slot >= 2)
        return ST_ERROR;
    if (bios->pending.slot == slot) {
        switch (bios->pending.op) {
        case REQ_READ: case REQ_SECTOR_READ: case REQ_LOAD: return ST_READ;
        case REQ_WRITE: case REQ_SECTOR_WRITE: return ST_WRITE;
        case REQ_INFO: case REQ_PROBE: return ST_INFO;
        default: break;
        }
    }
    return bios->status[slot] ? bios->status[slot] : ST_READY;
}

int ps1_kernel_card_wait(rl_ctx *c, uint8_t *mem)
{
    const ps1_card_bios *bios = &rl_ps1_run_current()->card_bios;
    uint32_t slot = c->r[4];
    while (!((c->r[2] = card_status(bios, slot)) & ST_READY)) {
        uint32_t keep[32];
        memcpy(keep, c->r, sizeof keep);
        c->time.budget = 0;
        if (rl_sync(c, mem, c->r[31]) != RL_OK)
            return RL_PENDING;
        memcpy(c->r, keep, sizeof keep);
    }
    return RL_OK;
}

bool ps1_kernel_card_call(rl_ctx *c, uint8_t *mem, char vector, uint32_t fn)
{
    ps1_card_bios *bios = &rl_ps1_run_current()->card_bios;
    uint32_t port = c->r[4];
    unsigned slot = (port >> 4) & 1;
    unsigned op;
    if (vector == 'C') {
        if (fn == 0x1A)
            bios->find_mode = port;
        else if (fn != 0x1D)
            return false;
        c->r[2] = fn == 0x1D ? bios->find_mode : 0;
        return true;
    }
    if (vector == 'A') {
        if (fn <= 4)
            return files(c, mem, bios, fn + 0x32);
        if (fn == 8 || fn == 9)
            return files(c, mem, bios, fn + 0x32);
        if (fn == 0x55 || fn == 0x70) { /* _bu_init checks the slots; the final event is slot 2's. */
            start_card(c, bios);
            bios->auto_format = false;
            for (unsigned i = 0; i < 2; i++)
                if (formatted(rl_ps1_card_image(c->machine, i)))
                    rl_ps1_card_acknowledge_change(c->machine, i);
            signal_card(c, mem, rl_ps1_card_image(c->machine, 1) ? CARD_DONE : CARD_ABSENT, false);
            bios->error = BADF;
            c->r[2] = 0;
            return true;
        }
        switch (fn) {
        case 0xAB: op = REQ_INFO; break;
        case 0xAC: op = REQ_LOAD; break;
        case 0xAD:
            bios->auto_format = port != 0;
            c->r[2] = 0;
            return true;
        case 0xAF:
            c->r[2] = port == 16u * slot && !bios->pending.op && rl_ps1_card_acknowledge_change(c->machine, slot);
            return true;
        default: return false;
        }
    } else {
        if (files(c, mem, bios, fn))
            return true;
        switch (fn) {
        case 0x4A: /* InitCARD2 */
            bios->pending.op = REQ_NONE;
            bios->ignore_change = false;
            bios->channel = 0;
            memset(bios->status, 0, sizeof bios->status);
            c->r[2] = 1;
            return true;
        case 0x4B: /* StartCARD2 */
            start_card(c, bios);
            c->r[2] = 1;
            return true;
        case 0x4C: /* StopCARD2 */
            bios->started = false;
            bios->pending.op = REQ_NONE;
            c->r[2] = 1;
            return true;
        case 0x4D: op = REQ_PROBE; break;
        case 0x4E: case 0x4F: /* _card_write / _card_read */
            if (c->r[5] >= RL_PS1_CARD_SIZE / SECTOR_BYTES) {
                c->r[2] = 0;
                return true;
            }
            op = fn == 0x4E ? REQ_SECTOR_WRITE : REQ_SECTOR_READ;
            break;
        case 0x50:
            bios->ignore_change = true;
            c->r[2] = 0;
            return true;
        case 0x58:
            c->r[2] = bios->channel;
            return true;
        case 0x5C:
            c->r[2] = card_status(bios, port);
            return true;
        default:
            return false;
        }
    }
    if (bios->pending.op || !bios->started) {
        c->r[2] = 0;
        return true;
    }
    bios->pending = (ps1_card_request){.op = op,
                                       .slot = slot, .addr = c->r[6], .sector = c->r[5],
                                       .insertion = port == slot * 16u ? rl_ps1_card_insertion(c->machine, slot) : 0,
                                       .submitted_vblank = rl_ps1_vblanks(c->machine),
                                       .submitted_at_raw = rl_ps1_card_raw_generation(c->machine, slot),
                                       .ignore_change = bios->ignore_change, .allow_format = bios->auto_format};
    if (op == REQ_SECTOR_READ || op == REQ_SECTOR_WRITE)
        bios->ignore_change = false;
    c->r[2] = 1;
    return true;
}

void ps1_kernel_card_vblank(rl_ctx *c, uint8_t *mem)
{
    ps1_card_bios *bios = &rl_ps1_run_current()->card_bios;
    ps1_card_request p = bios->pending;
    rl_ps1 *m = c->machine;
    if (!p.op || rl_ps1_vblanks(m) <= p.submitted_vblank)
        return;
    bios->pending.op = REQ_NONE;
    const uint8_t *image = rl_ps1_card_image(m, p.slot);
    uint32_t spec = !image || rl_ps1_card_insertion(m, p.slot) != p.insertion ? CARD_ABSENT : CARD_DONE;
    bool sector_io = p.op == REQ_SECTOR_READ || p.op == REQ_SECTOR_WRITE;
    if (spec == CARD_DONE) {
        if (p.op == REQ_INFO) {
            spec = formatted(image) ? CARD_DONE : CARD_NEW;
        } else if (p.op == REQ_LOAD) {
            if (!formatted(image) && p.allow_format && bios->auto_format &&
                !rl_ps1_card_raw_changed(m, p.slot, 0, PS1_CARD_DIRECTORY_BYTES / SECTOR_BYTES, p.submitted_at_raw))
                format_card(m, bios, p.slot);
            if (formatted(image)) {
                memcpy(bios->loaded[p.slot].bytes, image, PS1_CARD_DIRECTORY_BYTES);
                bios->loaded[p.slot].insertion = p.insertion;
                bios->loaded[p.slot].writes = rl_ps1_card_writes(m, p.slot);
            } else {
                spec = CARD_NEW;
            }
        } else if (p.op == REQ_READ || p.op == REQ_WRITE) {
            int got = p.fd < FD_END ? transfer_file(m, &bios->fd[p.fd], p.addr, p.size, p.op == REQ_WRITE, &p) : -BADF;
            if (got < 0) {
                bios->error = (uint32_t)-got;
                spec = CARD_ERROR;
            }
        } else if (sector_io && !p.ignore_change && rl_ps1_card_change_pending(m, p.slot)) {
            spec = CARD_NEW;
        } else if (sector_io) {
            uint8_t *ram = guest_ram(m, p.addr, SECTOR_BYTES);
            uint32_t offset = p.sector * SECTOR_BYTES;
            bool conflict = p.op == REQ_SECTOR_WRITE && rl_ps1_card_raw_generation(m, p.slot) != p.submitted_at_raw &&
                            rl_ps1_card_raw_changed(m, p.slot, p.sector, 1, p.submitted_at_raw);
            if (!ram || conflict) {
                bios->error = ram ? IOERR : INVAL;
                spec = CARD_ERROR;
            } else if (p.op == REQ_SECTOR_WRITE) {
                if (!rl_ps1_card_write_sector(m, p.slot, p.sector, ram)) {
                    bios->error = IOERR;
                    spec = CARD_ERROR;
                }
            } else {
                memcpy(ram, image + offset, SECTOR_BYTES);
            }
        }
    } else {
        bios->error = BUSY;
    }
    bios->status[p.slot] = spec == CARD_DONE ? ST_READY : spec == CARD_ABSENT ? ST_TIMEOUT : ST_ERROR;
    bios->channel = p.slot * 16u;
    signal_card(c, mem, spec, !sector_io);
}