/**
 * @file oracle_replay.h
 * @brief Replays a MAME TRS-80 oracle log (check/oracle/mame/trs80,
 * oracle.lua) through rl_trs80 and counts where relift differs. Shared by
 * check/oracle/mame/trs80/relift-replay.c (full logs) and oracle_test.c
 * (the pinned cases of oracle_cases.h).
 *
 * Every memory and port access of the log is made at the T-state of the
 * nanosecond MAME made it at, and each value read is compared. S lines
 * compare relift's latches with MAME's (interrupt status and mask, NMI
 * mask and latch, cassette data, video mode, port EC, FDC wait, Model I
 * 32-column flag, and on the Model I the CPU's INT input). A POLL block
 * samples the named latches on MAME's grid and matches every change of
 * each, in order, with MAME's: a pair agrees when the values agree and the
 * times lie within the poll step (or the tolerance, for the cassette, whose
 * input MAME samples at 11,025 Hz). P lines compare the frame pixel by
 * pixel, PH lines a 64-bit FNV-1a hash of it (MAME draws the 32 and 40
 * column modes at half width: relift's frame is sampled at every other
 * pixel there).
 */
#ifndef RELIFT_TRS80_ORACLE_REPLAY_H
#define RELIFT_TRS80_ORACLE_REPLAY_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "trs80.h"

enum { RP_READ, RP_STATE, RP_EDGE, RP_PIXEL, RP_FRAME, RP_COUNT };

/** Where the replay takes its lines from: next returns the next line, or
 * NULL at the end; back puts the last line back once. */
typedef struct {
    const char *(*next)(void *user);
    void (*back)(void *user);
    void *user;
} rp_source;

typedef struct {
    rl_trs80 m;
    unsigned n[RP_COUNT], diff[RP_COUNT];
    uint64_t max_edge_dt, tolerance;
    const uint8_t *cas;
    size_t cas_len;
    bool level1;
    int print;
} rp_state;

static const char *const RP_NAMES[RP_COUNT] = {"reads", "latch fields", "edges", "pixels", "frames"};

static uint64_t rp_at(rp_state *r, uint64_t ns)
{
    uint64_t c = rl_trs80_cycle_at(&r->m, ns);
    if (c > 0 && rl_trs80_ns(&r->m, c) > ns)
        c--;
    if (c < r->m.cycle)
        c = r->m.cycle;
    return c;
}

static int rp_field(rp_state *r, const char *name, uint64_t ns)
{
    rl_trs80 *m = &r->m;
    if (!strcmp(name, "cass"))
        return m->tape_level;
    if (!strcmp(name, "m_irq"))
        return m->irq;
    if (!strcmp(name, "m_mask"))
        return m->irq_mask;
    if (!strcmp(name, "m_nmi_mask"))
        return m->nmi_mask;
    if (!strcmp(name, "m_nmi_data"))
        return m->nmi_latch;
    if (!strcmp(name, "m_cassette_data"))
        return m->model == RL_TRS80_MODEL1 ? (m->cass_data & 0x80u) != 0 : m->cass_data;
    if (!strcmp(name, "m_mode"))
        return m->mode;
    if (!strcmp(name, "m_port_ec"))
        return m->port_ec;
    if (!strcmp(name, "m_wait"))
        return m->wait;
    if (!strcmp(name, "m_cpl"))
        return m->m1_wide;
    if (!strcmp(name, "cpu.m_irq_state"))
        return (rl_trs80_pending(m, rp_at(r, ns)) & RL_TRS80_PEND_INT) != 0;
    if (!strcmp(name, "cpu.m_nmi_state"))
        return (rl_trs80_pending(m, rp_at(r, ns)) & RL_TRS80_PEND_NMI) != 0;
    return -1;
}

static void rp_count(rp_state *r, int k, int differs, const char *what)
{
    r->n[k]++;
    if (differs) {
        r->diff[k]++;
        if (r->print > 0) {
            r->print--;
            printf("D %s\n", what);
        }
    }
}

static const char *const RP_STATE_NAMES[11] = {"m_irq",  "m_mask",    "m_nmi_mask", "m_nmi_data", "m_cassette_data",
                                                "m_mode", "m_port_ec", "m_wait",     "m_cpl",      "cpu.m_irq_state",
                                                "cpu.m_nmi_state"};

