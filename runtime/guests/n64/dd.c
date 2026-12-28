/**
 * @file dd.c
 * @brief The 64DD disk drive behind the PI: the C2 sector buffer, the data
 * sector buffer, the ASIC registers, the microsequencer RAM and the IPL ROM,
 * the drive's commands (seeks, motor, flags, the RTC), the buffer manager
 * that moves one sector at a time between the disk and the data buffer, and
 * its two interrupts (MECHA when a command is done, BM when a sector is
 * ready) on the CPU's cartridge line, IP3. The disk is held in physical
 * order (head, track, block), as guests/n64/formats converts it.
 *
 * The registers, the command set, the buffer manager's sequence, the zone
 * tables, the RTC and the timing constants are ported from ares (n64/dd),
 * which carries this notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */
#include "n64_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    C2_BASE = 0x05000000u,
    DS_BASE = 0x05000400u,
    ASIC_BASE = 0x05000500u,
    MS_BASE = 0x05000580u,
    MS_END = 0x050005C0u,
    IPL_BASE = 0x06000000u,
    IPL_END = 0x06400000u,
    TRACKS = 1175u,
};

enum { VIEW_C2, VIEW_DS, VIEW_ASIC, VIEW_MS, VIEW_IPL };


static const uint16_t track_zone[8] = {0x000, 0x09E, 0x13C, 0x1D1, 0x266, 0x2FB, 0x390, 0x425};
static const uint32_t zone_start[16] = {0x0,       0x5F15E0,  0xB79D00,  0x10801A0, 0x1523720, 0x1963D80,
                                        0x1D414C0, 0x20BBCE0, 0x23196E0, 0x28A1E00, 0x2DF5DC0, 0x3299340,
                                        0x36D99A0, 0x3AB70E0, 0x3E31900, 0x4149200};
static const uint16_t zone_block[16] = {0x4D08, 0x47B8, 0x4510, 0x3FC0, 0x3A70, 0x3520, 0x2FD0, 0x2A80,
                                        0x47B8, 0x4510, 0x3FC0, 0x3A70, 0x3520, 0x2FD0, 0x2A80, 0x2530};

/** @brief Posts e units (half CPU ticks) from now, as ares' queue does. */
static void post(rl_n64 *m, rl_event *e, uint64_t units)
{
    if (!m->s)
        return;
    rl_sched_cancel(m->s, e);
    rl_sched_post(m->s, e, rl_n64_now(m) + units / 2u);
}

static void cancel(rl_n64 *m, rl_event *e)
{
    if (m->s)
        rl_sched_cancel(m->s, e);
}

static void poll_line(rl_n64 *m)
{
    if (!m->s)
        return;
    if (rl_n64_dd_irq(m))
        rl_sched_raise(m->s, RL_N64_LINE_CART);
    else
        rl_sched_lower(m->s, RL_N64_LINE_CART);
}

bool rl_n64_dd_irq(const rl_n64 *m)
{
    const n64_dd *d = m->dd;
    return d && (d->mecha_line || d->bm_line);
}

rl_n64_dd_light_state rl_n64_dd_light(const rl_n64 *m)
{
    const n64_dd *d = m->dd;
    if (!d)
        return (rl_n64_dd_light_state){0};
    return (rl_n64_dd_light_state){.on_units = d->ctl.led_on,
                                   .off_units = d->ctl.led_off,
                                   .active = d->disk && (d->seek || d->bm.start || d->io.req_user || d->io.req_c2)};
}

static void raise_mecha(rl_n64 *m, bool on)
{
    m->dd->mecha_line = on;
    poll_line(m);
}

static void raise_bm(rl_n64 *m, bool on)
{
    m->dd->bm_line = on;
    poll_line(m);
}

static void motor_stop(rl_n64 *m)
{
    n64_dd *d = m->dd;
    cancel(m, &d->motor);
    d->io.head_retracted = true;
    d->io.spindle_stopped = true;
}

static void motor_standby(rl_n64 *m)
{
    n64_dd *d = m->dd;
    cancel(m, &d->motor);
    d->io.head_retracted = true;
    d->io.spindle_stopped = false;
    if (!d->ctl.sleep_off)
        post(m, &d->motor, (uint64_t)(187500000u / 0x17u) * d->ctl.sleep_delay);
}

