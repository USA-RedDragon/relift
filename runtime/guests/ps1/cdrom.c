/**
 * @file cdrom.c
 * @brief The CD-ROM controller (ps1.h): the decoder's four banked
 * registers at 0x1F801800, the drive's command, parameter and response
 * protocol with its interrupts (INT1 data, INT2 complete, INT3 acknowledge,
 * INT4 end, INT5 error), sector reads from the disc image (rl_ps1_disc)
 * into the data FIFO, and DMA channel 3.
 *
 * Commands run on the scheduler: the acknowledge of a command comes a
 * fixed number of cycles after the command byte, second responses and
 * sectors at their own times, and a response waits while an earlier one is
 * not acknowledged (psx-spx: responses are queued, not ORed).
 *
 * Facts: psx-spx "CDROM Controller I/O Ports", "CDROM Controller Command
 * Summary", the command chapters, "CDROM - Response Timings" and "CDROM -
 * Response/Data Queueing"; the hardware logs of ps1-tests cdrom/timing and
 * cdrom/getloc (MIT).
 */
#include "ps1_int.h"

#include <string.h>

enum {
    STAT_ERROR = 1u << 0,
    STAT_MOTOR = 1u << 1,
    STAT_SEEK_ERROR = 1u << 2,
    STAT_ID_ERROR = 1u << 3,
    /* coverage: ps1/modes cd.stat */
    STAT_SHELL = 1u << 4,
    STAT_READ = 1u << 5,
    STAT_SEEK = 1u << 6,
    STAT_PLAY = 1u << 7,
    /* coverage: ps1/modes cd.mode.bit7 */
    MODE_DOUBLE = 1u << 7,
    /* coverage: ps1/modes cd.mode.bit5 */
    MODE_WHOLE = 1u << 5,
    MODE_IGNORE = 1u << 4,
    /* coverage: ps1/modes cd.mode.bit0 cd.mode.bit1 cd.mode.bit2 */
    MODE_CDDA = 1u << 0,
    MODE_AUTOPAUSE = 1u << 1,
    MODE_REPORT = 1u << 2,
    ERR_PARAM = 0x10,
    ERR_COUNT = 0x20,
    /* coverage: ps1/modes cd.int5 */
    ERR_COMMAND = 0x40,
    /* coverage: ps1/modes cd.err.codes */
    ERR_NOT_READY = 0x80,
    ERR_SEEK = 0x04,
};

enum {
    /** @brief psx-spx "CDROM - Response Timings": the average first response of Nop with the motor on. inferred: the controller's main loop makes it vary (min 4A73h, max 3115Bh); the average is used for every command. */
    ACK_CYCLES = 0xC4E1,
    /** @brief The same with the motor off (average 5CF4h). inferred: as ACK_CYCLES. */
    ACK_STOPPED_CYCLES = 0x5CF4,
    /**
     * @brief Init's first response: ps1-tests cdrom/timing/psx.log "init ack"
     * average 75086 ticks less 74 cycles for the test's timer read. ReadTOC
     * uses the same delay by inference.
     */
    ACK_INIT_CYCLES = 75012,
    /** @brief GetID's second response after its first, average 4A00h. inferred: average. */
    /* coverage: ps1/modes cd.disc.licensed */
    GETID_CYCLES = 0x4A00,
    /** @brief Init's second response after its first: the ps1-tests cdrom/timing log's average "init complete". inferred: average of a varying time. */
    INIT_CYCLES = 476300,
    /** @brief ReadTOC's second response: psx-spx says "about 1 second". inferred: one second of the system clock. */
    TOC_CYCLES = 33868800,
    /** @brief Mednafen cdc.cpp: disc startup takes one second of the system clock. */
    SPIN_UP_CYCLES = 33868800,
    /** @brief A sector at single speed: psx-spx gives the exact rate, SystemClock * 930h / 4 / 44100. */
    SECTOR_CYCLES = 451584,
    /** @brief Sectors skipped per sector period by Forward/Backward: Mednafen psx/cdc.cpp:1107-1118 (CurSector += 12, with a FIXME that the real speed is unknown); psx-spx gives none. */
    SCAN_SECTORS = 12,
    /**
     * @brief Pause's second response: unwrap the averages in ps1-tests
     * cdrom/timing/psx.log (1011912 and 1036800). The capture's timer adds one
     * 0xFFFF for any number of wraps; cycles/8 is printed/8 - 65535 + 65536*k.
     * Three wraps at 1x and one at 2x give the readings closest to psx-spx.
     */
    PAUSE_CYCLES_1X = 2060496,
    PAUSE_CYCLES_2X = 1036808,
    /* Already-paused delay: psx-spx average. */
    PAUSE_CYCLES_IDLE = 0x1DF2,
    /** @brief Stop's second response at single speed, double speed and when stopped (psx-spx averages). inferred: averages. */
    STOP_CYCLES_1X = 0xD38ACA,
    STOP_CYCLES_2X = 0x18A6076,
    STOP_CYCLES_IDLE = 0x1D7B,
    /**
     * @brief From a read's acknowledge to its first sector, at single and
     * double speed: the ps1-tests cdrom/timing log's averages (784104 and
     * 865245 cycles). inferred: psx-spx says seek times are unknown and
     * depend on distance; one time is used for every seek, and a plain seek
     * (SeekL, SeekP) completes one sector period before a read's first
     * sector would come.
     */
    FIRST_SECTOR_1X = 784104,
    FIRST_SECTOR_2X = 865245,
    /* ps1-tests cdrom/timing/main.cpp seeks from 00:02:00 to 00:02:16. */
    HEAD_START = 150,
    FIRST_SECTOR_DISTANCE = 16,
    SEEK_MIN_CYCLES = 20000,
};