static void rp_state_line(rp_state *r, uint64_t ns, const char *rest)
{
    int v[12];
    if (sscanf(rest, "%d %d %d %d %d %d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8],
               &v[9], &v[10]) < 11)
        return;
    bool m1 = r->m.model == RL_TRS80_MODEL1;
    rl_trs80_catch_up(&r->m, rp_at(r, ns));
    for (int i = 0; i < 11; i++) {
        if (v[i] < 0 || (m1 && i >= 1 && i <= 7 && i != 4) || (!m1 && i >= 8))
            continue;
        int got = rp_field(r, RP_STATE_NAMES[i], ns);
        char buf[160];
        snprintf(buf, sizeof buf, "S %lu %s mame %d relift %d", (unsigned long)ns, RP_STATE_NAMES[i], v[i], got);
        rp_count(r, RP_STATE, got != v[i], buf);
    }
}

#define RP_MAXN 8
#define RP_MAXE 8192

typedef struct {
    uint64_t t;
    int idx, from, to;
} rp_edge;

static void rp_poll(rp_state *r, rp_source *src, uint64_t start, uint64_t dur, uint64_t step, char names[RP_MAXN][32],
                    int nn)
{
    static rp_edge me[RP_MAXE], re[RP_MAXE];
    int nm = 0, nr = 0;
    const char *line;
    while ((line = src->next(src->user))) {
        if (!strncmp(line, "ENDPOLL", 7))
            break;
        if (line[0] != 'E' || line[1] != ' ') {
            src->back(src->user);
            break;
        }
        unsigned long t;
        char nm_[32];
        int a, b;
        if (sscanf(line, "E %lu %31s %d %d", &t, nm_, &a, &b) == 4 && nm < RP_MAXE) {
            for (int i = 0; i < nn; i++)
                if (!strcmp(names[i], nm_))
                    me[nm++] = (rp_edge){t, i, a, b};
        }
    }
    bool m1 = r->m.model == RL_TRS80_MODEL1;
    int last[RP_MAXN];
    for (int i = 0; i < nn; i++)
        last[i] = rp_field(r, names[i], start);
    for (uint64_t t = start + step; t <= start + dur; t += step) {
        rl_trs80_catch_up(&r->m, rp_at(r, t));
        for (int i = 0; i < nn; i++) {
            int v = rp_field(r, names[i], t);
            if (v != last[i] && nr < RP_MAXE)
                re[nr++] = (rp_edge){t, i, last[i], v};
            last[i] = v;
        }
    }
    uint64_t tol = r->tolerance > step ? r->tolerance : step;
    for (int k = 0; k < nn; k++) {
        if (!m1 && !strncmp(names[k], "cpu.", 4))
            continue;
        int i = 0, j = 0;
        for (;;) {
            while (i < nm && me[i].idx != k)
                i++;
            while (j < nr && re[j].idx != k)
                j++;
            if (i >= nm && j >= nr)
                break;
            char buf[400];
            if (i < nm && j < nr) {
                uint64_t dt = re[j].t > me[i].t ? re[j].t - me[i].t : me[i].t - re[j].t;
                int same = dt <= tol && me[i].to == re[j].to;
                if (same && dt > r->max_edge_dt)
                    r->max_edge_dt = dt;
                snprintf(buf, sizeof buf, "edge %s mame %lu %d->%d relift %lu %d->%d", names[k],
                         (unsigned long)me[i].t, me[i].from, me[i].to, (unsigned long)re[j].t, re[j].from, re[j].to);
                rp_count(r, RP_EDGE, !same, buf);
                i++;
                j++;
            } else if (i < nm) {
                snprintf(buf, sizeof buf, "edge mame only %s %lu %d->%d", names[k], (unsigned long)me[i].t,
                         me[i].from, me[i].to);
                rp_count(r, RP_EDGE, 1, buf);
                i++;
            } else {
                snprintf(buf, sizeof buf, "edge relift only %s %lu %d->%d", names[k], (unsigned long)re[j].t,
                         re[j].from, re[j].to);
                rp_count(r, RP_EDGE, 1, buf);
                j++;
            }
        }
    }
}

/** The frame as MAME sizes it, one byte per pixel (0 or 1) in out (at
 * least w * h bytes); returns false when relift's frame differs in size. */
