/**
 * @file disc.c
 * @brief CUE and raw BIN images, plus a 2048-byte/sector ISO presented as
 * a single Mode 1 track. Raw audio and mixed-mode images still need a CUE.
 * Each CUE
 * track is MODE1/2352, MODE2/2352 or AUDIO; the sheet's FILE, TRACK,
 * INDEX 00, INDEX 01, PREGAP and POSTGAP lines are read, and other lines
 * (CATALOG, FLAGS, ISRC, TITLE, PERFORMER, REM) are skipped.
 *
 * Disc positions count sectors from 00:00:00, 75 per second; track 1's
 * INDEX 01 at file offset 0 is 00:02:00 (position 150), as on every PS1
 * disc. Sectors no file holds (the first 150, PREGAP and POSTGAP gaps) read
 * as zeros.
 *
 * Facts: the CDRWIN cue sheet format; psx-spx "CDROM Format" for the
 * 2352-byte sector layout.
 */
#include "ps1.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FILES 99

/** @brief One track: positions on the disc, and base, the position of its file's frame 0. Sectors of [data, data_end) come from the file, the rest of [index0, end) read as zeros. */
typedef struct disc_track {
    uint8_t type;
    uint32_t index0;
    uint32_t index1;
    uint32_t data;
    uint32_t data_end;
    uint32_t end;
    uint32_t base;
    int file;
} disc_track;

struct rl_ps1_disc {
    FILE *files[MAX_FILES];
    int nfiles;
    disc_track track[RL_PS1_DISC_MAX_TRACKS];
    uint32_t ntracks;
    uint32_t leadout;
    bool cooked;
};

static void set_err(char *err, size_t n, const char *msg, const char *arg)
{
    if (err && n)
        snprintf(err, n, "%s%s%s", msg, arg ? ": " : "", arg ? arg : "");
}

static bool msf(const char *s, uint32_t *out)
{
    unsigned mm, ss, ff;
    if (sscanf(s, "%u:%u:%u", &mm, &ss, &ff) != 3 || ss > 59 || ff > 74)
        return false;
    *out = (mm * 60u + ss) * 75u + ff;
    return true;
}

static long frames_of(FILE *f, long stride)
{
    if (fseek(f, 0, SEEK_END) != 0)
        return -1;
    long n = ftell(f);
    if (n < 0 || n % stride)
        return -1;
    return n / stride;
}

/** @brief The FILE line's name: quoted, or up to the next blank. */
static bool file_name(const char *p, char *name, size_t n)
{
    while (*p == ' ' || *p == '\t')
        p++;
    size_t i = 0;
    if (*p == '"') {
        for (p++; *p && *p != '"'; p++)
            if (i + 1 < n)
                name[i++] = *p;
        if (*p != '"')
            return false;
    } else {
        for (; *p && !isspace((unsigned char)*p); p++)
            if (i + 1 < n)
                name[i++] = *p;
    }
    name[i] = 0;
    return i > 0;
}

void rl_ps1_disc_close(rl_ps1_disc *d)
{
    if (!d)
        return;
    for (int i = 0; i < d->nfiles; i++)
        if (d->files[i])
            fclose(d->files[i]);
    free(d);
}

/**
 * @brief Lays out the tracks once every file's length is known. A file's
 * frames follow the end of the previous file on the disc (the first file
 * from position 150); PREGAP and POSTGAP insert sectors no file holds.
 * Within a track, file frame f is at position base + f.
 */