/** @brief The drive modeled answers Test 20h as vC2 (PU-18, 10 Jan 1997; psx-spx's version table). */
/* coverage: ps1/modes cd.test.20 */
static const uint8_t VERSION[4] = {0x97, 0x01, 0x10, 0xC2};

static uint8_t bcd(uint32_t v) { return (uint8_t)(((v / 10u) << 4) | (v % 10u)); }
static bool is_bcd(uint8_t v) { return (v & 0x0Fu) <= 9 && (v >> 4) <= 9; }
static uint32_t unbcd(uint8_t v) { return (v >> 4) * 10u + (v & 0x0Fu); }

static uint64_t now(rl_ps1 *m) { return ps1_now(m); }

static uint8_t stat(const rl_ps1 *m) { return m->cd.stat; }

static uint32_t period(const rl_ps1 *m) { return (m->cd.mode & MODE_DOUBLE) ? SECTOR_CYCLES / 2u : SECTOR_CYCLES; }

static void irq_update(rl_ps1 *m)
{
    ps1_cdrom *c = &m->cd;
    bool on = (c->hintsts & c->hintmsk & 0x1Fu) != 0;
    if (on && !c->irq_line)
        rl_ps1_irq_raise(m, RL_PS1_IRQ_CDROM);
    c->irq_line = on;
}

/** @brief Moves the next queued response into HINTSTS and the result FIFO when no response is pending. */
static void deliver(rl_ps1 *m)
{
    ps1_cdrom *c = &m->cd;
    if ((c->hintsts & 7u) || c->nqueue == 0)
        return;
    ps1_cd_response *r = &c->queue[0];
    c->hintsts = (uint8_t)((c->hintsts & ~7u) | r->type);
    memset(c->result, 0, sizeof c->result);
    memcpy(c->result, r->bytes, r->len);
    c->result_len = r->len;
    c->result_pos = 0;
    c->result_left = r->len;
    if (r->type == 1) {
        c->int1_sector = r->sector;
        c->have_sector = true;
    }
    memmove(&c->queue[0], &c->queue[1], (size_t)(c->nqueue - 1) * sizeof c->queue[0]);
    c->nqueue--;
    irq_update(m);
}

static void respond(rl_ps1 *m, uint8_t type, const uint8_t *bytes, uint32_t len)
{
    ps1_cdrom *c = &m->cd;
    if (c->nqueue == RL_PS1_CD_QUEUE)
        return;
    ps1_cd_response *r = &c->queue[c->nqueue++];
    r->type = type;
    r->len = len > 16 ? 16 : len;
    memcpy(r->bytes, bytes, r->len);
    r->sector = 0;
    deliver(m);
}

static void respond_stat(rl_ps1 *m, uint8_t type)
{
    uint8_t s = stat(m);
    respond(m, type, &s, 1);
}

static void error(rl_ps1 *m, uint8_t code)
{
    uint8_t b[2] = {(uint8_t)(stat(m) | STAT_ERROR), code};
    respond(m, 5, b, 2);
}

/** @brief Queues timed action kind at cycle when (one of each kind; a new one replaces the old); kind RL_PS1_CD_ACTIONS only reposts the event. */
static void at(rl_ps1 *m, uint32_t kind, uint64_t when);

static void stop_reading(rl_ps1 *m)
{
    m->cd.stat &= (uint8_t)~(STAT_READ | STAT_SEEK | STAT_PLAY);
    m->cd.due[CD_SECTOR] = UINT64_MAX;
    m->cd.due[CD_SEEKED] = UINT64_MAX;
}

static bool has_disc(const rl_ps1 *m)
{
    return m->cd.disc != NULL && !m->cd.shell_open && m->cd.due[CD_SPUN_UP] == UINT64_MAX;
}

/** @brief Starts the seek of a read (or of SeekL/SeekP when plain): the seek bit until it ends. */
static void start_seek(rl_ps1 *m, bool plain, uint8_t after)
{
    ps1_cdrom *c = &m->cd;
    ps1_cdaudio_reset(&c->audio);
    c->stat = (uint8_t)((c->stat & ~(STAT_READ | STAT_PLAY)) | STAT_SEEK | STAT_MOTOR);
    c->after_seek = after;
    c->seek_plain = plain;
    int64_t first = (c->mode & MODE_DOUBLE) ? FIRST_SECTOR_2X : FIRST_SECTOR_1X;
    uint32_t leadout = rl_ps1_disc_leadout(c->disc);
    uint32_t to = c->pos < leadout ? c->pos : leadout;
    uint32_t distance = to > c->head ? to - c->head : c->head - to;
    /* Mednafen CalcSeekTime: linear term, system clock divided by sectors in 72 minutes. */
    first += ((int64_t)distance - FIRST_SECTOR_DISTANCE) * 33868800 / (72 * 60 * 75);
    int64_t delay = first - period(m);
    c->due[CD_SECTOR] = UINT64_MAX;
    at(m, CD_SEEKED, now(m) + (uint64_t)(delay < SEEK_MIN_CYCLES ? SEEK_MIN_CYCLES : delay));
}

