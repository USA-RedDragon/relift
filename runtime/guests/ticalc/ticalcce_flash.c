/**
 * @file ticalcce_flash.c
 * @brief The TI-84 Plus CE flash controller; see ticalcce_flash.h.
 */
#include "ticalcce_flash.h"

#include "ticalcce_reg.h"

#include <string.h>

enum { SEQ_NONE, SEQ_UNLOCK1, SEQ_UNLOCK2, SEQ_PROGRAM, SEQ_ERASE1, SEQ_ERASE2, SEQ_ERASE3 };

void ticalcce_flash_init(ticalcce_flash *f, bool serial)
{
    memset(f, 0, sizeof *f);
    f->serial = serial;
    f->par[0] = 0x01;
    f->par[2] = 0x06;
    f->par[7] = 0xFF;
    f->mask = 0xFFC00000u;
}

uint32_t ticalcce_flash_mapped_size(const ticalcce_flash *f)
{
    if (f->serial)
        return (~f->mask & 0x3FFFFFu) + 1u;
    unsigned v = f->par[2] & 7;
    if (f->par[2] & 8)
        v = 0;
    return 0x10000u << v;
}

int32_t ticalcce_flash_map(const ticalcce_flash *f, uint32_t addr)
{
    if (f->serial)
        return addr < 0xC00000u ? (int32_t)(addr & ~f->mask & 0x3FFFFFu) : -1;
    if (addr >= ticalcce_flash_mapped_size(f))
        return -1;
    return (int32_t)(addr & 0x3FFFFFu);
}

unsigned ticalcce_flash_read_waits(ticalcce_flash *f, uint32_t addr)
{
    int32_t phys = ticalcce_flash_map(f, addr);
    if (phys < 0)
        return f->serial ? 1 : 257;
    if (!f->serial)
        return 5u + f->par[5];
    uint32_t line = (uint32_t)phys >> 5;
    unsigned set = line & 127;
    unsigned cost;
    if (f->last_line == line + 1u) {
        cost = 1;
    } else if (f->tags[set][0] == line + 1u) {
        f->lru[set] = 1;
        cost = 2;
    } else if (f->tags[set][1] == line + 1u) {
        f->lru[set] = 0;
        cost = 2;
    } else {
        unsigned way = f->lru[set];
        f->tags[set][way] = line + 1u;
        f->lru[set] = (uint8_t)!way;
        cost = 197;
    }
    f->last_line = line + 1u;
    return cost;
}

void ticalcce_flash_note_read(ticalcce_flash *f)
{
    f->seq_stage = SEQ_NONE;
}

bool ticalcce_flash_cycle(ticalcce_flash *f, uint8_t *data, uint32_t addr, uint8_t value, bool unlocked)
{
    if (f->serial || !unlocked)
        return false;
    int32_t phys = ticalcce_flash_map(f, addr);
    if (phys < 0)
        return false;
    unsigned a = addr & 0xFFF;
    if (value == 0xF0) {
        f->seq_stage = SEQ_NONE;
        return true;
    }
    switch (f->seq_stage) {
    case SEQ_NONE:
        f->seq_stage = (a == 0xAAA && value == 0xAA) ? SEQ_UNLOCK1 : SEQ_NONE;
        break;
    case SEQ_UNLOCK1:
        f->seq_stage = (a == 0x555 && value == 0x55) ? SEQ_UNLOCK2 : SEQ_NONE;
        break;
    case SEQ_UNLOCK2:
        f->seq_stage = SEQ_NONE;
        if (a == 0xAAA && value == 0xA0)
            f->seq_stage = SEQ_PROGRAM;
        else if (a == 0xAAA && value == 0x80)
            f->seq_stage = SEQ_ERASE1;
        break;
    case SEQ_PROGRAM:
        data[phys] &= value;
        f->seq_stage = SEQ_NONE;
        break;
    case SEQ_ERASE1:
        f->seq_stage = (a == 0xAAA && value == 0xAA) ? SEQ_ERASE2 : SEQ_NONE;
        break;
    case SEQ_ERASE2:
        f->seq_stage = (a == 0x555 && value == 0x55) ? SEQ_ERASE3 : SEQ_NONE;
        break;
    default:
        if (value == 0x30)
            memset(data + ((uint32_t)phys & ~(uint32_t)(TICALCCE_FLASH_SECTOR - 1)), 0xFF, TICALCCE_FLASH_SECTOR);
        else if (value == 0x10 && a == 0xAAA)
            memset(data, 0xFF, TICALCCE_FLASH_SIZE);
        f->seq_stage = SEQ_NONE;
        break;
    }
    return true;
}

static void queue_out(ticalcce_flash *f, const uint8_t *bytes, unsigned n)
{
    f->out_len = n > 8 ? 8 : n;
    f->out_pos = 0;
    memcpy(f->out, bytes, f->out_len);
    f->status |= 2;
    if (f->length < f->out_len)
        f->out_len = f->length;
    if (!f->out_len) {
        f->status &= ~2u;
        f->done |= 1;
    }
}