static void motor_active(rl_n64 *m)
{
    n64_dd *d = m->dd;
    cancel(m, &d->motor);
    d->io.head_retracted = false;
    d->io.spindle_stopped = false;
    if (!d->ctl.standby_off)
        post(m, &d->motor, (uint64_t)(187500000u / 0x17u) * d->ctl.standby_delay);
}

static void motor_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    n64_dd *d = m->dd;
    if (d->io.head_retracted && !d->io.spindle_stopped)
        motor_stop(m);
    else if (!d->io.head_retracted && !d->io.spindle_stopped)
        motor_standby(m);
}

/** @brief Whether the track the heads are on is in the disk type's ROM area. */
static bool track_is_rom(const n64_dd *d)
{
    uint32_t track = d->io.track & 0xFFFu, head = (d->io.track >> 12) & 1u;
    uint32_t pzone = 0;
    for (unsigned n = 0; n < 7; n++)
        if (track >= track_zone[n + 1])
            pzone++;
    pzone += head;
    return pzone <= (uint32_t)d->ctl.disk_type + 2u;
}

static uint32_t sector_offset(const n64_dd *d, uint32_t sector, uint32_t *block_index)
{
    uint32_t block = sector >= 0x5Au, s = sector % 0x5Au;
    uint32_t track = d->io.track & 0xFFFu, head = (d->io.track >> 12) & 1u;
    uint32_t pzone = 0;
    for (unsigned n = 0; n < 7; n++)
        if (track >= track_zone[n + 1])
            pzone++;
    uint32_t in_zone = track - track_zone[pzone];
    pzone += head ? 8u : 0u;
    if (block_index)
        *block_index = ((head * TRACKS + track) * 2u + block) % RL_N64_DD_BLOCKS;
    return zone_start[pzone] + zone_block[pzone] * 2u * in_zone + block * zone_block[pzone] +
           s * ((uint32_t)d->io.secsize_buf + 1u);
}

static uint8_t disk_byte(const n64_dd *d, uint32_t o) { return o < RL_N64_DD_DISK_SIZE ? d->disk[o] : 0; }

static void bm_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    n64_dd *d = m->dd;
    if (!d->bm.start) {
        raise_bm(m, false);
        return;
    }
    d->io.req_user = d->io.req_c2 = false;
    d->micro_error = false;
    d->bm.error = d->bm.c1_single = d->bm.c1_double = false;
    d->err.am = d->err.clock_unlock = d->err.off_track = d->err.overrun = d->err.self_stop = d->err.spindle = false;
    d->err.sector = 0;
    uint32_t block = d->io.sector >= 0x5Au;
    uint32_t sec = d->io.sector - block * 0x5Au;
    uint32_t track = d->io.track & 0xFFFu, head = (d->io.track >> 12) & 1u;
    uint32_t err_at = head * (TRACKS * 2u) + track * 2u + block;
    uint32_t n = (uint32_t)d->io.secsize_buf + 1u;
    if (d->bm.read_mode) {
        if (d->errors && err_at < RL_N64_DD_BLOCKS && d->errors[err_at]) {
            d->bm.c1_single = true;
            d->bm.c1_double = true;
        }
        if (sec < 0x55u) {
            uint32_t o = sector_offset(d, d->io.sector, NULL);
            for (uint32_t i = 0; i < n && i < sizeof d->ds; i++)
                d->ds[i] = disk_byte(d, o + i);
            d->io.req_user = true;
            d->io.sector++;
        } else if (sec < 0x58u) {
            d->io.sector++;
        } else if (sec == 0x58u) {
            d->io.req_c2 = true;
            if (d->bm.block_transfer) {
                d->bm.block_transfer = false;
                d->io.sector = (uint8_t)((1u - block) * 0x5Au);
            } else {
                d->bm.start = false;
            }
        }
    } else {
        if (sec <= 0x55u) {
            if (sec > 0) {
                uint32_t bi;
                uint32_t o = sector_offset(d, (uint8_t)(d->io.sector - 1u), &bi);
                bool changed = false;
                for (uint32_t i = 0; i < n && i < sizeof d->ds; i++)
                    if (o + i < RL_N64_DD_DISK_SIZE && d->disk[o + i] != d->ds[i]) {
                        d->disk[o + i] = d->ds[i];
                        changed = true;
                    }
                if (changed) {
                    d->dirty[bi / 8u] |= (uint8_t)(1u << (bi % 8u));
                    d->touched[bi / 8u] |= (uint8_t)(1u << (bi % 8u));
                    d->any_dirty = true;
                    d->changed = rl_n64_now(m);
                }
            }
            d->io.req_user = true;
        }
        if (sec >= 0x55u) {
            if (d->bm.block_transfer) {
                d->bm.block_transfer = false;
                block = 1u - block;
                d->io.sector = (uint8_t)(block * 0x5Au);
            } else {
                d->io.req_user = false;
                d->bm.start = false;
            }
        }
        d->io.sector++;
    }
    raise_bm(m, true);
}