/** @brief The sub-Q position of sector pos: track, index, relative and absolute minute, second, frame (BCD). */
static void subq(rl_ps1 *m, uint32_t pos, uint8_t *b)
{
    ps1_cdrom *c = &m->cd;
    uint32_t tn = rl_ps1_disc_track_at(c->disc, pos);
    rl_ps1_track tr = {0};
    uint32_t rel;
    if (tn && rl_ps1_disc_track(c->disc, tn, &tr)) {
        rel = pos >= tr.index1 ? pos - tr.index1 : tr.index1 - pos;
        b[0] = bcd(tn);
        b[1] = pos >= tr.index1 ? 1 : 0;
    } else {
        rel = pos - rl_ps1_disc_leadout(c->disc);
        b[0] = 0xAA;
        b[1] = 1;
    }
    b[2] = bcd(rel / 4500u);
    b[3] = bcd(rel / 75u % 60u);
    b[4] = bcd(rel % 75u);
    b[5] = bcd(pos / 4500u);
    b[6] = bcd(pos / 75u % 60u);
    b[7] = bcd(pos % 75u);
}

/**
 * @brief Setmode bit 2: INT1 with stat, track, index, then the absolute time
 * when the frame's tens digit is even and the time within the track (seconds
 * with bit 7) when it is odd, and the peak level of the sector (psx-spx
 * "Play", Report: asect 00h,20h,40h,60h absolute, 10h,30h,50h,70h relative;
 * Mednafen psx/cdc.cpp:940-970 builds the same bytes, the peak from one
 * channel chosen by the low bit of the absolute second's BCD, that bit in
 * bit 15 of the peak).
 */
static void report(rl_ps1 *m, uint32_t pos, const uint8_t *sec)
{
    uint8_t q[8];
    subq(m, pos, q);
    bool relative = (q[7] & 0x10u) != 0;
    uint32_t chan = q[6] & 1u;
    uint32_t peak = 0;
    for (uint32_t i = 0; i < RL_PS1_SECTOR_SIZE; i += 4) {
        int32_t v = (int16_t)(uint16_t)(sec[i + chan * 2] | sec[i + chan * 2 + 1] << 8);
        uint32_t a = (uint32_t)(v < 0 ? -v : v);
        if (a > peak)
            peak = a > 0x7FFFu ? 0x7FFFu : a;
    }
    peak |= chan << 15;
    uint8_t b[8] = {stat(m), q[0], q[1], relative ? q[2] : q[5], relative ? (uint8_t)(q[3] | 0x80u) : q[6], relative ? q[4] : q[7], (uint8_t)peak, (uint8_t)(peak >> 8)};
    respond(m, 1, b, 8);
}

/**
 * @brief The sector at the head is read into the newest slot (psx-spx: two
 * slots, the oldest and the newest). While playing it goes to CD audio;
 * while reading, an XA-ADPCM sector (Mode 2, submode audio and real time)
 * goes to the XA decoder when Setmode bit 6 is set and, with the XA filter
 * (bit 3), its file and channel match Setfilter; with the filter on, an
 * audio sector that does not match is dropped; any other sector is offered
 * as INT1 (psx-spx "Data/ADPCM Sector Filtering/Delivery", whose second
 * delivery attempt is not modeled).
 */
static void read_sector(rl_ps1 *m, uint64_t when)
{
    ps1_cdrom *c = &m->cd;
    uint32_t slot = c->newest ^ 1u;
    if ((c->hintsts & 7u) == 1 && c->int1_sector == slot)
        slot ^= 1u;
    bool ok = rl_ps1_disc_read(c->disc, c->pos, c->sector[slot]);
    if (!ok) {
        stop_reading(m);
        c->stat &= (uint8_t)~STAT_MOTOR;
        uint8_t b[1] = {stat(m)};
        /* coverage: ps1/modes cd.int4 */
        respond(m, 4, b, 1);
        return;
    }
    c->newest = (uint8_t)slot;
    c->have_header = true;
    memcpy(c->header, c->sector[slot] + 12, 8);
    uint32_t cur = c->pos;
    c->head = cur;
    if (c->stat & STAT_PLAY)
        c->pos = c->scan < 0 ? (cur > HEAD_START + SCAN_SECTORS ? cur - SCAN_SECTORS : HEAD_START) : cur + (c->scan ? (uint32_t)SCAN_SECTORS : 1u);
    else
        c->pos++;
    const uint8_t *sec = c->sector[slot];
    if (c->stat & STAT_PLAY) {
        /* coverage: ps1/modes cd.mode.bit0 */
        if (c->mode & MODE_CDDA) {
            ps1_spu_catch_up(m, when);
            ps1_cdaudio_cdda(&c->audio, sec);
        }
        uint8_t tens = (uint8_t)(cur % 75u / 10u);
        /* coverage: ps1/modes cd.mode.bit2 */
        if ((c->mode & MODE_REPORT) && (tens != c->report_tens || c->scan))
            report(m, cur, sec);
        c->report_tens = tens;
        /* coverage: ps1/modes cd.mode.bit1 */
        if ((c->mode & MODE_AUTOPAUSE) && rl_ps1_disc_track_at(c->disc, c->pos) != c->play_track) {
            stop_reading(m);
            respond_stat(m, 4);
        }
        return;
    }
    bool audio_rt = sec[15] == 2 && (sec[18] & 0x44u) == 0x44u;
    bool match = sec[16] == c->file && sec[17] == c->channel;
    /* coverage: ps1/modes cd.mode.bit3 cd.mode.bit6 */
    if (audio_rt && (c->mode & 0x40u) && (!(c->mode & 0x08u) || match)) {
        ps1_spu_catch_up(m, when);
        ps1_cdaudio_xa(&c->audio, sec);
        return;
    }
    if (audio_rt && (c->mode & 0x08u))
        return;
    if (c->stat & STAT_READ) {
        for (uint32_t i = 0; i < c->nqueue; i++)
            if (c->queue[i].type == 1) {
                c->queue[i].sector = (uint8_t)slot;
                return;
            }
        uint8_t s = stat(m);
        if (c->nqueue == RL_PS1_CD_QUEUE)
            return;
        ps1_cd_response *r = &c->queue[c->nqueue++];
        /* coverage: ps1/modes cd.int1 */
        r->type = 1;
        r->len = 1;
        r->bytes[0] = s;
        r->sector = (uint8_t)slot;
        deliver(m);
    }
}