static bool layout(rl_ps1_disc *d, const long *file_frames, const uint32_t *pregap, const uint32_t *postgap, const uint32_t *idx0, const uint32_t *idx1, const bool *has0)
{
    uint32_t cursor = 150, base = 150;
    for (uint32_t t = 0; t < d->ntracks; t++) {
        disc_track *k = &d->track[t];
        bool first_in_file = t == 0 || d->track[t - 1].file != k->file;
        bool last_in_file = t + 1 == d->ntracks || d->track[t + 1].file != k->file;
        uint32_t start = has0[t] ? idx0[t] : idx1[t];
        if (first_in_file) {
            if (start != 0)
                return false;
            base = cursor;
        }
        base += pregap[t];
        k->base = base;
        k->index1 = base + idx1[t];
        k->data = base + start;
        k->index0 = t == 0 ? 0 : (has0[t] ? base + idx0[t] : k->index1 - pregap[t]);
        uint32_t stop = last_in_file ? (uint32_t)file_frames[k->file] : (has0[t + 1] ? idx0[t + 1] : idx1[t + 1]);
        if (stop < start)
            return false;
        k->data_end = base + stop;
        k->end = k->data_end + postgap[t];
        base += postgap[t];
        if (last_in_file)
            cursor = k->end;
    }
    d->leadout = d->ntracks ? d->track[d->ntracks - 1].end : 150;
    return true;
}

rl_ps1_disc *rl_ps1_disc_open_cue(const char *cue_path, char *err, size_t errlen)
{
    FILE *cue = fopen(cue_path, "rb");
    if (!cue) {
        set_err(err, errlen, "cannot open the cue sheet", cue_path);
        return NULL;
    }
    rl_ps1_disc *d = calloc(1, sizeof *d);
    if (!d) {
        fclose(cue);
        return NULL;
    }
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", cue_path);
    char *slash = strrchr(dir, '/');
    char *bslash = strrchr(dir, '\\');
    if (bslash && (!slash || bslash > slash))
        slash = bslash;
    if (slash)
        slash[1] = 0;
    else
        dir[0] = 0;

    static const uint32_t none = UINT32_MAX;
    long file_frames[MAX_FILES];
    uint32_t pregap[RL_PS1_DISC_MAX_TRACKS] = {0}, postgap[RL_PS1_DISC_MAX_TRACKS] = {0};
    uint32_t idx0[RL_PS1_DISC_MAX_TRACKS], idx1[RL_PS1_DISC_MAX_TRACKS];
    bool has0[RL_PS1_DISC_MAX_TRACKS] = {false};
    for (uint32_t i = 0; i < RL_PS1_DISC_MAX_TRACKS; i++)
        idx0[i] = idx1[i] = none;
    char line[1024];
    bool ok = true;
    while (ok && fgets(line, sizeof line, cue)) {
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        char word[16] = {0};
        sscanf(p, "%15s", word);
        char *rest = p + strlen(word);
        if (!strcmp(word, "FILE")) {
            char name[512], path[1600];
            if (d->nfiles == MAX_FILES || !file_name(rest, name, sizeof name)) {
                set_err(err, errlen, "bad FILE line", NULL);
                ok = false;
                break;
            }
            if (name[0] == '/' || (name[0] && name[1] == ':'))
                snprintf(path, sizeof path, "%s", name);
            else
                snprintf(path, sizeof path, "%s%s", dir, name);
            FILE *f = fopen(path, "rb");
            long n = f ? frames_of(f, RL_PS1_SECTOR_SIZE) : -1;
            if (!f || n < 0) {
                if (f)
                    fclose(f);
                set_err(err, errlen, f ? "a track file is not whole 2352-byte sectors" : "cannot open a track file", path);
                ok = false;
                break;
            }
            file_frames[d->nfiles] = n;
            d->files[d->nfiles++] = f;
        } else if (!strcmp(word, "TRACK")) {
            unsigned num;
            char type[32];
            if (d->nfiles == 0 || d->ntracks == RL_PS1_DISC_MAX_TRACKS || sscanf(rest, "%u %31s", &num, type) != 2 || num != d->ntracks + 1) {
                set_err(err, errlen, "bad TRACK line", NULL);
                ok = false;
                break;
            }
            uint8_t ty;
            if (!strcmp(type, "AUDIO"))
                ty = RL_PS1_TRACK_AUDIO;
            else if (!strcmp(type, "MODE1/2352"))
                ty = RL_PS1_TRACK_MODE1;
            else if (!strcmp(type, "MODE2/2352"))
                ty = RL_PS1_TRACK_MODE2;
            else {
                set_err(err, errlen, "only AUDIO, MODE1/2352 and MODE2/2352 tracks are read", type);
                ok = false;
                break;
            }
            d->track[d->ntracks].type = ty;
            d->track[d->ntracks].file = d->nfiles - 1;
            d->ntracks++;
        } else if (!strcmp(word, "INDEX") || !strcmp(word, "PREGAP") || !strcmp(word, "POSTGAP")) {
            if (d->ntracks == 0) {
                set_err(err, errlen, "an INDEX or gap before the first TRACK", NULL);
                ok = false;
                break;
            }
            uint32_t t = d->ntracks - 1, v;
            unsigned n = 0;
            char time[32];
            if (!strcmp(word, "INDEX")) {
                if (sscanf(rest, "%u %31s", &n, time) != 2 || !msf(time, &v)) {
                    set_err(err, errlen, "bad INDEX line", NULL);
                    ok = false;
                    break;
                }
                if (n == 0) {
                    idx0[t] = v;
                    has0[t] = true;
                } else if (n == 1) {
                    idx1[t] = v;
                }
            } else {
                if (sscanf(rest, "%31s", time) != 1 || !msf(time, &v)) {
                    set_err(err, errlen, "bad gap line", NULL);
                    ok = false;
                    break;
                }
                if (word[1] == 'R')
                    pregap[t] = v;
                else
                    postgap[t] = v;
            }
        }
    }
    fclose(cue);
    if (ok && d->ntracks == 0) {
        set_err(err, errlen, "the cue sheet names no track", NULL);
        ok = false;
    }
    for (uint32_t t = 0; ok && t < d->ntracks; t++)
        if (idx1[t] == none || (has0[t] && idx0[t] > idx1[t])) {
            set_err(err, errlen, "a track has no INDEX 01, or INDEX 00 after it", NULL);
            ok = false;
        }
    if (ok && !layout(d, file_frames, pregap, postgap, idx0, idx1, has0)) {
        set_err(err, errlen, "the tracks do not fit their files", NULL);
        ok = false;
    }
    if (!ok) {
        rl_ps1_disc_close(d);
        return NULL;
    }
    return d;
}