static void rtc_step(uint8_t *r, unsigned i)
{
    uint8_t n = (uint8_t)(r[i] + 1u);
    if ((n & 0xFu) > 9u)
        n = (uint8_t)((n & 0xF0u) + 0x10u);
    if ((n & 0xF0u) > 0x90u)
        n = 0;
    r[i] = n;
}

static unsigned bcd(uint8_t v) { return (v >> 4) * 10u + (v & 0xFu); }

static uint8_t to_bcd(unsigned v) { return (uint8_t)((v / 10u) << 4 | (v % 10u)); }

static unsigned days_in(unsigned month, unsigned year)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12)
        return 31;
    if (month == 2 && year % 4u == 0)
        return 29;
    return days[month - 1];
}

bool rl_n64_dd_rtc_valid(const uint8_t r[6])
{
    for (unsigned n = 0; n < 6; n++)
        if ((r[n] & 0x0Fu) >= 0x0Au)
            return false;
    if (r[0] >= 0xA0u || r[5] >= 0x60u || r[4] >= 0x60u || r[3] >= 0x24u || r[1] > 0x12u || r[1] < 1 || r[2] < 1)
        return false;
    return r[2] <= to_bcd(days_in(bcd(r[1]), bcd(r[0])));
}

void rl_n64_dd_rtc_second(uint8_t r[6])
{
    if (!rl_n64_dd_rtc_valid(r))
        return;
    rtc_step(r, 5);
    if (r[5] < 0x60u)
        return;
    r[5] = 0;
    rtc_step(r, 4);
    if (r[4] < 0x60u)
        return;
    r[4] = 0;
    rtc_step(r, 3);
    if (r[3] < 0x24u)
        return;
    r[3] = 0;
    rtc_step(r, 2);
    if (r[2] <= to_bcd(days_in(bcd(r[1]), bcd(r[0]))))
        return;
    r[2] = 1;
    rtc_step(r, 1);
    if (r[1] <= 0x12u)
        return;
    r[1] = 1;
    rtc_step(r, 0);
}

static void clock_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    rl_n64_dd_rtc_second(m->dd->rtc);
    post(m, &m->dd->clock, 187500000u);
}

static void mecha_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    n64_dd *d = m->dd;
    if (d->seek) {
        d->seek = false;
        if (d->io.disk_present)
            motor_active(m);
        else
            motor_stop(m);
    }
    d->io.busy = false;
    raise_mecha(m, true);
}