/** @brief Runs the command in the command register (its acknowledge time has come). */
static void command(rl_ps1 *m)
{
    ps1_cdrom *c = &m->cd;
    uint8_t cmd = c->cmd;
    uint8_t *p = c->param;
    uint32_t n = c->nparam;
    c->busy = false;
    c->nparam = 0;
    uint64_t t = now(m);
#define NEED(k)                    \
    do {                           \
        if (n != (k)) {            \
            error(m, ERR_COUNT);   \
            return;                \
        }                          \
    } while (0)
#define DISC()                         \
    do {                               \
        if (!has_disc(m)) {            \
            error(m, ERR_NOT_READY);   \
            return;                    \
        }                              \
    } while (0)
    switch (cmd) {
    /* coverage: ps1/modes cd.cmd.01 */
    case 0x01:
        NEED(0);
        /* coverage: ps1/modes cd.int3 */
        respond_stat(m, 3);
        /* the shell bit shows once after the lid was opened or closed */
        c->stat &= (uint8_t)~STAT_SHELL;
        return;
    /* coverage: ps1/modes cd.cmd.02 */
    case 0x02:
        NEED(3);
        DISC();
        if (!is_bcd(p[0]) || !is_bcd(p[1]) || !is_bcd(p[2]) || p[1] >= 0x60 || p[2] >= 0x75) {
            error(m, ERR_PARAM);
            return;
        }
        c->target = (unbcd(p[0]) * 60u + unbcd(p[1])) * 75u + unbcd(p[2]);
        c->target_set = true;
        respond_stat(m, 3);
        return;
    /* coverage: ps1/modes cd.cmd.03 */
    case 0x03:
    /* coverage: ps1/modes cd.cmd.06 */
    case 0x06:
    /* coverage: ps1/modes cd.cmd.1B */
    case 0x1B:
        if (cmd == 0x03 && n > 1) {
            error(m, ERR_COUNT);
            return;
        }
        if (cmd != 0x03)
            NEED(0);
        DISC();
        /* psx-spx "ReadN and ReadS cause errors if you're trying to read an unlicensed CD or CD-R without a mod chip" (and Secret Unlock lifts it); the error code is not documented: inferred ERR_NOT_READY */
        if (cmd != 0x03 && !c->unlocked && !rl_ps1_disc_region(c->disc)) {
            error(m, ERR_NOT_READY);
            return;
        }
        respond_stat(m, 3);
        if (cmd == 0x03 && n == 1 && p[0]) {
            rl_ps1_track tr;
            if (rl_ps1_disc_track(c->disc, unbcd(p[0]), &tr)) {
                c->target = tr.index1;
                c->target_set = true;
            }
        }
        c->scan = 0;
        c->report_tens = 0;
        if (c->target_set) {
            c->pos = c->target;
            c->target_set = false;
            c->play_track = rl_ps1_disc_track_at(c->disc, c->pos);
            start_seek(m, false, cmd == 0x03 ? STAT_PLAY : STAT_READ);
        } else if (c->stat & (STAT_READ | STAT_PLAY | STAT_SEEK)) {
            if (!(c->stat & STAT_SEEK))
                c->stat = (uint8_t)((c->stat & ~(STAT_READ | STAT_PLAY)) | (cmd == 0x03 ? STAT_PLAY : STAT_READ));
        } else {
            if (c->have_header && c->pos)
                c->pos--;
            c->play_track = rl_ps1_disc_track_at(c->disc, c->pos);
            c->stat |= STAT_MOTOR | (cmd == 0x03 ? STAT_PLAY : STAT_READ);
            at(m, CD_SECTOR, t + period(m));
        }
        return;
    /* coverage: ps1/modes cd.cmd.04 cd.cmd.05 */
    case 0x04:
    case 0x05:
        NEED(0);
        DISC();
        if (!(c->stat & STAT_PLAY)) {
            error(m, ERR_NOT_READY);
            return;
        }
        respond_stat(m, 3);
        c->scan = cmd == 0x04 ? 1 : -1;
        return;
    /* coverage: ps1/modes cd.cmd.07 */
    case 0x07:
        NEED(0);
        DISC();
        if (c->stat & STAT_MOTOR) {
            error(m, ERR_COUNT);
            return;
        }
        respond_stat(m, 3);
        c->stat |= STAT_MOTOR;
        c->second = 2;
        /* coverage: ps1/modes cd.int2 */
        at(m, CD_SECOND, t + INIT_CYCLES);
        return;
    /* coverage: ps1/modes cd.cmd.08 */
    case 0x08: {
        NEED(0);
        bool stopped = !(c->stat & STAT_MOTOR);
        bool fast = c->mode & MODE_DOUBLE;
        stop_reading(m);
        respond_stat(m, 3);
        c->stat &= (uint8_t)~STAT_MOTOR;
        c->pos = 0;
        c->second = 2;
        at(m, CD_SECOND, t + (stopped ? STOP_CYCLES_IDLE : fast ? STOP_CYCLES_2X : STOP_CYCLES_1X));
        return;
    }
    /* coverage: ps1/modes cd.cmd.09 */
    case 0x09: {
        NEED(0);
        if (c->stat & STAT_SEEK) {
            error(m, ERR_NOT_READY);
            return;
        }
        bool idle = !(c->stat & (STAT_READ | STAT_PLAY));
        respond_stat(m, 3);
        stop_reading(m);
        c->second = 2;
        at(m, CD_SECOND, t + (idle ? PAUSE_CYCLES_IDLE : (c->mode & MODE_DOUBLE) ? PAUSE_CYCLES_2X : PAUSE_CYCLES_1X));
        return;
    }
    /* coverage: ps1/modes cd.cmd.0A */
    case 0x0A:
        stop_reading(m);
        c->mode = MODE_WHOLE;
        if (has_disc(m))
            c->stat |= STAT_MOTOR;
        respond_stat(m, 3);
        c->second = 2;
        at(m, CD_SECOND, t + INIT_CYCLES);
        return;
    /* coverage: ps1/modes cd.cmd.0B */
    case 0x0B:
    /* coverage: ps1/modes cd.cmd.0C */
    case 0x0C:
        NEED(0);
        c->muted = cmd == 0x0B;
        respond_stat(m, 3);
        return;
    /* coverage: ps1/modes cd.cmd.0D */
    case 0x0D:
        NEED(2);
        c->file = p[0];
        c->channel = p[1];
        respond_stat(m, 3);
        return;
    /* coverage: ps1/modes cd.cmd.0E */
    case 0x0E:
        NEED(1);
        c->mode = p[0];
        respond_stat(m, 3);
        return;
    /* coverage: ps1/modes cd.cmd.0F */
    case 0x0F: {
        NEED(0);
        uint8_t b[5] = {stat(m), c->mode, 0, c->file, c->channel};
        respond(m, 3, b, 5);
        return;
    }
    /* coverage: ps1/modes cd.cmd.10 */
    case 0x10:
        NEED(0);
        DISC();
        if (!c->have_header || (c->stat & STAT_SEEK)) {
            error(m, ERR_NOT_READY);
            return;
        }
        respond(m, 3, c->header, 8);
        return;
    /* coverage: ps1/modes cd.cmd.11 */
    case 0x11: {
        NEED(0);
        DISC();
        uint32_t pos = c->pos ? c->pos - 1u : 0u;
        uint32_t tn = rl_ps1_disc_track_at(c->disc, pos);
        rl_ps1_track tr = {0};
        uint8_t b[8];
        if (tn && rl_ps1_disc_track(c->disc, tn, &tr)) {
            uint32_t rel = pos >= tr.index1 ? pos - tr.index1 : tr.index1 - pos;
            b[0] = bcd(tn);
            b[1] = pos >= tr.index1 ? 1 : 0;
            b[2] = bcd(rel / 4500u);
            b[3] = bcd(rel / 75u % 60u);
            b[4] = bcd(rel % 75u);
        } else {
            uint32_t rel = pos - rl_ps1_disc_leadout(c->disc);
            b[0] = 0xAA;
            b[1] = 1;
            b[2] = bcd(rel / 4500u);
            b[3] = bcd(rel / 75u % 60u);
            b[4] = bcd(rel % 75u);
        }
        b[5] = bcd(pos / 4500u);
        b[6] = bcd(pos / 75u % 60u);
        b[7] = bcd(pos % 75u);
        respond(m, 3, b, 8);
        return;
    }
    /* coverage: ps1/modes cd.cmd.12 */
    case 0x12:
        NEED(1);
        DISC();
        if (p[0] == 0) {
            error(m, ERR_PARAM);
            return;
        }
        respond_stat(m, 3);
        c->second = p[0] == 1 ? 2 : 6;
        start_seek(m, true, 0);
        return;
    /* coverage: ps1/modes cd.cmd.13 */
    case 0x13: {
        NEED(0);
        DISC();
        uint8_t b[3] = {stat(m), 1, bcd(rl_ps1_disc_tracks(c->disc))};
        respond(m, 3, b, 3);
        return;
    }
    /* coverage: ps1/modes cd.cmd.14 */
    case 0x14: {
        NEED(1);
        DISC();
        uint32_t tn = unbcd(p[0]);
        uint32_t pos;
        rl_ps1_track tr;
        if (!is_bcd(p[0]) || tn > rl_ps1_disc_tracks(c->disc)) {
            error(m, ERR_PARAM);
            return;
        }
        if (tn == 0)
            pos = rl_ps1_disc_leadout(c->disc);
        else {
            rl_ps1_disc_track(c->disc, tn, &tr);
            pos = tr.index1;
        }
        uint8_t b[3] = {stat(m), bcd(pos / 4500u), bcd(pos / 75u % 60u)};
        respond(m, 3, b, 3);
        return;
    }
    /* coverage: ps1/modes cd.cmd.15 */
    case 0x15:
    /* coverage: ps1/modes cd.cmd.16 */
    case 0x16:
        NEED(0);
        DISC();
        respond_stat(m, 3);
        if (c->target_set) {
            c->pos = c->target;
            c->target_set = false;
        }
        c->second = 2;
        start_seek(m, true, 0);
        return;
    /* coverage: ps1/modes cd.cmd.19 */
    case 0x19:
        if (n >= 1 && p[0] == 0x20 && n == 1) {
            respond(m, 3, VERSION, 4);
            return;
        }
        /* coverage: ps1/modes cd.test.04 cd.test.05 cd.test.22 */
        if (n == 1 && (p[0] == 0x04 || p[0] == 0x05)) {
            if (p[0] == 0x04) {
                c->scex = 0;
                respond_stat(m, 3);
            } else {
                uint8_t b[3] = {stat(m), (uint8_t)(c->scex >> 8), (uint8_t)c->scex};
                respond(m, 3, b, 3);
            }
            return;
        }
        if (n == 1 && p[0] == 0x22) {
            char region = c->disc ? rl_ps1_disc_region(c->disc) : 0;
            const char *name = region == 'I' ? "for Japan" : region == 'E' ? "for Europe" : "for U/C";
            respond(m, 3, (const uint8_t *)name, (uint32_t)strlen(name));
            return;
        }
        /* coverage: ps1/modes cd.test.21 */
        if (n == 1 && p[0] == 0x21) {
            /* psx-spx "19h,21h": bit0 head at pos 0 (not modeled: the sled position is not tracked to the inner stop, so 0), bit1 door open */
            uint8_t b[1] = {(uint8_t)(c->shell_open ? 2u : 0u)};
            respond(m, 3, b, 1);
            return;
        }
        error(m, ERR_PARAM);
        return;
    /* coverage: ps1/modes cd.cmd.1A */
    case 0x1A:
        NEED(0);
        if (!has_disc(m)) {
            respond_stat(m, 3);
            uint8_t b[8] = {0x08, 0x40, 0, 0, 0, 0, 0, 0};
            c->second = 0x80 | 5;
            memcpy(c->second_bytes, b, 8);
            at(m, CD_SECOND, t + GETID_CYCLES);
            return;
        }
        if (!(c->stat & STAT_MOTOR)) {
            error(m, ERR_NOT_READY);
            return;
        }
        respond_stat(m, 3);
        ps1_cd_getid(m);
        at(m, CD_SECOND, t + GETID_CYCLES);
        return;
    /* coverage: ps1/modes cd.cmd.1C */
    case 0x1C:
        c->unlocked = false;
        c->unlock_stage = 0;
        stop_reading(m);
        c->mode = 0;
        respond_stat(m, 3);
        return;
    /* coverage: ps1/modes cd.cmd.1D */
    case 0x1D: {
        NEED(2);
        DISC();
        uint32_t pos = c->pos ? c->pos - 1u : 0u;
        uint8_t q[8], b[10];
        subq(m, pos, q);
        rl_ps1_track tr = {0};
        uint32_t tn = rl_ps1_disc_track_at(c->disc, pos);
        bool data = tn && rl_ps1_disc_track(c->disc, tn, &tr) && tr.type != RL_PS1_TRACK_AUDIO;
        b[0] = data ? 0x41 : 0x01;
        memcpy(b + 1, q, 5);
        b[6] = 0;
        memcpy(b + 7, q + 5, 3);
        respond(m, 3, b, 10);
        return;
    }
    /* coverage: ps1/modes cd.cmd.1E */
    case 0x1E:
        NEED(0);
        DISC();
        respond_stat(m, 3);
        c->second = 2;
        at(m, CD_SECOND, t + TOC_CYCLES);
        return;
    /* coverage: ps1/modes cd.cmd.50 cd.cmd.51 cd.cmd.52 cd.cmd.53 cd.cmd.54 cd.cmd.55 cd.cmd.56 cd.cmd.57 */
    case 0x50:
    case 0x51:
    case 0x52:
    case 0x53:
    case 0x54:
    case 0x55:
    case 0x56:
    case 0x57: {
        /* psx-spx "Secret Unlock Commands": 50h to 56h in order with these strings unlock; any other order or string, and 57h, lock. All return the invalid-command interrupt. */
        static const char *const part[7] = {"", "Licensed by", "Sony", "Computer", "Entertainment", NULL, ""};
        uint32_t k = cmd - 0x50u;
        bool ok = false;
        if (k < 7 && c->unlock_stage == k) {
            if (k == 5) {
                static const char *const region[] = {"of America", "(Europe)", "World wide"};
                for (uint32_t i = 0; i < 3; i++)
                    ok |= n == strlen(region[i]) && memcmp(p, region[i], n) == 0;
            } else {
                ok = n == strlen(part[k]) && memcmp(p, part[k], n) == 0;
            }
        }
        c->unlock_stage = ok ? (uint8_t)(k + 1u) : 0;
        c->unlocked = ok && k == 6;
        error(m, ERR_COMMAND);
        return;
    }
    default:
        error(m, ERR_COMMAND);
        return;
    }
#undef NEED
#undef DISC
}