static bool rp_frame(rp_state *r, uint64_t ns, unsigned w, unsigned h, uint8_t *out)
{
    rl_trs80_catch_up(&r->m, rp_at(r, ns));
    unsigned rw, rh;
    rl_trs80_screen_size(&r->m, &rw, &rh);
    size_t stride = (size_t)rw * 3;
    uint8_t *rgb = calloc(stride * rh, 1);
    if (!rgb)
        return false;
    rl_trs80_render(&r->m, rgb, stride, stride * rh);
    unsigned scale = rw == w * 2 ? 2 : 1;
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++)
            out[(size_t)y * w + x] =
                y < rh && x * scale < rw && rgb[(size_t)y * stride + (size_t)x * scale * 3] != 0;
    free(rgb);
    return rw == w * scale && rh == h;
}

static uint64_t rp_hash(const uint8_t *px, size_t n)
{
    uint64_t hsh = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) {
        hsh ^= px[i];
        hsh *= 0x100000001b3ull;
    }
    return hsh;
}

static void rp_pixels(rp_state *r, rp_source *src, uint64_t ns, unsigned w, unsigned h)
{
    uint8_t *px = malloc((size_t)w * h);
    if (!px)
        return;
    bool size_ok = rp_frame(r, ns, w, h, px);
    unsigned diff = 0;
    for (unsigned y = 0; y < h; y++) {
        const char *line = src->next(src->user);
        if (!line)
            break;
        for (unsigned x = 0; x < w; x++) {
            char c = line[x / 4];
            unsigned v = (unsigned)(c >= 'a' ? c - 'a' + 10 : c - '0');
            int mo = (v >> (3 - x % 4)) & 1;
            r->n[RP_PIXEL]++;
            if (mo != px[(size_t)y * w + x]) {
                diff++;
                r->diff[RP_PIXEL]++;
            }
        }
    }
    char buf[120];
    snprintf(buf, sizeof buf, "frame %lu %ux%u differ %u", (unsigned long)ns, w, h, diff);
    rp_count(r, RP_FRAME, diff != 0 || !size_ok, buf);
    free(px);
}

static void rp_pixel_hash(rp_state *r, uint64_t ns, unsigned w, unsigned h, uint64_t want)
{
    uint8_t *px = malloc((size_t)w * h);
    if (!px)
        return;
    bool size_ok = rp_frame(r, ns, w, h, px);
    uint64_t got = rp_hash(px, (size_t)w * h);
    char buf[120];
    snprintf(buf, sizeof buf, "frame %lu %ux%u hash %016llx relift %016llx", (unsigned long)ns, w, h,
             (unsigned long long)want, (unsigned long long)got);
    rp_count(r, RP_FRAME, got != want || !size_ok, buf);
    free(px);
}

/** Replay every line of src; returns false when a line is not understood
 * or the machine can't be made. */