static uint16_t ldh(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static void sth(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint32_t seek_cost(const n64_dd *d, uint32_t to)
{
    uint32_t count = 993000u;
    if (d->io.head_retracted || d->io.spindle_stopped)
        count += 200700000u;
    uint32_t at = d->io.track & 0xFFFu;
    count += 19300u * (to > at ? to - at : at - to);
    return count;
}

static void command(rl_n64 *m, uint16_t cmd)
{
    n64_dd *d = m->dd;
    d->ctl.self_diag = d->ctl.servo_ng = d->ctl.index_gap_ng = d->ctl.timeout = false;
    d->ctl.undefined = d->ctl.invalid_param = false;
    d->io.mecha_error = false;
    d->io.write_protect = false;
    if (d->io.busy)
        return;
    d->io.busy = true;
    uint32_t count = 8000;
    bool has_disk = d->disk != NULL;
    switch (cmd) {
    case 0x00:
        break;
    case 0x01:
    case 0x02:
        if (!has_disk) {
            d->ctl.self_diag = true;
        } else if ((d->io.data >> 12) > 1u || (d->io.data & 0xFFFu) > 0x5D7u) {
            d->ctl.invalid_param = true;
        } else {
            count = seek_cost(d, d->io.data & 0xFFFu);
            d->io.track = d->io.data | 0x6000u;
            bool rom = track_is_rom(d);
            if (cmd == 0x02)
                d->io.write_protect = rom;
            cancel(m, &d->motor);
            d->io.head_retracted = d->io.spindle_stopped = false;
            d->seek = true;
        }
        break;
    case 0x03:
    case 0x05:
        if (!has_disk) {
            d->ctl.self_diag = true;
        } else {
            count = seek_cost(d, 0);
            d->io.track = 0x6000u;
            cancel(m, &d->motor);
            d->io.head_retracted = d->io.spindle_stopped = false;
            d->seek = true;
        }
        break;
    case 0x04:
        if (!d->io.head_retracted || !d->io.spindle_stopped)
            count = 83000000u;
        motor_stop(m);
        break;
    case 0x06:
        d->ctl.standby_off = (d->io.data & 0x0100u) != 0;
        d->ctl.standby_delay = (uint16_t)((d->io.data & 0xFFu) * 0x17u);
        break;
    case 0x07:
        d->ctl.sleep_off = (d->io.data & 0x0100u) != 0;
        d->ctl.sleep_delay = (uint16_t)((d->io.data & 0xFFu) * 0x17u);
        break;
    case 0x08:
        d->io.disk_changed = false;
        break;
    case 0x09:
        d->io.disk_changed = false;
        d->io.reset_state = false;
        break;
    case 0x0A:
        d->io.data = (d->io.data & 1u) ? 0x5300u : 0x0114u;
        break;
    case 0x0B:
        d->ctl.disk_type = (uint8_t)(d->io.data & 0xFu);
        break;
    case 0x0C:
        d->io.data = (uint16_t)((d->io.data & ~0x7Fu) | (uint16_t)d->ctl.self_diag | (uint16_t)d->ctl.servo_ng << 1 |
                                (uint16_t)d->ctl.index_gap_ng << 2 | (uint16_t)d->ctl.timeout << 3 |
                                (uint16_t)d->ctl.undefined << 4 | (uint16_t)d->ctl.invalid_param << 5 |
                                (uint16_t)d->ctl.unknown << 6);
        break;
    case 0x0D:
        if (!has_disk) {
            d->ctl.self_diag = true;
        } else {
            if (!d->io.head_retracted || !d->io.spindle_stopped)
                count = 64000000u;
            motor_standby(m);
        }
        break;
    case 0x0E:
        if (!has_disk)
            d->ctl.self_diag = true;
        break;
    case 0x0F:
    case 0x10:
    case 0x11:
        sth(d->rtc + (cmd - 0x0Fu) * 2u, d->io.data);
        break;
    case 0x12:
    case 0x13:
    case 0x14:
        d->io.data = ldh(d->rtc + (cmd - 0x12u) * 2u);
        break;
    case 0x15:
        if (d->io.data >> 8)
            d->ctl.led_on = (uint8_t)(d->io.data >> 8);
        if (d->io.data & 0xFFu)
            d->ctl.led_off = (uint8_t)d->io.data;
        break;
    case 0x1B:
        d->io.data = 0x0003u;
        break;
    default:
        d->ctl.undefined = true;
        break;
    }
    if (d->ctl.self_diag || d->ctl.servo_ng || d->ctl.index_gap_ng || d->ctl.timeout || d->ctl.undefined ||
        d->ctl.invalid_param || d->io.write_protect)
        d->io.mecha_error = true;
    post(m, &d->mecha, count);
}

static void power(rl_n64 *m)
{
    n64_dd *d = m->dd;
    memset(d->c2, 0, sizeof d->c2);
    memset(d->ds, 0, sizeof d->ds);
    memset(d->ms, 0, sizeof d->ms);
    d->mecha_line = d->bm_line = false;
    memset(&d->ctl, 0, sizeof d->ctl);
    d->ctl.standby_delay = 3u * 0x17u;
    d->ctl.sleep_delay = 0x17u;
    d->ctl.led_on = d->ctl.led_off = 4;
    memset(&d->io, 0, sizeof d->io);
    memset(&d->bm, 0, sizeof d->bm);
    memset(&d->err, 0, sizeof d->err);
    d->micro_enable = d->micro_error = false;
    d->seek = false;
    d->io.reset_state = true;
    d->io.disk_changed = true;
    d->io.disk_present = d->disk != NULL;
    d->io.id = 3;
    if (d->ipl && d->ipl_len > 0x3E && !memcmp(d->ipl + 0x3B, "NDXJ", 4))
        d->io.id = 4;
    motor_stop(m);
    post(m, &d->clock, 187500000u);
    cancel(m, &d->mecha);
    cancel(m, &d->bm_ev);
    poll_line(m);
}

static uint16_t asic_read(rl_n64 *m, uint32_t a)
{
    n64_dd *d = m->dd;
    uint16_t v = 0;
    switch ((a & 0x7Fu) >> 1) {
    case 0:
        v = d->io.data;
        break;
    case 4:
        v = (uint16_t)((unsigned)d->io.disk_changed | (unsigned)d->io.mecha_error << 1 |
                       (unsigned)d->io.write_protect << 2 | (unsigned)d->io.head_retracted << 3 |
                       (unsigned)d->io.spindle_stopped << 4 | (unsigned)d->io.reset_state << 6 |
                       (unsigned)d->io.busy << 7 | (unsigned)d->io.disk_present << 8 | (unsigned)d->mecha_line << 9 |
                       (unsigned)d->bm_line << 10 | (unsigned)d->bm.error << 11 | (unsigned)d->io.req_c2 << 12 |
                       (unsigned)d->io.req_user << 14);
        if (d->bm_line) {
            post(m, &d->bm_ev, 38000u + (d->io.track & 0xFFFu) / 15u);
            raise_bm(m, false);
        }
        break;
    case 6:
        v = d->io.track;
        break;
    case 8:
        v = (uint16_t)((unsigned)d->bm.c1_error | (unsigned)d->bm.c1_single << 5 | (unsigned)d->bm.c1_double << 6 |
                       (unsigned)d->bm.c1_correct << 7 | (unsigned)d->bm.block_transfer << 8 |
                       (unsigned)d->micro_error << 9 | (unsigned)d->bm.error << 10 | (unsigned)d->bm.start << 15);
        break;
    case 10:
        v = (uint16_t)(d->err.sector | (unsigned)d->err.self_stop << 8 | (unsigned)d->err.clock_unlock << 9 |
                       (unsigned)!d->io.disk_present << 10 | (unsigned)d->err.off_track << 11 |
                       (unsigned)d->err.overrun << 12 | (unsigned)d->err.spindle << 13 |
                       (unsigned)d->micro_error << 14 | (unsigned)d->err.am << 15);
        break;
    case 14:
        v = (uint16_t)(d->io.sector << 8 | 0xC3u);
        break;
    case 20:
        v = d->io.secsize_buf;
        break;
    case 24:
        v = (uint16_t)(d->io.secsize | d->io.sec_block << 8);
        break;
    case 32:
        v = d->io.id;
        break;
    default:
        break;
    }
    return v;
}

static void asic_write(rl_n64 *m, uint32_t a, uint16_t v)
{
    n64_dd *d = m->dd;
    switch ((a & 0x7Fu) >> 1) {
    case 0:
        d->io.data = v;
        break;
    case 4:
        command(m, v);
        break;
    case 8:
        d->bm.reset |= (v >> 12) & 1u;
        d->bm.read_mode = (v >> 14) & 1u;
        d->bm.no_or = (v >> 11) & 1u;
        d->bm.no_c1 = (v >> 10) & 1u;
        d->bm.block_transfer = (v >> 9) & 1u;
        if (v & 0x100u)
            raise_mecha(m, false);
        d->io.sector = (uint8_t)v;
        if (!(v & 0x1000u) && d->bm.reset) {
            d->bm.start = d->bm.error = false;
            d->io.req_user = d->io.req_c2 = false;
            d->bm.reset = false;
            raise_bm(m, false);
        }
        if ((v & 0x8000u) && d->disk) {
            d->bm.start = true;
            post(m, &d->bm_ev, 50000u + (d->io.track & 0xFFFu) / 15u);
        }
        break;
    case 12:
        d->micro_enable = (v >> 14) & 1u;
        break;
    case 16:
        if (v == 0xAAAAu)
            power(m);
        break;
    case 20:
        d->io.secsize_buf = (uint8_t)v;
        break;
    case 22:
        d->io.secsize = (uint8_t)v;
        d->io.sec_block = (uint8_t)(v >> 8);
        break;
    default:
        break;
    }
}

bool rl_n64_dd_select(rl_n64 *m, uint32_t a)
{
    n64_dd *d = m->dd;
    if (!d || a < C2_BASE)
        return false;
    if (a < DS_BASE) {
        d->view = VIEW_C2;
        d->off = a & 0x3FFu;
    } else if (a < ASIC_BASE) {
        d->view = VIEW_DS;
        d->off = a & 0xFFu;
    } else if (a < MS_BASE) {
        d->view = VIEW_ASIC;
        d->off = a;
    } else if (a < MS_END) {
        d->view = VIEW_MS;
        d->off = a & 0x3Fu;
    } else if (a >= IPL_BASE && a < IPL_END && d->ipl) {
        d->view = VIEW_IPL;
        d->off = a - IPL_BASE;
    } else {
        return false;
    }
    return true;
}

static uint8_t *mem_of(n64_dd *d, uint32_t *size)
{
    switch (d->view) {
    case VIEW_C2:
        *size = sizeof d->c2;
        return d->c2;
    case VIEW_DS:
        *size = sizeof d->ds;
        return d->ds;
    default:
        *size = sizeof d->ms;
        return d->ms;
    }
}

uint16_t rl_n64_dd_read_half(rl_n64 *m)
{
    n64_dd *d = m->dd;
    uint16_t v;
    if (d->view == VIEW_ASIC) {
        v = asic_read(m, d->off);
    } else if (d->view == VIEW_IPL) {
        uint32_t o = d->off;
        v = (uint16_t)((o < d->ipl_len ? d->ipl[o] : 0) << 8 | (o + 1 < d->ipl_len ? d->ipl[o + 1] : 0));
    } else {
        uint32_t size;
        uint8_t *p = mem_of(d, &size);
        uint32_t o = d->off & (size - 1u) & ~1u;
        v = ldh(p + o);
    }
    d->off += 2;
    return v;
}

void rl_n64_dd_write_half(rl_n64 *m, uint16_t v)
{
    n64_dd *d = m->dd;
    if (d->view == VIEW_ASIC) {
        asic_write(m, d->off, v);
    } else if (d->view != VIEW_IPL) {
        uint32_t size;
        uint8_t *p = mem_of(d, &size);
        sth(p + (d->off & (size - 1u) & ~1u), v);
    }
    d->off += 2;
}

static void swap_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)when;
    rl_n64 *m = e->opaque;
    n64_dd *d = m->dd;
    uint8_t *disk = d->swap_disk;
    d->swap_disk = NULL;
    if (!disk)
        return;
    uint8_t rtc[6];
    memcpy(rtc, d->rtc, sizeof rtc);
    rl_n64_dd_insert(m, disk, d->swap_errors);
    d->swap_errors = NULL;
    if (d->swap_hook)
        d->swap_hook(d->swap_user, m);
    memcpy(d->rtc, rtc, sizeof rtc);
}