/** @brief GetID's second response for the inserted disc (psx-spx "GetID"); the region comes from rl_ps1_disc_region. */
void ps1_cd_getid(rl_ps1 *m)
{
    ps1_cdrom *c = &m->cd;
    rl_ps1_track tr;
    rl_ps1_disc_track(c->disc, 1, &tr);
    uint8_t b[8] = {stat(m), 0, 0, 0, 0, 0, 0, 0};
    if (tr.type == RL_PS1_TRACK_AUDIO) {
        b[0] = 0x0A;
        b[1] = 0x90;
        c->second = 0x80 | 5;
    } else {
        b[2] = tr.type == RL_PS1_TRACK_MODE2 ? 0x20 : 0x00;
        char region = rl_ps1_disc_region(c->disc);
        if (region) {
            b[4] = 'S';
            b[5] = 'C';
            b[6] = 'E';
            b[7] = (uint8_t)region;
            c->second = 0x80 | 2;
        } else {
            b[0] = 0x0A;
            b[1] = 0x80;
            c->second = 0x80 | 5;
        }
    }
    memcpy(c->second_bytes, b, 8);
}

/** @brief A timed action of the drive has come. */
static void act(rl_ps1 *m, uint32_t kind)
{
    ps1_cdrom *c = &m->cd;
    uint64_t t = c->due[kind];
    c->due[kind] = UINT64_MAX;
    switch (kind) {
    case CD_SPUN_UP:
        c->stat |= STAT_MOTOR;
        break;
    case CD_ACK:
        command(m);
        break;
    case CD_SECOND: {
        uint8_t type = c->second & 7u;
        if (c->second & 0x80) {
            c->second = 0;
            respond(m, type, c->second_bytes, 8);
        } else if (type == 6) {
            c->second = 0;
            uint8_t b[2] = {0x06, 0x40};
            respond(m, 5, b, 2);
            respond(m, 5, b, 2);
        } else {
            c->second = 0;
            respond_stat(m, type);
        }
        break;
    }
    case CD_SEEKED: {
        c->stat &= (uint8_t)~STAT_SEEK;
        if (c->pos >= rl_ps1_disc_leadout(c->disc)) {
            c->stat = (uint8_t)((c->stat & ~STAT_MOTOR) | STAT_SEEK_ERROR);
            uint8_t b[2] = {stat(m), ERR_SEEK};
            c->stat &= (uint8_t)~STAT_SEEK_ERROR;
            c->have_header = false;
            c->second = 0;
            respond(m, 5, b, 2);
            break;
        }
        c->head = c->pos;
        if (c->seek_plain) {
            uint8_t sector[RL_PS1_SECTOR_SIZE];
            if (rl_ps1_disc_read(c->disc, c->pos, sector)) {
                memcpy(c->header, sector + 12, 8);
                c->have_header = true;
            }
            uint8_t type = c->second & 7u;
            c->second = 0;
            if (type == 6) {
                uint8_t b[2] = {0x06, 0x40};
                respond(m, 5, b, 2);
                respond(m, 5, b, 2);
            } else {
                respond_stat(m, 2);
            }
            break;
        }
        c->stat |= c->after_seek;
        at(m, CD_SECTOR, t + period(m));
        break;
    }
    case CD_SECTOR:
        if (!(c->stat & (STAT_READ | STAT_PLAY)))
            break;
        /* A CPU sync can cross multiple sector deadlines. Consume the
         * previous sector through this event before queuing new audio. */
        read_sector(m, t);
        if (c->stat & (STAT_READ | STAT_PLAY))
            at(m, CD_SECTOR, t + period(m));
        break;
    default:
        break;
    }
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_ps1 *m = e->opaque;
    for (;;) {
        uint32_t best = RL_PS1_CD_ACTIONS;
        for (uint32_t k = 0; k < RL_PS1_CD_ACTIONS; k++)
            if (m->cd.due[k] <= when && (best == RL_PS1_CD_ACTIONS || m->cd.due[k] < m->cd.due[best]))
                best = k;
        if (best == RL_PS1_CD_ACTIONS)
            break;
        act(m, best);
    }
    at(m, RL_PS1_CD_ACTIONS, 0);
}