static bool extension(const char *ext, const char *want)
{
    if (!ext)
        return false;
    while (*ext && tolower((unsigned char)*ext) == *want) {
        ext++;
        want++;
    }
    return !*ext && !*want;
}

rl_ps1_disc *rl_ps1_disc_open(const char *path, char *err, size_t errlen)
{
    const char *ext = strrchr(path, '.');
    if (extension(ext, ".cue"))
        return rl_ps1_disc_open_cue(path, err, errlen);
    bool cooked = extension(ext, ".iso");
    if (!cooked && !extension(ext, ".bin")) {
        set_err(err, errlen, "expected a .cue, raw .bin or cooked .iso image", path);
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_err(err, errlen, "cannot open the disc image", path);
        return NULL;
    }
    long n = frames_of(f, cooked ? 2048 : RL_PS1_SECTOR_SIZE);
    if (n <= 0 || (uint64_t)n > UINT32_MAX - 150u) {
        set_err(err, errlen, cooked ? "ISO is not whole 2048-byte sectors" : "BIN is not whole 2352-byte sectors", path);
        fclose(f);
        return NULL;
    }
    uint8_t type = RL_PS1_TRACK_MODE1;
    if (!cooked) {
        static const uint8_t sync[12] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0};
        uint8_t head[16];
        if (fseek(f, 0, SEEK_SET) != 0 || fread(head, 1, sizeof head, f) != sizeof head ||
                memcmp(head, sync, sizeof sync) || (head[15] != 1 && head[15] != 2)) {
            set_err(err, errlen, "raw BIN needs a Mode 1 or Mode 2 data track (use CUE for track metadata)", path);
            fclose(f);
            return NULL;
        }
        if (head[15] == 2)
            type = RL_PS1_TRACK_MODE2;
    }
    rl_ps1_disc *d = calloc(1, sizeof *d);
    if (!d) {
        set_err(err, errlen, "cannot allocate the disc image", path);
        fclose(f);
        return NULL;
    }
    d->cooked = cooked;
    d->files[0] = f;
    d->nfiles = 1;
    d->ntracks = 1;
    d->leadout = 150u + (uint32_t)n;
    d->track[0] = (disc_track){.type = type, .index1 = 150, .data = 150, .data_end = d->leadout,
                              .end = d->leadout, .base = 150};
    return d;
}