static void start(rl_n64 *m)
{
    n64_dd *d = m->dd;
    d->mecha.fire = mecha_fire;
    d->bm_ev.fire = bm_fire;
    d->motor.fire = motor_fire;
    d->clock.fire = clock_fire;
    d->swap_ev.fire = swap_fire;
    d->mecha.opaque = d->bm_ev.opaque = d->motor.opaque = d->clock.opaque = d->swap_ev.opaque = m;
    power(m);
}

void rl_n64_dd_sched(rl_n64 *m)
{
    if (m->dd)
        start(m);
}

void rl_n64_dd_detach(rl_n64 *m)
{
    n64_dd *d = m->dd;
    if (!d || !m->s)
        return;
    rl_sched_cancel(m->s, &d->mecha);
    rl_sched_cancel(m->s, &d->bm_ev);
    rl_sched_cancel(m->s, &d->motor);
    rl_sched_cancel(m->s, &d->clock);
    rl_sched_cancel(m->s, &d->swap_ev);
}

int rl_n64_dd_attach(rl_n64 *m, const uint8_t *ipl, size_t ipl_len)
{
    if (!m || m->dd || (ipl && ipl_len > IPL_END - IPL_BASE))
        return -1;
    n64_dd *d = calloc(1, sizeof *d);
    if (!d)
        return -1;
    d->ipl = ipl;
    d->ipl_len = ipl ? ipl_len : 0;
    d->rtc[0] = 0x00;
    d->rtc[1] = 0x01;
    d->rtc[2] = 0x01;
    m->dd = d;
    start(m);
    return 0;
}