static void run_command(ticalcce_flash *f, uint8_t *data)
{
    uint32_t addr = f->addr & 0x3FFFFFu;
    uint8_t b[8] = {0};
    f->status &= ~3u;
    switch (f->command) {
    case 0x06:
        f->write_enable = true;
        f->done |= 1;
        break;
    case 0x04:
        f->write_enable = false;
        f->done |= 1;
        break;
    case 0x20:
    case 0xD8: {
        if (f->write_enable) {
            uint32_t size = f->command == 0x20 ? 0x1000u : 0x10000u;
            memset(data + (addr & ~(size - 1)), 0xFF, size);
            f->write_enable = false;
        }
        f->done |= 1;
        break;
    }
    case 0x32:
        if (f->write_enable && f->length) {
            unsigned room = 256u - (addr & 0xFFu);
            f->prog_left = f->length < room ? f->length : room;
            f->prog_addr = addr;
            f->status |= 1;
        } else {
            f->done |= 1;
        }
        break;
    case 0x05:
        b[0] = (uint8_t)(f->write_enable ? 2 : 0);
        queue_out(f, b, 1);
        break;
    case 0x35:
    case 0x15:
        queue_out(f, b, 1);
        break;
    case 0x4B:
        queue_out(f, f->uid, 8);
        break;
    case 0x94:
        b[0] = 0xEF;
        b[1] = 0x15;
        queue_out(f, b, 2);
        break;
    default:
        f->done |= 1;
        break;
    }
}

/// coverage: ticalc/ce-registers 0x1000 0x1002 0x1005
uint8_t ticalcce_flash_read(ticalcce_flash *f, unsigned offset)
{
    offset &= 0xFFF;
    if (offset < 0x10)
        return f->par[offset];
    if (!f->serial && offset >= 0x800)
        return 0;
    if (offset >= 0x10 && offset < 0x18)
        return f->ser_latch[offset - 0x10];
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x800:
        return ticalcce_get8(f->addr, b);
    case 0x804:
        return b == 0 ? f->addr_bytes : b == 2 ? f->dummy : b == 3 ? f->flags : 0;
    case 0x808:
        return ticalcce_get8(f->length, b);
    case 0x80C:
        return b == 0 ? f->word_c : b == 3 ? f->command : ticalcce_get8(f->word_d, b - 1);
    case 0x818:
        return b == 0 ? f->status : 0;
    case 0x824:
        return b == 0 ? f->done : 0;
    case 0x82C:
        return ticalcce_get8(f->mask, b);
    case 0x830:
        return ticalcce_get8(f->unknown, b);
    case 0x900:
        if (b == 0 && f->out_pos < f->out_len) {
            uint8_t v = f->out[f->out_pos++];
            if (f->out_pos == f->out_len) {
                f->status &= ~2u;
                f->done |= 1;
            }
            return v;
        }
        return 0;
    default:
        return 0;
    }
}

void ticalcce_flash_write(ticalcce_flash *f, uint8_t *data, unsigned offset, uint8_t value, bool unlocked)
{
    offset &= 0xFFF;
    if (offset < 0x10) {
        if (offset == 0) {
            if ((f->par[0] & 1) && !(value & 1))
                f->crashed = true;
            f->par[0] = value & 1;
        } else if (offset == 2) {
            f->par[2] = value & 0x0F;
        } else if (offset == 8) {
            f->par[8] = value & 1;
        } else {
            f->par[offset] = value;
        }
        return;
    }
    if (!f->serial || !unlocked)
        return;
    if (offset >= 0x10 && offset < 0x18) {
        f->ser_latch[offset - 0x10] = offset == 0x10 ? (value & 1) : value;
        return;
    }
    unsigned b = offset & 3;
    switch (offset & ~3u) {
    case 0x800:
        f->addr = ticalcce_put8(f->addr, b, value);
        break;
    case 0x804:
        if (b == 0)
            f->addr_bytes = value & 7;
        else if (b == 2)
            f->dummy = value & 7;
        else if (b == 3)
            f->flags = value & 0x11;
        break;
    case 0x808:
        f->length = ticalcce_put8(f->length, b, value);
        break;
    case 0x80C:
        if (b == 0) {
            f->word_c = value & 0xC6;
        } else if (b < 3) {
            f->word_d = (uint16_t)(ticalcce_put8(f->word_d, b - 1, value) & 0xB000);
        } else {
            f->command = value;
            run_command(f, data);
        }
        break;
    case 0x824:
        if (b == 0 && (value & 1))
            f->done &= (uint8_t)~1u;
        break;
    case 0x82C:
        f->mask = ticalcce_put8(f->mask, b, value);
        break;
    case 0x830:
        f->unknown = ticalcce_put8(f->unknown, b, value);
        break;
    case 0x900:
        if (b == 0 && f->prog_left) {
            data[f->prog_addr] &= value;
            f->prog_addr++;
            if (--f->prog_left == 0) {
                f->write_enable = false;
                f->status &= ~1u;
                f->done |= 1;
            }
        }
        break;
    default:
        break;
    }
}

bool ticalcce_flash_take_crash(ticalcce_flash *f)
{
    bool c = f->crashed;
    f->crashed = false;
    return c;
}
