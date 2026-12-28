/**
 * @file cdd.c
 * @brief The Sega CD drive: the command and status nibbles, the 75 Hz tick,
 * seeking, playback into the CD controller and the CD-DA DAC.
 *
 * Ported from ares (md/mcd/cdd.cpp, io-internal.cpp, mcd.hpp, and
 * nall/cd/session.hpp). It carries this notice:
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
#include "cdd.h"

#include <math.h>
#include <string.h>

#define MSF_FRAMES (100 * 60 * 75)
#define LEAD_IN_LBA (-SEGACD_CDD_LEAD_IN + SEGACD_CDD_PREGAP)
#define LEAD_IN_END (-SEGACD_CDD_PREGAP - 1)

typedef struct msf {
    uint8_t minute, second, frame;
} msf;

static msf msf_from_frames(int32_t frames)
{
    msf m = { 0, 0, 0 };
    if (frames < 0)
        frames += MSF_FRAMES;
    if (frames < 0 || frames >= MSF_FRAMES)
        return m;
    m.minute = (uint8_t)(frames / (75 * 60) % 100);
    m.second = (uint8_t)(frames / 75 % 60);
    m.frame = (uint8_t)(frames % 75);
    return m;
}

static msf msf_from_lba(int32_t lba)
{
    return msf_from_frames(lba + SEGACD_CDD_PREGAP);
}

static int32_t msf_to_lba(uint32_t minute, uint32_t second, uint32_t frame)
{
    if (minute > 99 || second > 59 || frame > 74)
        return MSF_FRAMES;
    int32_t frames = (int32_t)(minute * 60 * 75 + second * 75 + frame);
    if (minute >= 90)
        frames -= MSF_FRAMES;
    return frames - SEGACD_CDD_PREGAP;
}

static bool in_lead_in(const segacd_cdd *d, int32_t lba)
{
    return d->loaded && lba >= LEAD_IN_LBA && lba <= LEAD_IN_END;
}

static bool in_lead_out(const segacd_cdd *d, int32_t lba)
{
    return d->loaded && lba >= d->toc.lead_out && lba < d->toc.lead_out + SEGACD_CDD_LEAD_OUT;
}

static int32_t track_start(const segacd_cdd *d, uint8_t track)
{
    if (track < 1 || track > d->toc.count)
        return 0;
    return d->toc.track[track - 1].lba;
}

uint8_t segacd_cdd_track_at(const segacd_cdd *d, int32_t lba)
{
    if (!d->loaded)
        return 0;
    for (uint8_t t = 1; t <= d->toc.count; t++) {
        int32_t lo = t == 1 ? -SEGACD_CDD_PREGAP : d->toc.track[t - 1].lba;
        int32_t hi = t == d->toc.count ? d->toc.lead_out : d->toc.track[t].lba;
        if (lba >= lo && lba < hi)
            return t;
    }
    return 0;
}

bool segacd_cdd_track_is_data(const segacd_cdd *d, uint8_t track)
{
    if (!d->loaded || track < 1 || track > d->toc.count)
        return false;
    return d->toc.track[track - 1].type == SEGACD_TRACK_DATA;
}

static bool track_is_audio(const segacd_cdd *d, uint8_t track)
{
    if (!d->loaded || track < 1 || track > d->toc.count)
        return false;
    return d->toc.track[track - 1].type == SEGACD_TRACK_AUDIO;
}

static void raise_line(segacd_irq_line *l)
{
    if (!l->pending)
        l->pending = l->enable;
}

static uint8_t nibble_sum(const uint8_t n[10])
{
    uint8_t s = 0;
    for (int i = 0; i < 9; i++)
        s = (uint8_t)(s + (n[i] & 0xFu));
    return (uint8_t)(~s & 0xFu);
}

/// coverage: segacd/modes cdd.checksum
bool segacd_cdd_checksum_ok(const uint8_t n[10])
{
    return nibble_sum(n) == (n[9] & 0xFu);
}

void segacd_cdd_checksum(uint8_t n[10])
{
    n[9] = nibble_sum(n);
}

static double position(const segacd_cdd *d, int32_t sector)
{
    const double sectors = 7500.0 + 330000.0 + 6750.0;
    const double radius = 0.058 - 0.024;
    const double inner = 0.024 * 0.024;
    const double outer = 0.058 * 0.058;
    double s = (double)sector + (d->loaded ? LEAD_IN_LBA : 0);
    return sqrt(s / sectors * (outer - inner) + inner) / radius;
}

/// coverage: segacd/modes cdd.toc cdd.nodisc
void segacd_cdd_insert(segacd_cdd *d, const segacd_disc_ops *disc)
{
    memset(&d->toc, 0, sizeof d->toc);
    d->loaded = false;
    d->tray_open = false;
    d->raw_lba = INT32_MIN;
    if (disc)
        d->disc = *disc;
    else
        memset(&d->disc, 0, sizeof d->disc);
    if (d->disc.toc && d->disc.toc(d->disc.user, &d->toc) && d->toc.count >= 1 &&
        d->toc.count <= SEGACD_CDD_TRACKS)
        d->loaded = true;
    d->sample = 0;
    d->track = 0;
    if (!d->loaded) {
        memset(&d->toc, 0, sizeof d->toc);
        d->status_code = SEGACD_CDD_NO_DISC;
        d->sector = 0;
        return;
    }
    d->status_code = SEGACD_CDD_READING_TOC;
    d->sector = LEAD_IN_LBA;
}

void segacd_cdd_eject(segacd_cdd *d)
{
    memset(&d->toc, 0, sizeof d->toc);
    memset(&d->disc, 0, sizeof d->disc);
    d->loaded = false;
    d->raw_lba = INT32_MIN;
    d->status_code = SEGACD_CDD_NO_DISC;
    d->sector = 0;
    d->sample = 0;
    d->track = 0;
}

void segacd_cdd_reset(segacd_cdd *d, const segacd_disc_ops *disc)
{
    segacd_cdc *cdc = d->cdc;
    segacd_cdda *dac = d->dac;
    memset(d, 0, sizeof *d);
    d->cdc = cdc;
    d->dac = dac;
    if (dac)
        segacd_cdda_reset(dac);
    segacd_cdd_insert(d, disc);
    segacd_cdd_checksum(d->status);
}

static void advance(segacd_cdd *d, int32_t step)
{
    uint8_t t = segacd_cdd_track_at(d, d->sector + step);
    if (t) {
        d->track = t;
        d->sector += step;
        d->sample = 0;
        return;
    }
    if (d->sector + step < 0) {
        d->status_code = SEGACD_CDD_LEAD_IN_AREA;
        d->track = 0xA0;
    } else {
        /// coverage: segacd/commands status:0xc
        d->status_code = SEGACD_CDD_LEAD_OUT_AREA;
        d->track = 0xAA;
        d->sector = d->toc.lead_out;
        d->sample = 0;
    }
}

static bool read_sector(segacd_cdd *d, int32_t lba)
{
    if (d->raw_lba == lba)
        return true;
    d->edc_verified = false;
    if (!d->disc.read_raw || !d->disc.read_raw(d->disc.user, lba, d->raw, &d->edc_verified)) {
        d->raw_lba = INT32_MIN;
        return false;
    }
    d->raw_lba = lba;
    return true;
}

static uint8_t bcd(unsigned n)
{
    return (uint8_t)((n / 10u) << 4 | n % 10u);
}

static void synthesize_subcode(const segacd_cdd *d, uint8_t symbols[96])
{
    int32_t relative = d->sector - track_start(d, d->track);
    bool pregap = relative < 0;
    msf r = msf_from_frames(pregap ? -relative : relative);
    msf a = msf_from_lba(d->sector);
    uint8_t q[12] = {segacd_cdd_track_is_data(d, d->track) ? 0x41 : 0x01,
                     bcd(d->track), !pregap, bcd(r.minute), bcd(r.second), bcd(r.frame),
                     0, bcd(a.minute), bcd(a.second), bcd(a.frame), 0, 0};
    uint16_t crc = 0;
    for (unsigned i = 0; i < 10; i++) {
        crc ^= (unsigned)q[i] << 8;
        for (unsigned bit = 0; bit < 8; bit++)
            crc = (uint16_t)((unsigned)crc << 1 ^ ((crc & 0x8000u) ? 0x1021u : 0));
    }
    crc = (uint16_t)~crc;
    q[10] = (uint8_t)(crc >> 8);
    q[11] = (uint8_t)crc;
    for (unsigned i = 0; i < 96; i++)
        symbols[i] = (uint8_t)((pregap ? 0x80u : 0) | ((q[i / 8u] >> (7u - i % 8u)) & 1u) << 6);
}

/// coverage: segacd/modes subcode.buffer subcode.cdg
static void load_subcode(segacd_cdd *d)
{
    uint8_t symbols[96];
    if (!d->loaded || !segacd_cdd_track_at(d, d->sector))
        return;
    if (!d->disc.read_subcode || !d->disc.read_subcode(d->disc.user, d->sector, symbols))
        synthesize_subcode(d, symbols);
    d->subcode_address = (d->subcode_address + 98u) & 0x7Eu;
    unsigned first = d->subcode_address / 2u;
    for (unsigned i = 0; i < 48; i++)
        d->subcode[(first + i) & 63u] = (uint16_t)(symbols[2u * i] << 8 | symbols[2u * i + 1u]);
    d->subcode_pending = true;
}

void segacd_cdd_tick(segacd_cdd *d)
{
    if (!d->host_clock)
        return;
    d->ticks++;
    if (d->status_pending) {
        d->status_pending = false;
        raise_line(&d->irq);
    }
    /// coverage: segacd/commands status:0x0 status:0x1 status:0x2 status:0x3 status:0x4 status:0x5 status:0x6 status:0x7 status:0x9 status:0xa status:0xb status:0xe
    switch (d->status_code) {
    case SEGACD_CDD_STOPPED:
        d->status_code = d->loaded ? SEGACD_CDD_READING_TOC : SEGACD_CDD_NO_DISC;
        d->sector = 0;
        d->sample = 0;
        d->track = 0;
        break;
    case SEGACD_CDD_READING_TOC:
        d->sector++;
        if (!in_lead_in(d, d->sector)) {
            d->status_code = SEGACD_CDD_PAUSED;
            uint8_t t = segacd_cdd_track_at(d, d->sector);
            if (t)
                d->track = t;
            d->toc_read = true;
        }
        break;
    case SEGACD_CDD_PLAYING:
        if (track_is_audio(d, d->track))
            break;
        load_subcode(d);
        if (d->cdc) {
            int32_t following = d->sector + 1;
            const uint8_t *raw = read_sector(d, d->sector) ? d->raw : NULL;
            segacd_cdc_decode_source(d->cdc, d->sector, raw, d->edc_verified);
            uint8_t next = segacd_cdd_track_at(d, following);
            bool data = d->cdc->decoder.enable && next && segacd_cdd_track_is_data(d, next);
            segacd_cdc_preview(d->cdc, data && read_sector(d, following) ? d->raw : NULL);
        }
        advance(d, 1);
        break;
    case SEGACD_CDD_SCANNING:
        advance(d, d->scan * SEGACD_CDD_SCAN_STEP);
        break;
    case SEGACD_CDD_TRAY_MOVING:
        if (d->tray_open) {
            d->status_code = SEGACD_CDD_DOOR_OPENED;
        } else {
            segacd_disc_ops disc = d->disc;
            segacd_cdd_insert(d, &disc);
        }
        break;
    case SEGACD_CDD_TRACKING:
    case SEGACD_CDD_SEEKING: {
        if (d->latency && --d->latency)
            break;
        d->status_code = d->seeking;
        uint8_t t = segacd_cdd_track_at(d, d->sector);
        if (t)
            d->track = t;
        break;
    }
    }
}

void segacd_cdd_sample(segacd_cdd *d)
{
    int16_t l = 0, r = 0;
    if (d->status_code == SEGACD_CDD_PLAYING && track_is_audio(d, d->track)) {
        if (!d->sample && d->host_clock)
            load_subcode(d);
        if (read_sector(d, d->sector)) {
            const uint8_t *p = d->raw + d->sample;
            l = (int16_t)(uint16_t)(p[0] | p[1] << 8);
            r = (int16_t)(uint16_t)(p[2] | p[3] << 8);
        }
        d->sample = (uint16_t)(d->sample + 4);
        if (d->sample >= SEGACD_SECTOR)
            advance(d, 1);
    }
    if (d->dac)
        segacd_cdda_frame(d->dac, l, r);
}

void segacd_cdd_step(segacd_cdd *d, uint32_t clocks)
{
    d->divider += clocks;
    while (d->divider >= SEGACD_CDD_DIVIDER) {
        d->divider -= SEGACD_CDD_DIVIDER;
        if (++d->counter >= SEGACD_CDD_COUNTER) {
            d->counter = 0;
            segacd_cdd_tick(d);
        }
    }
    d->pcm += (uint64_t)clocks * SEGACD_CDDA_RATE;
    while (d->pcm >= SEGACD_SUB_HZ) {
        d->pcm -= SEGACD_SUB_HZ;
        segacd_cdd_sample(d);
    }
}

static void report(segacd_cdd *d, uint8_t kind, msf m, uint8_t last)
{
    d->status[1] = kind;
    d->status[2] = m.minute / 10;
    d->status[3] = m.minute % 10;
    d->status[4] = m.second / 10;
    d->status[5] = m.second % 10;
    d->status[6] = m.frame / 10;
    d->status[7] = m.frame % 10;
    d->status[8] = last;
}

static void report_blank(segacd_cdd *d, uint8_t kind)
{
    msf zero = { 0, 0, 0 };
    report(d, kind, zero, 0);
}

static void request(segacd_cdd *d)
{
    uint8_t kind = d->command[3];
    /// coverage:region segacd/commands kind=cases prefix=req:
    switch (kind) {
    case SEGACD_CDD_REQ_ABSOLUTE:
        report(d, kind, msf_from_lba(d->sector), (uint8_t)(segacd_cdd_track_is_data(d, d->track) << 2));
        break;
    case SEGACD_CDD_REQ_RELATIVE:
        report(d, kind, msf_from_frames(d->sector - track_start(d, d->track)),
               (uint8_t)(segacd_cdd_track_is_data(d, d->track) << 2));
        break;
    case SEGACD_CDD_REQ_TRACK:
        report_blank(d, kind);
        d->status[2] = (d->track / 10) & 0xFu;
        d->status[3] = d->track % 10;
        if (in_lead_in(d, d->sector))
            d->status[2] = d->status[3] = 0x0;
        if (in_lead_out(d, d->sector))
            d->status[2] = d->status[3] = 0xA;
        break;
    case SEGACD_CDD_REQ_LENGTH:
        report(d, kind, msf_from_lba(d->loaded ? d->toc.lead_out : 0), 0);
        break;
    case SEGACD_CDD_REQ_TRACKS: {
        uint8_t first = d->loaded ? 1 : 0xFF;
        uint8_t last = d->loaded ? d->toc.count : 0xFF;
        report_blank(d, kind);
        d->status[2] = (first / 10) & 0xFu;
        d->status[3] = first % 10;
        d->status[4] = (last / 10) & 0xFu;
        d->status[5] = last % 10;
        break;
    }
    case SEGACD_CDD_REQ_TRACK_START: {
        if (d->command[4] > 9 || d->command[5] > 9)
            break;
        uint8_t t = (uint8_t)(d->command[4] * 10 + d->command[5]);
        report(d, kind, msf_from_lba(track_start(d, t)), t % 10);
        if (segacd_cdd_track_is_data(d, t))
            d->status[6] |= 0x8;
        break;
    }
    case SEGACD_CDD_REQ_ERROR:
        report_blank(d, kind);
        break;
    }
    /// coverage:end
}

/// coverage: segacd/modes cdd.play
static void seek_to(segacd_cdd *d, int32_t lba, uint8_t then)
{
    d->counter = 0;
    d->status_code = SEGACD_CDD_SEEKING;
    d->seeking = then;
    d->latency = (uint16_t)(11 + 112.5 * fabs(position(d, d->sector) - position(d, lba)));
    d->sector = lba;
    d->sample = 0;
    report_blank(d, 0xF);
}

static void seek(segacd_cdd *d, uint8_t then)
{
    uint32_t minute = d->command[2] * 10u + d->command[3];
    uint32_t second = d->command[4] * 10u + d->command[5];
    uint32_t frame = d->command[6] * 10u + d->command[7];
    seek_to(d, msf_to_lba(minute, second, frame) - 3, then);
}

static void resume(segacd_cdd *d, uint8_t status)
{
    if (d->status_code == SEGACD_CDD_SEEKING)
        d->seeking = status;
    else
        d->status_code = status;
}

/// coverage: segacd/modes cdd.tray
void segacd_cdd_process(segacd_cdd *d)
{
    if (!segacd_cdd_checksum_ok(d->command)) {
        d->status_code = SEGACD_CDD_CHECKSUM_ERROR;
    } else {
        /// coverage:region segacd/commands kind=cases prefix=cmd:
        switch (d->command[0]) {
        case SEGACD_CDD_CMD_IDLE:
            if (!d->latency && d->status[1] == 0xF) {
                d->status[1] = 0x2;
                d->status[2] = (d->track / 10) & 0xFu;
                d->status[3] = d->track % 10;
            }
            break;
        case SEGACD_CDD_CMD_STOP:
            d->status_code = d->loaded ? SEGACD_CDD_STOPPED : SEGACD_CDD_NO_DISC;
            report_blank(d, 0);
            break;
        case SEGACD_CDD_CMD_REQUEST:
            request(d);
            break;
        case SEGACD_CDD_CMD_SEEK_PLAY:
            seek(d, SEGACD_CDD_PLAYING);
            break;
        case SEGACD_CDD_CMD_SEEK_PAUSE:
            seek(d, SEGACD_CDD_PAUSED);
            break;
        case SEGACD_CDD_CMD_PAUSE:
            resume(d, SEGACD_CDD_PAUSED);
            break;
        case SEGACD_CDD_CMD_PLAY:
            resume(d, SEGACD_CDD_PLAYING);
            break;
        case SEGACD_CDD_CMD_FORWARD:
        case SEGACD_CDD_CMD_REVERSE:
            if (!d->loaded) {
                d->status_code = SEGACD_CDD_NO_DISC;
                break;
            }
            d->scan = d->command[0] == SEGACD_CDD_CMD_FORWARD ? 1 : -1;
            d->status_code = SEGACD_CDD_SCANNING;
            d->sample = 0;
            break;
        case SEGACD_CDD_CMD_TRACK_SKIP:
            d->counter = 0;
            d->status_code = SEGACD_CDD_TRACKING;
            d->seeking = SEGACD_CDD_PAUSED;
            d->latency = 0;
            d->sample = 0;
            report_blank(d, 0xF);
            break;
        case SEGACD_CDD_CMD_TRACK_CUE: {
            unsigned hi = d->command[2], lo = d->command[3];
            unsigned track = 10u * hi + lo;
            if (!d->loaded)
                d->status_code = SEGACD_CDD_NO_DISC;
            else if (hi > 9 || lo > 9 || track == 0 || track > d->toc.count)
                d->status_code = SEGACD_CDD_COMMAND_ERROR;
            else
                seek_to(d, track_start(d, (uint8_t)track), SEGACD_CDD_PLAYING);
            break;
        }
        case SEGACD_CDD_CMD_DOOR_OPEN:
            d->tray_open = true;
            d->status_code = SEGACD_CDD_TRAY_MOVING;
            report_blank(d, 0);
            break;
        case SEGACD_CDD_CMD_DOOR_CLOSE:
            if (d->tray_open || d->status_code == SEGACD_CDD_DOOR_OPENED) {
                d->tray_open = false;
                d->status_code = SEGACD_CDD_TRAY_MOVING;
                report_blank(d, 0);
            }
            break;
        default:
            d->status_code = SEGACD_CDD_COMMAND_ERROR;
            break;
        }
        /// coverage:end
    }
    d->status[0] = d->status_code;
    segacd_cdd_checksum(d->status);
    d->status_pending = true;
}

/// coverage: segacd/registers 0xff8034 0xff8036 0xff8038 0xff803a 0xff803c 0xff803e 0xff8040 0xff8042 0xff8044 0xff8046 0xff8048 0xff804a
/// coverage: segacd/modes cdd.hostclock cdd.data-music
uint16_t segacd_cdd_io_read(segacd_cdd *d, uint32_t addr)
{
    addr &= 0x1FEu;
    if (addr == 0x036)
        return (uint16_t)(d->host_clock << 2 | segacd_cdd_track_is_data(d, d->track) << 8);
    /// coverage: segacd/registers 0xff8068 0xff8100
    if (addr == 0x068)
        return d->subcode_address;
    if (addr >= 0x100)
        return d->subcode[(addr >> 1) & 63u];
    if (addr >= 0x038 && addr <= 0x041) {
        uint32_t i = addr - 0x038;
        return (uint16_t)((d->status[i | 1] & 0xFu) | (d->status[i] & 0xFu) << 8);
    }
    if (addr >= 0x042 && addr <= 0x04B) {
        uint32_t i = addr - 0x042;
        return (uint16_t)((d->command[i | 1] & 0xFu) | (d->command[i] & 0xFu) << 8);
    }
    return 0;
}

void segacd_cdd_io_write(segacd_cdd *d, uint32_t addr, uint16_t v, bool upper, bool lower)
{
    addr &= 0x1FEu;
    if (addr == 0x034) {
        if (d->dac)
            segacd_cdda_write_fader(d->dac, v);
        return;
    }
    if (addr == 0x036) {
        if (lower) {
            if (!d->host_clock && (v & 4))
                raise_line(&d->irq);
            d->host_clock = v >> 2 & 1;
            d->counter = 0;
        }
        return;
    }
    if (addr >= 0x042 && addr <= 0x04B) {
        uint32_t i = addr - 0x042;
        if (lower)
            d->command[i | 1] = v & 0xFu;
        if (upper)
            d->command[i] = v >> 8 & 0xFu;
        if (lower && (i | 1) == 9)
            segacd_cdd_process(d);
    }
}