void rl_n64_dd_free(rl_n64 *m)
{
    rl_n64_dd_detach(m);
    free(m->dd);
    m->dd = NULL;
}

int rl_n64_dd_insert(rl_n64 *m, uint8_t *disk, const uint8_t *errors)
{
    n64_dd *d = m ? m->dd : NULL;
    if (!d || !disk)
        return -1;
    d->disk = disk;
    d->errors = errors;
    memset(d->dirty, 0, sizeof d->dirty);
    memset(d->touched, 0, sizeof d->touched);
    d->any_dirty = false;
    d->io.disk_changed = true;
    d->io.disk_present = true;
    return 0;
}

void rl_n64_dd_eject(rl_n64 *m)
{
    n64_dd *d = m ? m->dd : NULL;
    if (!d)
        return;
    d->disk = NULL;
    d->errors = NULL;
    d->io.disk_present = false;
    d->io.disk_changed = true;
    if (d->io.busy)
        d->io.mecha_error = true;
    if (d->bm.start) {
        d->bm.start = false;
        d->bm.error = true;
    }
    motor_stop(m);
}

int rl_n64_dd_swap(rl_n64 *m, uint8_t *next, const uint8_t *errors, uint64_t delay)
{
    n64_dd *d = m ? m->dd : NULL;
    if (!d || !next || !m->s)
        return -1;
    rl_n64_dd_eject(m);
    d->swap_disk = next;
    d->swap_errors = errors;
    rl_sched_cancel(m->s, &d->swap_ev);
    rl_sched_post(m->s, &d->swap_ev, rl_n64_now(m) + delay);
    return 0;
}

