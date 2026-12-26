/**
 * @file relift-replay.c
 * @brief Replays a MAME WD oracle log (oracle.lua) through runtime/chips/wd
 * and runtime/chips/floppy on the same disk and counts where relift differs.
 *
 * usage: relift-replay MODEL CLOCK_HZ DISK.rlfloppy DRIVE LOG [fm]
 * MODEL is fd1771, fd1793, mb8877 or wd1772; DRIVE is ss40 or ds40.
 *
 * Every register access of the log is made at the picosecond MAME made it
 * (the last field of a W or R line; oracle.lua starts on a whole
 * nanosecond, so it is the nanosecond field times 1000) and the value read
 * is compared, except that a data register access waits
 * for relift's own DRQ for up to one poll interval (the largest wait is
 * printed). Between a command's B and F lines MAME sampled DRQ, INTRQ and
 * its status on a grid (every POLL ns at 3 mod POLL, the third field of
 * the B line; the command itself was written 62 ns after a grid point, so
 * that no event of the controller's clock falls on one) and logged each change
 * (E lines). Each DRQ rise and INTRQ change of relift, exact to the
 * nanosecond, is matched in order with MAME's: a pair agrees when relift's
 * time lies in the poll window MAME saw it in, (seen - POLL, seen], and the
 * error of a pair is its distance outside that window. The result is one
 * line per command, totals per command type, and an overall total.
 *
 * MAME's drive turns once in 200,000,002.98 ns at 300 rpm (it computes
 * 60 / rpm in single precision) while it places a flux cell at its position
 * in ns from the revolution's start; the replay gives relift's drive the
 * same timing with rl_floppy_drive_set_timing (a 200,000,002,980 ps
 * revolution whose positions span 200,000,000 ns), so the comparison
 * measures the controller (REPLAY_EXACT_REV=1 keeps relift's exact 200 ms).
 * Reads of the weak sector (cylinder 3, sector 5) are random on both sides
 * and counted apart.
 *
 * For a Hatari log (check/oracle/hatari/to_replay.py) REPLAY_INDEX_NS puts
 * an index pulse where Hatari had its first one, REPLAY_EXACT_REV=1 keeps
 * the 200 ms revolution Hatari also has, and REPLAY_DMA=1 takes every byte
 * on DRQ the way the ST's DMA chip does.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "floppy.h"
#include "wd.h"

#define MAXE 400000
#define MAXC 65536

typedef struct {
    uint64_t t;
    int drq, intrq;
} ev;

typedef struct {
    const char *name;
    unsigned cmds, events, diff, reads, rdiff;
    uint64_t maxdt;
} group;

static group groups[6] = {
    {"I restore/seek/step", 0, 0, 0, 0, 0, 0},
    {"II read/write sector", 0, 0, 0, 0, 0, 0},
    {"III read address/track, write track", 0, 0, 0, 0, 0, 0},
    {"IV force interrupt", 0, 0, 0, 0, 0, 0},
    {"register access outside commands", 0, 0, 0, 0, 0, 0},
    {"II read of the weak sector (random by design)", 0, 0, 0, 0, 0, 0},
};

static ev rl_ev[MAXE];
static unsigned n_rl;
static int cur_drq, cur_intrq;
static ev mame[MAXC], mclean[MAXC], clean[MAXC];
static unsigned n_mame;
static unsigned verbose;

static rl_wd *w;
static rl_floppy_drive d;
static uint64_t poll = 250, phase = 3, cmd_t, f_t;
static uint8_t cmd;
static int g = 4;
static unsigned ev_start;
static ev seed;

static void on_drq(void *u, uint64_t ns, bool level)
{
    (void)u;
    cur_drq = level;
    if (n_rl < MAXE)
        rl_ev[n_rl++] = (ev){ns, cur_drq, cur_intrq};
}

static void on_intrq(void *u, uint64_t ns, bool level)
{
    (void)u;
    cur_intrq = level;
    if (n_rl < MAXE)
        rl_ev[n_rl++] = (ev){ns, cur_drq, cur_intrq};
}

static int group_of(uint8_t c)
{
    if (!(c & 0x80))
        return 0;
    if ((c & 0xC0) == 0x80)
        return 1;
    if ((c & 0xF0) == 0xD0)
        return 3;
    return 2;
}

static uint64_t access_t[MAXC];
static unsigned n_access;

static bool is_access(uint64_t t)
{
    for (unsigned i = n_access; i > 0; i--)
        if (access_t[i - 1] == t)
            return true;
    return false;
}

static uint64_t grid(uint64_t t)
{
    if (t < phase)
        return phase;
    return (t - phase + poll - 1) / poll * poll + phase;
}

static bool dma;
static void service_to(uint64_t t)
{
    if (!dma)
        return;
    uint64_t u = 0;
    for (;;) {
        uint64_t n = rl_wd_next_event(w, u);
        if (n == UINT64_MAX || n > t)
            break;
        if (rl_wd_drq(w, n))
            (void)rl_wd_read(w, n, RL_WD_DATA);
        u = n;
    }
}

static uint64_t data_time(uint64_t t, uint64_t *lag)
{
    uint64_t u = t;
    while (!rl_wd_drq(w, u)) {
        uint64_t n = rl_wd_next_event(w, u);
        if (n == UINT64_MAX || n > t + poll)
            return t;
        u = n;
    }
    if (u - t > *lag)
        *lag = u - t;
    if (n_access < MAXC)
        access_t[n_access++] = u;
    return u;
}

static uint64_t at_ps(const char *line, uint64_t ns)
{
    unsigned long long t, ps;
    unsigned a, c;
    if (sscanf(line + 2, "%llu %u %x %llu", &t, &a, &c, &ps) == 4 && ps / 1000 == ns)
        return ps;
    return ns * 1000;
}

static uint64_t moved_ps(uint64_t ps, unsigned long long *t, uint64_t *lag)
{
    uint64_t u = data_time(*t, lag);
    if (u == *t)
        return ps;
    *t = u;
    return u * 1000;
}

static void finish(uint64_t until)
{
    uint64_t lim = f_t + poll < until && !getenv("REPLAY_LATE") ? f_t + poll : until;
    service_to(lim);
    rl_wd_run(w, lim);
    unsigned m = 0, mm = 0;
    int pd = seed.drq, pi = seed.intrq;
    int sd = pd, si = pi;
    uint64_t slot = 0, rise_t = 0, ich_t = 0;
    bool open = false, sticky = false;
    for (unsigned i = ev_start; i <= n_rl && m < MAXC; i++) {
        bool end = i == n_rl || rl_ev[i].t > lim || (rl_ev[i].t >= f_t && !rl_ev[i].intrq && si == 1);
        uint64_t s = end ? UINT64_MAX : grid(rl_ev[i].t);
        if (open && s != slot) {
            bool rise = (sd && !pd) || sticky;
            bool ich = si != pi;
            if (rise)
                clean[m++] = (ev){rise_t, 1, ich ? si : pi};
            if (ich && m < MAXC) {
                if (rise)
                    m--;
                clean[m++] = (ev){ich_t, rise, si};
            }
            pd = sd;
            pi = si;
            open = false;
            sticky = false;
        }
        if (end)
            break;
        if (!open) {
            open = true;
            slot = s;
        }
        if (rl_ev[i].drq && !sd)
            rise_t = rl_ev[i].t;
        if (!rl_ev[i].drq && sd && rise_t >= slot - poll && is_access(rl_ev[i].t))
            sticky = true;
        if (rl_ev[i].intrq != si)
            ich_t = rl_ev[i].t;
        sd = rl_ev[i].drq;
        si = rl_ev[i].intrq;
    }
    pd = -1;
    pi = -1;
    for (unsigned i = 0; i < n_mame; i++) {
        if (mame[i].drq < 0) {
            pd = 0;
            continue;
        }
        if (pd < 0) {
            pd = mame[i].drq;
            pi = mame[i].intrq;
            continue;
        }
        bool rise = mame[i].drq && !pd;
        bool ich = mame[i].intrq != pi;
        pd = mame[i].drq;
        pi = mame[i].intrq;
        if (rise || ich)
            mclean[mm++] = (ev){mame[i].t, rise, mame[i].intrq};
    }
    group *gr = &groups[g];
    unsigned cmp = mm > m ? mm : m;
    unsigned diff = 0;
    uint64_t maxdt = 0;
    for (unsigned i = 0; i < cmp; i++) {
        if (i >= m || i >= mm || clean[i].drq != mclean[i].drq || clean[i].intrq != mclean[i].intrq) {
            diff++;
            if (verbose || diff <= 3)
                printf("edge %u differs: cmd %02X mame%s t=%llu d%d i%d relift t=%llu d%d i%d\n", i, cmd,
                       i < mm ? "" : " none", i < mm ? (unsigned long long)mclean[i].t : 0ull,
                       i < mm ? mclean[i].drq : -1, i < mm ? mclean[i].intrq : -1,
                       i < m ? (unsigned long long)clean[i].t : 0ull, i < m ? clean[i].drq : -1,
                       i < m ? clean[i].intrq : -1);
            continue;
        }
        uint64_t e = clean[i].t, mt = mclean[i].t;
        uint64_t dt = e > mt ? e - mt : (e + poll <= mt ? mt - poll - e + 1 : 0);
        if (dt) {
            diff++;
            if (verbose || diff <= 3)
                printf("edge %u time differs: cmd %02X d%d i%d mame seen at %llu (poll %llu) relift %llu (%llu ns "
                       "outside)\n",
                       i, cmd, clean[i].drq, clean[i].intrq, (unsigned long long)mt, (unsigned long long)poll,
                       (unsigned long long)e, (unsigned long long)dt);
        }
        if (dt > maxdt)
            maxdt = dt;
    }
    gr->events += cmp;
    gr->diff += diff;
    if (maxdt > gr->maxdt)
        gr->maxdt = maxdt;
    printf("cmd %02X at %llu: %u edges mame, %u relift, %u differ, max %llu ns, drive cyl %u\n", cmd,
           (unsigned long long)cmd_t, mm, m, diff, (unsigned long long)maxdt, rl_floppy_cylinder(&d));
}

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(b);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr, "usage: relift-replay MODEL CLOCK DISK DRIVE LOG [fm]\n");
        return 2;
    }
    rl_wd_model model = RL_WD_FD1793;
    if (!strcmp(argv[1], "fd1771"))
        model = RL_WD_FD1771;
    else if (!strcmp(argv[1], "mb8877"))
        model = RL_WD_MB8877;
    else if (!strcmp(argv[1], "wd1772"))
        model = RL_WD_WD1772;
    uint8_t inv = model == RL_WD_FD1771 ? 0xFF : 0x00;
    uint32_t hz = (uint32_t)strtoul(argv[2], NULL, 10);
    size_t len;
    uint8_t *bytes = slurp(argv[3], &len);
    rl_floppy_image img;
    if (!bytes || !rl_floppy_image_load(&img, bytes, len)) {
        fprintf(stderr, "bad disk\n");
        return 1;
    }
    verbose = getenv("REPLAY_VERBOSE") ? 1 : 0;
    dma = getenv("REPLAY_DMA") != NULL;
    rl_floppy_drive_init(&d, !strcmp(argv[4], "ss40") ? &rl_floppy_525_ss40 : &rl_floppy_525_ds40, 1);
    if (!getenv("REPLAY_EXACT_REV"))
        rl_floppy_drive_set_timing(&d, 0, 200000002980ull, 200000000u);
    w = rl_wd_new(model, hz, 1);
    rl_wd_callbacks(w, on_drq, on_intrq, NULL);
    rl_wd_reset(w, 0);
    rl_floppy_drive_insert(&d, 0, &img);
    uint64_t index0 = getenv("REPLAY_INDEX_NS") ? strtoull(getenv("REPLAY_INDEX_NS"), NULL, 10) : 0;
    if (index0)
        d.stopped_pos = RL_FLOPPY_ROTATION / 2;
    rl_wd_set_single_density(w, 0, argc > 6);
    if (model == RL_WD_FD1771)
        rl_wd_set_ready_line(w, 0, false);
    FILE *f = fopen(argv[5], "r");
    if (!f)
        return 1;
    char line[256];
    bool in_cmd = false, pending = false;
    uint8_t sector_reg = 0;
    int last_g = 4;
    uint64_t lag = 0;
    while (fgets(line, sizeof line, f)) {
        char k = line[0];
        unsigned long long t = 0;
        unsigned a = 0, b = 0, c = 0, s = 0;
        if (k != 'E' && sscanf(line + 2, "%llu", &t) == 1) {
            if (index0 && d.motor) {
                rl_wd_run(w, d.rev_start + 1);
                d.rev_start = index0 % d.rev_ns + (d.rev_start - index0 % d.rev_ns) / d.rev_ns * d.rev_ns;
                index0 = 0;
            }
            service_to(t);
        }
        if (k == 'M' && sscanf(line + 2, "%llu", &t) == 1) {
            rl_wd_set_drive(w, t, &d);
            if (model != RL_WD_WD1772)
                rl_floppy_mon_w(&d, t, true);
        } else if (k == 'B' && sscanf(line + 2, "%llu %u", &t, &a) == 2) {
            if (sscanf(line + 2, "%llu %u %u", &t, &a, &b) != 3)
                b = (unsigned)(t % a);
            if (pending) {
                finish(t);
                pending = false;
            }
            poll = a;
            phase = b;
            last_g = 4;
            in_cmd = true;
            cmd_t = t;
            n_mame = 0;
            n_access = 0;
        } else if (k == 'E' && sscanf(line + 2, "%llu %u %u %x", &t, &a, &b, &s) == 4) {
            if (n_mame < MAXC)
                mame[n_mame++] = (ev){t, (int)a, (int)b};
        } else if (k == 'W' && sscanf(line + 2, "%llu %u %x", &t, &a, &c) == 3) {
            bool start = in_cmd && a == 0 && n_mame == 0 && t == cmd_t;
            uint64_t ps = at_ps(line, t);
            if (in_cmd && a == 3)
                ps = moved_ps(ps, &t, &lag);
            if (start) {
                cmd = (uint8_t)(c ^ inv);
                g = group_of(cmd);
                if (g == 1 && !(cmd & 0x20) && sector_reg == 5 && rl_floppy_cylinder(&d) == 3)
                    g = 5;
                groups[g].cmds++;
            }
            rl_wd_write_ps(w, ps, a, (uint8_t)c);
            if (a == 2)
                sector_reg = (uint8_t)(c ^ inv);
            if (start) {
                ev_start = n_rl;
                seed = (ev){t, cur_drq, cur_intrq};
            } else if (in_cmd && a == 3 && n_mame < MAXC) {
                mame[n_mame++] = (ev){t, -1, 0};
            }
        } else if (k == 'R' && sscanf(line + 2, "%llu %u %x", &t, &a, &c) == 3) {
            uint64_t ps = at_ps(line, t);
            if (in_cmd && a == 3)
                ps = moved_ps(ps, &t, &lag);
            uint8_t v = rl_wd_read_ps(w, ps, a);
            group *gr = &groups[in_cmd ? g : last_g == 5 ? 5 : 4];
            if (in_cmd && a == 3 && n_mame < MAXC)
                mame[n_mame++] = (ev){t, -1, 0};
            gr->reads++;
            if (v != c) {
                gr->rdiff++;
                if (verbose || gr->rdiff <= 20)
                    printf("read differs: cmd %02X t=%llu reg %u mame %02X relift %02X\n", cmd, t, a, c, v);
            }
        } else if (k == 'F' && sscanf(line + 2, "%llu", &t) == 1) {
            in_cmd = false;
            pending = true;
            f_t = t;
            last_g = g;
        }
    }
    if (pending)
        finish(f_t + poll);
    fclose(f);
    unsigned te = 0, td = 0, tr = 0, trd = 0;
    for (int i = 0; i < 6; i++) {
        printf("| %s | %u cmds | %u edges, %u differ, max %llu ns | %u reads, %u differ |\n", groups[i].name,
               groups[i].cmds, groups[i].events, groups[i].diff, (unsigned long long)groups[i].maxdt, groups[i].reads,
               groups[i].rdiff);
        if (i == 5)
            continue;
        te += groups[i].events;
        td += groups[i].diff;
        tr += groups[i].reads;
        trd += groups[i].rdiff;
    }
    printf("TOTAL (weak sector apart) edges %u differ %u reads %u differ %u; data accesses waited up to %llu ns\n", te,
           td, tr, trd, (unsigned long long)lag);
    rl_wd_free(w);
    return td || trd ? 1 : 0;
}