static void at(rl_ps1 *m, uint32_t kind, uint64_t when)
{
    ps1_cdrom *c = &m->cd;
    if (kind < RL_PS1_CD_ACTIONS)
        c->due[kind] = when;
    if (!m->s)
        return;
    uint64_t first = UINT64_MAX;
    for (uint32_t k = 0; k < RL_PS1_CD_ACTIONS; k++)
        if (c->due[k] < first)
            first = c->due[k];
    rl_event *e = &c->event;
    if (rl_event_queued(e))
        rl_sched_cancel(m->s, e);
    if (first == UINT64_MAX)
        return;
    e->fire = fire;
    e->opaque = m;
    rl_sched_post(m->s, e, first);
}

/** @brief The bytes of the delivered sector the data FIFO gives: 800h data bytes, or 924h (the sector less its sync field) with Setmode bit 5. */
static void load_data(rl_ps1 *m)
{
    ps1_cdrom *c = &m->cd;
    const uint8_t *s = c->sector[c->int1_sector];
    if (c->mode & MODE_WHOLE) {
        memcpy(c->data, s + 12, 0x924);
        c->data_len = 0x924;
    } else {
        uint32_t off = s[15] == 1 ? 16u : 24u;
        memcpy(c->data, s + off, 0x800);
        c->data_len = 0x800;
    }
    c->data_pos = 0;
}