char rl_ps1_disc_region(rl_ps1_disc *d)
{
    uint8_t s[RL_PS1_SECTOR_SIZE];
    if (!rl_ps1_disc_read(d, 154, s))
        return 0;
    char text[96];
    uint32_t n = 0;
    uint32_t payload = s[15] == 1 ? 16u : 24u;
    for (uint32_t i = payload; i < payload + 0x800 && n + 1 < sizeof text; i++)
        if (s[i] > ' ' && s[i] < 0x7F)
            text[n++] = (char)s[i];
    text[n] = 0;
    const char *k = strstr(text, "SonyComputerEntertainment");
    if (!k)
        return 0;
    k += strlen("SonyComputerEntertainment");
    if (!strncmp(k, "Inc", 3))
        return 'I';
    if (!strncmp(k, "America", 7))
        return 'A';
    if (!strncmp(k, "Europe", 6))
        return 'E';
    return 0;
}

uint32_t rl_ps1_disc_tracks(const rl_ps1_disc *d)
{
    return d->ntracks;
}

uint32_t rl_ps1_disc_leadout(const rl_ps1_disc *d)
{
    return d->leadout;
}

bool rl_ps1_disc_track(const rl_ps1_disc *d, uint32_t n, rl_ps1_track *out)
{
    if (n < 1 || n > d->ntracks)
        return false;
    const disc_track *k = &d->track[n - 1];
    out->type = k->type;
    out->index0 = k->index0;
    out->index1 = k->index1;
    out->end = k->end;
    return true;
}

uint32_t rl_ps1_disc_track_at(const rl_ps1_disc *d, uint32_t pos)
{
    for (uint32_t t = d->ntracks; t > 0; t--)
        if (pos >= d->track[t - 1].index0)
            return pos < d->leadout ? t : 0;
    return d->ntracks ? 1 : 0;
}

static uint8_t to_bcd(uint32_t n) { return (uint8_t)((n / 10u) << 4 | (n % 10u)); }

bool rl_ps1_disc_read(rl_ps1_disc *d, uint32_t pos, uint8_t out[RL_PS1_SECTOR_SIZE])
{
    memset(out, 0, RL_PS1_SECTOR_SIZE);
    if (pos >= d->leadout)
        return false;
    uint32_t t = rl_ps1_disc_track_at(d, pos);
    if (!t)
        return false;
    const disc_track *k = &d->track[t - 1];
    if (pos < k->data || pos >= k->data_end)
        return true;
    long frame = (long)(pos - k->base);
    long stride = d->cooked ? 2048 : RL_PS1_SECTOR_SIZE;
    FILE *f = d->files[k->file];
    if (fseek(f, frame * stride, SEEK_SET) != 0)
        return false;
    /* A cooked ISO supplies user data only; the CD controller still reads a
     * sync/header and mode as if this were a Mode 1 sector. EDC/ECC are absent. */
    uint8_t *dest = out;
    if (d->cooked) {
        memset(out + 1, 0xFF, 10);
        out[12] = to_bcd(pos / 4500u);
        out[13] = to_bcd(pos / 75u % 60u);
        out[14] = to_bcd(pos % 75u);
        out[15] = 1;
        dest += 16;
    }
    if (fread(dest, 1, (size_t)stride, f) == (size_t)stride)
        return true;
    memset(out, 0, RL_PS1_SECTOR_SIZE);
    return false;
}