static bool rp_run(rp_state *r, rl_trs80_model model, size_t ram, const uint8_t *rom, size_t rom_len,
                   const uint8_t *chargen, rp_source *src)
{
    if (!rl_trs80_init(&r->m, model, rom, rom_len, chargen, model == RL_TRS80_MODEL1 ? 0x400 : 0x800, ram))
        return false;
    const char *line;
    while ((line = src->next(src->user))) {
        unsigned long ns;
        unsigned a, v, b, c, d;
        unsigned long long hv;
        int off = 0;
        char buf[160];
        if (sscanf(line, "MW %lu %x %x", &ns, &a, &v) == 3) {
            rl_trs80_write(&r->m, (uint16_t)a, (uint8_t)v, rp_at(r, ns));
        } else if (sscanf(line, "MR %lu %x %x", &ns, &a, &v) == 3) {
            unsigned got = rl_trs80_read(&r->m, (uint16_t)a, rp_at(r, ns));
            snprintf(buf, sizeof buf, "MR %lu %04X mame %02X relift %02X", ns, a, v, got);
            rp_count(r, RP_READ, got != v, buf);
        } else if (sscanf(line, "OW %lu %x %x", &ns, &a, &v) == 3) {
            rl_trs80_out(&r->m, (uint16_t)a, (uint8_t)v, rp_at(r, ns));
        } else if (sscanf(line, "IR %lu %x %x", &ns, &a, &v) == 3) {
            unsigned got = rl_trs80_in(&r->m, (uint16_t)a, rp_at(r, ns));
            snprintf(buf, sizeof buf, "IR %lu %02X mame %02X relift %02X", ns, a, v, got);
            rp_count(r, RP_READ, got != v, buf);
        } else if (sscanf(line, "MRANGE %lu %x %x %x %n", &ns, &a, &b, &c, &off) == 4 && off > 0) {
            const char *p = line + off;
            for (unsigned x = a; x <= b && p[0] && p[1]; x += c, p += 2) {
                unsigned mv;
                if (sscanf(p, "%2x", &mv) != 1)
                    break;
                unsigned got = rl_trs80_read(&r->m, (uint16_t)x, rp_at(r, ns));
                snprintf(buf, sizeof buf, "MRANGE %lu %04X mame %02X relift %02X", ns, x, mv, got);
                rp_count(r, RP_READ, got != mv, buf);
            }
        } else if (sscanf(line, "MFILL %lu %x %x %x", &ns, &a, &b, &d) == 4) {
            for (unsigned x = a; x <= b; x++)
                rl_trs80_write(&r->m, (uint16_t)x, (uint8_t)((x * 7 + d + (x >> 8)) & 0xFF), rp_at(r, ns));
        } else if (sscanf(line, "K %lu %u %u %u", &ns, &a, &b, &v) == 4) {
            if (!strstr(line, "none")) {
                rl_trs80_catch_up(&r->m, rp_at(r, ns));
                rl_trs80_key(&r->m, a, b, v != 0);
            }
        } else if (!strncmp(line, "S ", 2)) {
            if (sscanf(line, "S %lu %n", &ns, &off) >= 1)
                rp_state_line(r, ns, line + off);
        } else if (!strncmp(line, "POLL ", 5)) {
            unsigned long dur, step;
            if (sscanf(line, "POLL %lu %lu %lu %n", &ns, &dur, &step, &off) < 3)
                return false;
            char names[RP_MAXN][32];
            int nn = 0;
            const char *p = line + off;
            while (nn < RP_MAXN && *p) {
                int len = 0;
                if (sscanf(p, "%31s%n", names[nn], &len) != 1)
                    break;
                nn++;
                p += len;
                while (*p == ' ' || *p == '\n')
                    p++;
            }
            rp_poll(r, src, ns, dur, step, names, nn);
        } else if (sscanf(line, "PH %lu %u %u %llx", &ns, &a, &b, &hv) == 4) {
            rp_pixel_hash(r, ns, a, b, hv);
        } else if (sscanf(line, "P %lu %u %u", &ns, &a, &b) == 3) {
            rp_pixels(r, src, ns, a, b);
        } else if (!strncmp(line, "TAPE ", 5)) {
            if (r->cas && sscanf(line, "TAPE %lu", &ns) == 1) {
                rl_trs80_insert_tape(&r->m, r->cas, r->cas_len, r->level1, rp_at(r, ns));
                r->m.tape_ns = ns;
                r->m.tape_level = rl_trs80_tape_level(&r->m.tape, rl_trs80_tape_sample_at(&r->m.tape, ns));
            }
        } else if (!strncmp(line, "error", 5)) {
            return false;
        }
    }
    return true;
}

/** The stub ROM (len bytes) and character generator (len bytes) the MAME
 * runs used, as check/oracle/mame/trs80/stubs.py writes them for the idle
 * variant. */
static void rp_stub_rom(uint8_t *rom, size_t len)
{
    static const uint8_t start[4] = {0xF3, 0x31, 0x00, 0x20};
    for (size_t a = 0; a < len; a++)
        rom[a] = (uint8_t)(((a * 7 + 3) ^ (a >> 8)) & 0xFF);
    for (size_t i = 0; i < 4 && i < len; i++)
        rom[i] = start[i];
    if (len > 0x66) {
        rom[0x04] = 0x18;
        rom[0x05] = 0xFE;
        rom[0x38] = 0x76;
        rom[0x66] = 0x76;
    }
}

static void rp_stub_chargen(uint8_t *cg, size_t len)
{
    for (size_t i = 0; i < len; i++)
        cg[i] = (uint8_t)(((i * 29) ^ ((i >> 3) * 7) ^ (i >> 7)) & 0xFF);
}

#endif