static uint8_t data_byte(ps1_cdrom *c)
{
    if (!c->data_len)
        return 0;
    if (c->data_pos < c->data_len)
        return c->data[c->data_pos++];
    return c->data[c->data_len == 0x800 ? 0x800 - 8 : 0x924 - 4];
}

/* Both a cold drive and a lid cycle discard the old seek position and target. */
static void reset_seek_position(ps1_cdrom *c)
{
    c->head = HEAD_START;
    c->pos = 0;
    c->target_set = false;
}

/**
 * @brief The controller at reset, its disc kept.
 *
 * inferred: psx-spx gives ATV0 to ATV3 no reset value; they start at the
 * normal stereo setting it names (80h, 0, 80h, 0).
 */
void ps1_cdrom_reset(rl_ps1 *m)
{
    ps1_cdrom *c = &m->cd;
    rl_ps1_disc *d = c->disc;
    rl_event e = c->event;
    memset(c, 0, sizeof *c);
    c->disc = d;
    c->event = e;
    for (uint32_t k = 0; k < RL_PS1_CD_ACTIONS; k++)
        c->due[k] = UINT64_MAX;
    c->stat = d ? STAT_MOTOR : STAT_SHELL;
    reset_seek_position(c);
    static const uint8_t atv0[4] = {0x80, 0, 0x80, 0};
    memcpy(c->atv, atv0, sizeof c->atv);
    memcpy(c->atv_pending, atv0, sizeof c->atv_pending);
    ps1_cdaudio_reset(&c->audio);
}

