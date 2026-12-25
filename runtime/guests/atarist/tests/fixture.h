/**
 * @file fixture.h
 * @brief Shared helpers of the ST machine tests: a machine on synthetic
 * data, bus accessors at a given time, and a synthetic 9-sector MFM disk.
 */
#ifndef RELIFT_ATARIST_TESTS_FIXTURE_H
#define RELIFT_ATARIST_TESTS_FIXTURE_H

#include <stdlib.h>
#include <string.h>

#include "runner.h"
#include "st.h"

#define MS 1000000ull

static inline bool boot(rl_st *m, rl_st_model model, bool ntsc, bool mono, unsigned kib)
{
    rl_st_config cfg = {.model = model, .ntsc = ntsc, .mono = mono, .ram_kib = kib};
    return rl_st_init(m, &cfg);
}

static inline uint8_t rd8(rl_st *m, uint32_t a, uint64_t t)
{
    uint32_t v = 0xDEADu;
    if (rl_st_read(m, a, 1, true, t, &v) != RL_ST_OK)
        return 0xEE;
    return (uint8_t)v;
}

static inline uint32_t rd16(rl_st *m, uint32_t a, uint64_t t)
{
    uint32_t v = 0xDEADBEEFu;
    if (rl_st_read(m, a, 2, true, t, &v) != RL_ST_OK)
        return 0xEEEEEEEEu;
    return v;
}

static inline void wr8(rl_st *m, uint32_t a, uint8_t v, uint64_t t)
{
    rl_st_write(m, a, 1, true, t, v);
}

static inline void wr16(rl_st *m, uint32_t a, uint16_t v, uint64_t t)
{
    rl_st_write(m, a, 2, true, t, v);
}

#define MFP_REG(r) (0xFFFA01u + 2u * (unsigned)(r))
#define ACIA_KBD_CTL 0xFFFC00u
#define ACIA_KBD_DATA 0xFFFC02u
#define ACIA_MIDI_CTL 0xFFFC04u
#define ACIA_MIDI_DATA 0xFFFC06u
#define YM_SELECT 0xFF8800u
#define YM_DATA 0xFF8802u
#define DMA_DATA 0xFF8604u
#define DMA_MODE 0xFF8606u

#define DISK_SECTORS 9u
#define DISK_TRACKS 4u

typedef struct fx_disk {
    rl_floppy_image img;
    rl_floppy_sector secs[DISK_TRACKS][DISK_SECTORS];
    uint8_t data[DISK_TRACKS][DISK_SECTORS][512];
} fx_disk;

static inline uint8_t fx_byte(unsigned track, unsigned sector, unsigned i)
{
    return (uint8_t)(track * 53u + sector * 17u + i * 5u + 3u);
}

static inline void fx_disk_make(fx_disk *d)
{
    memset(d, 0, sizeof *d);
    rl_floppy_image *im = &d->img;
    im->cylinders = 2;
    im->heads = 2;
    im->form = RL_FLOPPY_FORM_3_5;
    im->rpm = 300;
    im->tracks = calloc(DISK_TRACKS, sizeof *im->tracks);
    for (unsigned t = 0; t < DISK_TRACKS; t++) {
        rl_floppy_track *tr = &im->tracks[t];
        tr->kind = RL_FLOPPY_TRACK_SECTORS;
        tr->sec.encoding = RL_FLOPPY_MFM;
        tr->sec.cell = 2000;
        tr->sec.gap4a = 80;
        tr->sec.gap1 = 50;
        tr->sec.gap2 = 22;
        tr->sec.gap3 = 40;
        tr->sec.filler = 0x4E;
        tr->sec.count = DISK_SECTORS;
        tr->sec.sectors = d->secs[t];
        for (unsigned i = 0; i < DISK_SECTORS; i++) {
            rl_floppy_sector *s = &d->secs[t][i];
            s->c = (uint8_t)(t / 2);
            s->h = (uint8_t)(t % 2);
            s->r = (uint8_t)(i + 1);
            s->n = 2;
            s->copies = 1;
            s->position = -1;
            s->length = 512;
            s->data = d->data[t][i];
            for (unsigned b = 0; b < 512; b++)
                d->data[t][i][b] = fx_byte(t, i + 1, b);
        }
    }
}

static inline void fx_disk_free(fx_disk *d)
{
    free(d->img.tracks);
}

static inline uint64_t run_to_next(rl_st *m, uint64_t t)
{
    uint64_t n = rl_st_next_event(m, t);
    return n == UINT64_MAX ? t + MS : n;
}

#endif
