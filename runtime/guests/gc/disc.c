/**
 * @file disc.c
 * @brief GameCube DI. Status latches at command completion, independently of PI masking.
 */
#include "gc_int.h"
#include <string.h>

bool rl_gc_mount_disc(rl_gc *m, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    long end = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (end < 32 || (uint64_t)end > UINT32_MAX) {
        fclose(f);
        return false;
    }
    if (m->di.file)
        fclose(m->di.file);
    m->di = (rl_gc_di){.file = f, .size = (uint32_t)end};
    return true;
}

bool rl_gc_disc_read(rl_gc *m, uint32_t offset, void *dest, uint32_t size)
{
    FILE *f = m->di.file;
    if (!f || (uint64_t)offset + size > m->di.size || fseek(f, (long)offset, SEEK_SET))
        return false;
    /* MEM1 can contain pages armed for texture write stamps. A kernel read
     * into one returns EFAULT instead of entering the user-mode fault hook.
     * Copy in user space so the hook sees and retries each protected store. */
    uint8_t buf[16384], *out = dest;
    while (size) {
        size_t n = size < sizeof buf ? size : sizeof buf;
        if (fread(buf, 1, n, f) != n)
            return false;
        memcpy(out, buf, n);
        out += n;
        size -= (uint32_t)n;
    }
    return true;
}

/* DI addresses disc data in words but both lengths are bytes. Limit the
 * transfer by both the command and the DMA window. Errors leave DIMAR
 * and DILENGTH in place for the interrupt handler's residual count. */
static uint32_t execute(rl_gc *m)
{
    rl_gc_di *d = &m->di;
    uint32_t *reg = d->reg, cmd = reg[2], op = cmd >> 24, sub = cmd >> 16 & 255;
    uint64_t at = (uint64_t)reg[3] << 2;
    if (op == 0xe0) {
        reg[8] = (!d->file ? 3u : d->stopped ? 4u : 0u) << 24 | d->error;
        return 0;
    }
    if (op != 0x12 && !d->file)
        return 0x23a00;
    if (op == 0x12 || op == 0xa8) {
        bool id = op == 0xa8 && (cmd & 255) == 0x40;
        if (id) {
            at = 0;
            d->stopped = false;
        } else if (op == 0xa8 && d->stopped) {
            return 0x20400;
        }
        uint32_t n = id || op == 0x12 ? 32 : reg[4];
        if (n > reg[6])
            n = reg[6];
        if ((reg[7] & 6) != 2 || (uint64_t)reg[5] + n > RL_GC_MEM1_SIZE)
            return 0x40800;
        uint8_t *to = m->mem1 + reg[5];
        if (op == 0x12) {
            static const uint8_t info[32] = {0, 0, 0, 2, 0x20, 6, 5, 0x26, 0x41};
            memcpy(to, info, n);
        } else if (at + n > d->size) {
            return 0x52100;
        } else if (!rl_gc_disc_read(m, (uint32_t)at, to, n)) {
            return 0x31100;
        }
        reg[5] += n;
        reg[6] -= n;
        return 0;
    }
    switch (op) {
    case 0xab: /* seek */
        return at < d->size ? 0 : 0x52100;
    case 0xe1: /* Stream control and status only, not DTK decoding. */
        if (!(d->audio_config & 0x10))
            return 0x52001;
        if (sub > 1)
            return 0x52401;
        d->playing = !sub && reg[4];
        d->stream_start = reg[3];
        d->stream_len = reg[4];
        break;
    case 0xe2:
        if (sub > 3)
            return 0x52401;
        reg[8] = sub == 0 ? d->playing : sub == 3 ? d->stream_len : d->stream_start;
        break;
    case 0xe3:
        d->stopped = true;
        d->playing = false;
        break;
    case 0xe4:
        d->audio_config = (uint8_t)((sub & 1) << 4 | (cmd & 15));
        break;
    default:
        return 0x52000;
    }
    return 0;
}

uint64_t rl_gc_di_next(const rl_gc *m) { return m->di.done ? m->di.done : UINT64_MAX; }

void rl_gc_di_update(rl_gc *m)
{
    rl_gc_di *d = &m->di;
    if (!d->done || m->now < d->done)
        return;
    d->done = 0;
    d->reg[7] &= ~1u;
    d->error = execute(m);
    d->reg[0] |= d->error ? 4 : 16;
}

void rl_gc_di_write(rl_gc *m, unsigned i, uint32_t v)
{
    rl_gc_di *d = &m->di;
    if (i == 0) {
        d->reg[0] = (d->reg[0] & 0x54u & ~v) | (v & 0x2au);
        if ((v & 1) && d->done) {
            d->done = 0;
            d->reg[7] &= ~1u;
            d->reg[0] |= 0x40;
        }
    } else if (i == 1) {
        d->reg[1] = (d->reg[1] & 5u & ~(v & 4u)) | (v & 2u);
    } else if (i == 7) {
        d->reg[7] = v & 7;
        /* Model command latency, not the rotational position of the disc. */
        d->done = v & 1 ? m->now + 4050 : 0;
    } else if (i < 9) {
        d->reg[i] = i == 5 || i == 6 ? v & 0x03ffffe0u : v;
    }
}