void rl_ps1_cd_open_shell(rl_ps1 *m)
{
    ps1_cdrom *c = &m->cd;
    stop_reading(m);
    ps1_cdaudio_reset(&c->audio);
    c->shell_open = true;
    c->disc = NULL;
    c->scex = 0;
    c->unlock_stage = 0;
    c->unlocked = false;
    c->due[CD_SPUN_UP] = UINT64_MAX;
    c->due[CD_SECOND] = UINT64_MAX;
    c->second = 0;
    c->nqueue = 0;
    c->hintsts &= (uint8_t)~7u;
    c->result_left = 0;
    irq_update(m);
    c->data_len = 0;
    c->data_pos = 0;
    c->have_sector = false;
    c->have_header = false;
    reset_seek_position(c);
    c->stat = STAT_SHELL;
    at(m, RL_PS1_CD_ACTIONS, 0);
}

void rl_ps1_cd_close_shell(rl_ps1 *m, rl_ps1_disc *disc)
{
    ps1_cdrom *c = &m->cd;
    if (!c->shell_open)
        rl_ps1_cd_open_shell(m);
    c->disc = disc;
    c->shell_open = false;
    c->stat |= STAT_SHELL;
    if (disc)
        at(m, CD_SPUN_UP, now(m) + SPIN_UP_CYCLES);
}

void rl_ps1_set_disc(rl_ps1 *m, rl_ps1_disc *disc)
{
    m->cd.disc = disc;
    ps1_cdrom_reset(m);
}

/* coverage: ps1/registers 0x1F801800 */
uint8_t ps1_cdrom_read(rl_ps1 *m, uint32_t paddr)
{
    ps1_cdrom *c = &m->cd;
    switch (paddr & 3u) {
    case 0: {
        uint8_t v = c->index;
        if (c->nparam == 0)
            v |= 1u << 3;
        if (c->nparam < 16)
            v |= 1u << 4;
        if (c->result_left)
            v |= 1u << 5;
        if (c->data_len && c->data_pos < c->data_len)
            v |= 1u << 6;
        if (c->busy)
            v |= 1u << 7;
        return v;
    }
    case 1: {
        uint8_t v = c->result[c->result_pos];
        /* coverage: ps1/registers 0x1F801801.R */
        c->result_pos = (c->result_pos + 1u) & 15u;
        if (c->result_left)
            c->result_left--;
        return v;
    }
    case 2:
        /* coverage: ps1/registers 0x1F801802.R */
        return data_byte(c);
    default:
        /* coverage: ps1/registers 0x1F801803.R0 0x1F801803.R1 */
        return (c->index & 1u) ? (uint8_t)(0xE0u | c->hintsts) : (uint8_t)(0xE0u | c->hintmsk);
    }
}

void ps1_cdrom_write(rl_ps1 *m, uint32_t paddr, uint8_t v)
{
    ps1_cdrom *c = &m->cd;
    uint32_t reg = (paddr & 3u) | (uint32_t)c->index << 2;
    switch (reg) {
    case 0x0:
    case 0x4:
    case 0x8:
    case 0xC:
        c->index = v & 3u;
        return;
    case 0x1:
        /* coverage: ps1/registers 0x1F801801.0 */
        c->cmd = v;
        c->busy = true;
        at(m, CD_ACK, now(m) + (v == 0x0A || v == 0x1E ? ACK_INIT_CYCLES : (c->stat & STAT_MOTOR) ? ACK_CYCLES : ACK_STOPPED_CYCLES));
        return;
    case 0x2:
        if (c->nparam < 16)
            /* coverage: ps1/registers 0x1F801802.0 */
            c->param[c->nparam++] = v;
        return;
    case 0x3:
        if (v & 0x80u) {
            if (c->have_sector && (!c->data_len || c->data_pos >= c->data_len))
                /* coverage: ps1/registers 0x1F801803.0 */
                load_data(m);
        } else {
            c->data_len = 0;
            c->data_pos = 0;
        }
        return;
    case 0x5:
        c->smap_last = v;
        c->smap_count++;
        return;
    case 0x9:
        c->smap_coding = v & 0x55u;
        return;
    case 0xA:
    case 0xB:
        /* coverage: ps1/registers 0x1F801802.2 0x1F801803.2 */
        c->atv_pending[reg - 0xA] = v;
        return;
    case 0xD:
    case 0xE:
        /* coverage: ps1/registers 0x1F801801.3 0x1F801802.3 */
        c->atv_pending[reg - 0xB] = v;
        return;
    case 0xF:
        /* coverage: ps1/registers 0x1F801803.3 */
        c->adpctl = v & 1u;
        if (v & 0x20u)
            /* coverage: ps1/modes cd.atv */
            memcpy(c->atv, c->atv_pending, sizeof c->atv);
        return;
    case 0x6:
        /* coverage: ps1/registers 0x1F801802.1 */
        c->hintmsk = v & 0x1Fu;
        irq_update(m);
        return;
    case 0x7:
        /* coverage: ps1/registers 0x1F801803.1 */
        c->hintsts &= (uint8_t)~(v & 0x1Fu);
        if (v & 0x40u)
            c->nparam = 0;
        if (v & 7u) {
            memset(c->result, 0, sizeof c->result);
            c->result_len = 0;
            c->result_pos = 0;
            c->result_left = 0;
        }
        irq_update(m);
        deliver(m);
        return;
    default:
        return;
    }
}

static uint32_t port_read(void *user)
{
    rl_ps1 *m = user;
    uint32_t w = 0;
    for (uint32_t i = 0; i < 4; i++)
        w |= (uint32_t)data_byte(&m->cd) << (8u * i);
    return w;
}

static void port_write(void *user, uint32_t w)
{
    (void)user;
    (void)w;
}

void ps1_cdrom_attach(rl_ps1 *m)
{
    rl_ps1_dma_port p = {port_write, port_read, m, NULL, NULL};
    /* coverage: ps1/modes cd.dma */
    rl_ps1_set_dma_port(m, 3, &p);
}