bool rl_n64_dd_swapping(const rl_n64 *m) { return m && m->dd && m->dd->swap_disk; }

void rl_n64_dd_swap_hook(rl_n64 *m, void (*hook)(void *user, rl_n64 *m), void *user)
{
    if (m && m->dd) {
        m->dd->swap_hook = hook;
        m->dd->swap_user = user;
    }
}

void rl_n64_dd_rtc_set(rl_n64 *m, const uint8_t bcd6[6])
{
    if (m && m->dd)
        memcpy(m->dd->rtc, bcd6, 6);
}

void rl_n64_dd_rtc_get(const rl_n64 *m, uint8_t bcd6[6])
{
    if (m && m->dd)
        memcpy(bcd6, m->dd->rtc, 6);
}

bool rl_n64_dd_block_dirty(const rl_n64 *m, uint32_t block)
{
    const n64_dd *d = m ? m->dd : NULL;
    return d && block < RL_N64_DD_BLOCKS && (d->dirty[block / 8u] >> (block % 8u) & 1u);
}

bool rl_n64_dd_dirty(const rl_n64 *m) { return m && m->dd && m->dd->any_dirty; }

uint64_t rl_n64_dd_changed(const rl_n64 *m) { return m && m->dd ? m->dd->changed : 0; }

void rl_n64_dd_clean(rl_n64 *m)
{
    if (m && m->dd) {
        memset(m->dd->dirty, 0, sizeof m->dd->dirty);
        m->dd->any_dirty = false;
    }
}

bool rl_n64_dd_block_span(uint32_t block, uint32_t *offset, uint32_t *len)
{
    if (block >= RL_N64_DD_BLOCKS)
        return false;
    uint32_t b = block & 1u, t = block / 2u;
    uint32_t head = t / TRACKS, track = t % TRACKS;
    uint32_t pzone = 0;
    for (unsigned n = 0; n < 7; n++)
        if (track >= track_zone[n + 1])
            pzone++;
    uint32_t in_zone = track - track_zone[pzone];
    pzone += head ? 8u : 0u;
    *len = zone_block[pzone];
    *offset = zone_start[pzone] + zone_block[pzone] * (2u * in_zone + b);
    return *offset + *len <= RL_N64_DD_DISK_SIZE;
}
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static const uint8_t save_magic[8] = {'R', 'L', '6', '4', 'D', 'D', 0, 1};

int rl_n64_dd_save_write(rl_n64 *m, const char *path, uint64_t host_time)
{
    n64_dd *d = m ? m->dd : NULL;
    if (!d || !d->disk)
        return -1;
    size_t len = 28;
    uint32_t count = 0;
    for (uint32_t b = 0; b < RL_N64_DD_BLOCKS; b++) {
        uint32_t off, n;
        if ((d->touched[b / 8u] >> (b % 8u) & 1u) && rl_n64_dd_block_span(b, &off, &n)) {
            len += 8u + n;
            count++;
        }
    }
    uint8_t *buf = malloc(len);
    if (!buf)
        return -1;
    memcpy(buf, save_magic, 8);
    memcpy(buf + 8, d->rtc, 6);
    buf[14] = buf[15] = 0;
    put32(buf + 16, (uint32_t)(host_time >> 32));
    put32(buf + 20, (uint32_t)host_time);
    put32(buf + 24, count);
    size_t at = 28;
    for (uint32_t b = 0; b < RL_N64_DD_BLOCKS; b++) {
        uint32_t off, n;
        if (!(d->touched[b / 8u] >> (b % 8u) & 1u) || !rl_n64_dd_block_span(b, &off, &n))
            continue;
        put32(buf + at, b);
        put32(buf + at + 4, n);
        memcpy(buf + at + 8, d->disk + off, n);
        at += 8u + n;
    }
    bool ok = rl_n64_write_file(path, buf, len);
    free(buf);
    if (!ok)
        return -1;
    memset(d->dirty, 0, sizeof d->dirty);
    d->any_dirty = false;
    return (int)count;
}

int rl_n64_dd_save_load(rl_n64 *m, const char *path, uint64_t host_time)
{
    n64_dd *d = m ? m->dd : NULL;
    if (!d || !d->disk)
        return -1;
    FILE *f = rl_file_save_open(path);
    if (!f)
        return 0;
    uint8_t head[28];
    int rc = -1;
    uint8_t *blk = malloc(0x4D08u);
    if (!blk || fread(head, 1, sizeof head, f) != sizeof head || memcmp(head, save_magic, 8))
        goto out;
    uint32_t count = get32(head + 24);
    for (uint32_t i = 0; i < count; i++) {
        uint8_t rec[8];
        uint32_t off, n;
        if (fread(rec, 1, 8, f) != 8)
            goto out;
        uint32_t b = get32(rec);
        if (!rl_n64_dd_block_span(b, &off, &n) || get32(rec + 4) != n || fread(blk, 1, n, f) != n)
            goto out;
        memcpy(d->disk + off, blk, n);
        d->touched[b / 8u] |= (uint8_t)(1u << (b % 8u));
    }
    uint8_t rtc[6];
    memcpy(rtc, head + 8, 6);
    uint64_t saved = (uint64_t)get32(head + 16) << 32 | get32(head + 20);
    if (rl_n64_dd_rtc_valid(rtc)) {
        uint64_t gone = host_time > saved ? host_time - saved : 0;
        if (gone > UINT64_C(400) * 366u * 86400u)
            gone = UINT64_C(400) * 366u * 86400u;
        for (uint64_t s = 0; s < gone; s++)
            rl_n64_dd_rtc_second(rtc);
        memcpy(d->rtc, rtc, 6);
    }
    rc = (int)count;
out:
    free(blk);
    fclose(f);
    return rc;
}

bool rl_n64_dd_save_name(char *out, size_t size, const char *first, const char *sha)
{
    if (!out || !size || !first)
        return false;
    size_t n = strlen(first);
    if (!sha || !*sha)
        return (size_t)snprintf(out, size, "%s", first) < size;
    if (n >= 4 && !strcmp(first + n - 4, ".ndr"))
        n -= 4;
    return (size_t)snprintf(out, size, "%.*s.%.12s.ndr", (int)n, first, sha) < size;
}

int rl_n64_dd_save_poll(rl_n64 *m, const char *path, uint64_t quiet, uint64_t host_time)
{
    if (!rl_n64_dd_dirty(m) || rl_n64_now(m) < rl_n64_dd_changed(m) + quiet)
        return 0;
    return rl_n64_dd_save_write(m, path, host_time) < 0 ? -1 : 1;
}
bool rl_n64_dd_boot(rl_n64 *m, const rl_n64_dd_boot_copy *copies, uint32_t count)
{
    n64_dd *d = m ? m->dd : NULL;
    if (!d || !d->disk)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        const rl_n64_dd_boot_copy *c = &copies[i];
        if (c->offset > RL_N64_DD_DISK_SIZE || c->len > RL_N64_DD_DISK_SIZE - c->offset)
            return false;
        uint32_t dram = c->dram & 0x1FFFFFFFu;
        if (dram > m->rdram_size || c->len > m->rdram_size - dram)
            return false;
        rl_n64_rdram_put(m, dram, d->disk + c->offset, c->len);
        rl_n64_code_written(m, dram, c->len);
    }
    rl_n64_wr32(m, 0x318u, m->rdram_size);
    return true;
}