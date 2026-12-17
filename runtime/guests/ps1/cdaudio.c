/**
 * @file cdaudio.c
 * @brief CD audio into the SPU (ps1.h): CD-DA sectors while the drive
 * plays, and XA-ADPCM sectors while it reads with Setmode bit 6, decoded,
 * resampled from 37800 or 18900 Hz to 44100 Hz, and queued as stereo
 * frames the SPU takes one per step. The CD controller's ATV volumes, the
 * Mute command and ADPCTL's mute apply as a frame leaves the queue.
 *
 * Facts: psx-spx "CDROM Format" (XA-ADPCM header bytes, decode_sector,
 * decode_28_nibbles, the pos/neg tables, 25-point zigzag interpolation and
 * its seven tables, the six-step counter), "CDROM XA Subheader" (submode
 * and codinginfo bits), "CDROM Drive" (ATV0 to ATV3, ADPCTL, Mute,
 * "Data/ADPCM Sector Filtering/Delivery").
 *
 * inferred: psx-spx calls its zigzag formula "nearly correct, but with
 * small rounding errors"; it is used as written, each product shifted by
 * 15 (its "/8000h") before the sum, and the sum clamped (its tables sum to
 * about 7400h, not 8000h, and are kept as given). An 18900 Hz sector feeds
 * each decoded sample twice into the 37800 Hz path. The six-step counter,
 * "uninitialized random" at power-up, starts at 6. The decoder history
 * (old, older) and the ring buffers are kept from sector to sector and
 * cleared when a read or play starts (psx-spx: "maybe" reset on seeks).
 * 8-bit XA-ADPCM (psx-spx: four blocks of 28 signed bytes per sound group,
 * header bytes 4 to 7 one per block, blocks alternate left and right in
 * stereo) shifts a sample by 8 less its range, a range above 8 taken as 8;
 * inferred: psx-spx gives no range clamp for 8 bits. XA emphasis (coding
 * info bit 6) is not applied: psx-spx and Mednafen leave the sectors
 * unfiltered.
 */
#include "ps1_int.h"

#include <string.h>

/** @brief psx-spx "25-point Zigzag Interpolation", Table1 to Table7, indexes 1 to 29. */
static const int32_t ZIGZAG[7][29] = {
    {0, 0, 0, 0, 0, -2, 10, -34, 65, -84, 52, 9, -266, 1024, -2680, 9036, 26516, -6016, 3021, -1571, 848, -365, 107, 10, -16, 17, -8, 3, -1},
    {0, 0, 0, -2, 0, 3, -19, 60, -75, 162, -227, 306, -67, -615, 3229, 29883, -4532, 2488, -1471, 882, -424, 166, -27, 5, 6, -8, 3, -1, 0},
    {0, 0, -1, 3, -2, -5, 31, -74, 179, -402, 689, -926, 1272, -1446, 31033, -1446, 1272, -926, 689, -402, 179, -74, 31, -5, -2, 3, -1, 0, 0},
    {0, -1, 3, -8, 6, 5, -27, 166, -424, 882, -1471, 2488, -4532, 29883, 3229, -615, -67, 306, -227, 162, -75, 60, -19, 3, 0, -2, 0, 0, 0},
    {-1, 3, -8, 17, -16, 10, 107, -365, 848, -1571, 3021, -6016, 26516, 9036, -2680, 1024, -266, 9, 52, -84, 65, -34, 10, -1, 0, 1, 0, 0, 0},
    {2, -8, 16, -35, 43, 26, -235, 635, -1352, 2810, -5882, 21472, 15367, -4681, 2062, -839, 347, -68, -23, 70, -35, 17, -5, 0, 0, 0, 0, 0, 0},
    {-5, 17, -35, 70, -23, -68, 347, -839, 2062, -4681, 15367, 21472, -5882, 2810, -1352, 635, -235, 26, 43, -35, 16, -8, 2, 0, 0, 0, 0, 0, 0},
};

static const int32_t POS[4] = {0, 60, 115, 98};
static const int32_t NEG[4] = {0, 0, -52, -55};

static int32_t clamp16(int32_t v) { return v < -0x8000 ? -0x8000 : v > 0x7FFF ? 0x7FFF : v; }

static void push(ps1_cdaudio *a, int16_t l, int16_t r, bool xa)
{
    if (a->n == RL_PS1_CDAUDIO_FRAMES) {
        a->head = (a->head + 1u) % RL_PS1_CDAUDIO_FRAMES;
        a->n--;
        a->dropped++;
    }
    uint32_t i = (a->head + a->n) % RL_PS1_CDAUDIO_FRAMES;
    a->frame[i].l = l;
    a->frame[i].r = r;
    a->frame[i].xa = xa;
    a->n++;
}

void ps1_cdaudio_reset(ps1_cdaudio *a)
{
    memset(a->ring, 0, sizeof a->ring);
    a->p_ch[0] = a->p_ch[1] = 0;
    a->six_ch[0] = a->six_ch[1] = 6;
    memset(a->old, 0, sizeof a->old);
    memset(a->older, 0, sizeof a->older);
}

/* coverage: ps1/modes cd.cdda */
void ps1_cdaudio_cdda(ps1_cdaudio *a, const uint8_t *s)
{
    for (uint32_t i = 0; i < RL_PS1_SECTOR_SIZE; i += 4)
        push(a, (int16_t)(uint16_t)(s[i] | s[i + 1] << 8), (int16_t)(uint16_t)(s[i + 2] | s[i + 3] << 8), false);
}

/** @brief One 37800 Hz sample of channel c (0 left or mono, 1 right): into the ring; every sixth sample emits seven 44100 Hz values. */
static void zig(ps1_cdaudio *a, uint32_t c, int32_t v, int32_t *outs, uint32_t *nout)
{
    a->ring[c][a->p_ch[c] & 0x1Fu] = (int16_t)v;
    a->p_ch[c]++;
    if (--a->six_ch[c])
        return;
    a->six_ch[c] = 6;
    for (uint32_t t = 0; t < 7; t++) {
        int32_t sum = 0;
        for (uint32_t i = 1; i <= 29; i++)
            sum += (a->ring[c][(a->p_ch[c] - i) & 0x1Fu] * ZIGZAG[t][i - 1]) >> 15;
        outs[(*nout)++] = clamp16(sum);
    }
}

/** @brief psx-spx decode_28_nibbles for portion src, block blk, nibble half, into dst (28 samples). */
static void decode28(ps1_cdaudio *a, const uint8_t *src, uint32_t blk, uint32_t nib, uint32_t c, int32_t *dst)
{
    uint8_t h = src[4 + blk * 2 + nib];
    uint32_t sh = h & 0xFu;
    if (sh > 12)
        sh = 9;
    int32_t shift = 12 - (int32_t)sh;
    uint32_t f = (h >> 4) & 3u;
    for (uint32_t j = 0; j < 28; j++) {
        int32_t t = (int32_t)((src[16 + blk + j * 4] >> (nib * 4)) & 0xFu);
        if (t >= 8)
            t -= 16;
        int32_t s = t * (1 << shift) + ((a->old[c] * POS[f] + a->older[c] * NEG[f] + 32) >> 6);
        s = clamp16(s);
        a->older[c] = a->old[c];
        a->old[c] = s;
        dst[j] = s;
    }
}

/** @brief 8-bit decode of block blk of the sound group at src into dst (28 samples). */
static void decode28_8(ps1_cdaudio *a, const uint8_t *src, uint32_t blk, uint32_t c, int32_t *dst)
{
    uint8_t h = src[4 + blk];
    uint32_t range = h & 0xFu;
    if (range > 8)
        range = 8;
    uint32_t f = (h >> 4) & 3u;
    for (uint32_t j = 0; j < 28; j++) {
        int32_t t = (int8_t)src[16 + blk + j * 4];
        int32_t s = t * (1 << (8 - range)) + ((a->old[c] * POS[f] + a->older[c] * NEG[f] + 32) >> 6);
        s = clamp16(s);
        a->older[c] = a->old[c];
        a->old[c] = s;
        dst[j] = s;
    }
}

/* coverage: ps1/modes cd.xa */
void ps1_cdaudio_xa(ps1_cdaudio *a, const uint8_t *sector)
{
    uint8_t ci = sector[19];
    bool stereo = (ci & 3u) == 1;
    bool half = ((ci >> 2) & 3u) == 1;
    bool bits8 = ((ci >> 4) & 3u) == 1;
    static int32_t outs[2][4032 * 2 * 7 / 6 + 16];
    uint32_t nout[2] = {0, 0};
    const uint8_t *src = sector + 24;
    int32_t buf[28];
    for (uint32_t i = 0; i < 18; i++, src += 128) {
        if (bits8) {
            for (uint32_t blk = 0; blk < 4; blk++) {
                uint32_t c = stereo ? (blk & 1u) : 0;
                decode28_8(a, src, blk, c, buf);
                for (uint32_t j = 0; j < 28; j++) {
                    zig(a, c, buf[j], outs[c], &nout[c]);
                    if (half)
                        zig(a, c, buf[j], outs[c], &nout[c]);
                }
            }
            continue;
        }
        for (uint32_t blk = 0; blk < 4; blk++) {
            for (uint32_t nib = 0; nib < 2; nib++) {
                uint32_t c = stereo ? nib : 0;
                decode28(a, src, blk, nib, c, buf);
                for (uint32_t j = 0; j < 28; j++) {
                    zig(a, c, buf[j], outs[c], &nout[c]);
                    if (half)
                        zig(a, c, buf[j], outs[c], &nout[c]);
                }
            }
        }
    }
    if (stereo) {
        uint32_t n = nout[0] < nout[1] ? nout[0] : nout[1];
        for (uint32_t i = 0; i < n; i++)
            push(a, (int16_t)outs[0][i], (int16_t)outs[1][i], true);
    } else {
        for (uint32_t i = 0; i < nout[0]; i++)
            push(a, (int16_t)outs[0][i], (int16_t)outs[0][i], true);
    }
}

bool ps1_cdaudio_pop(rl_ps1 *m, int32_t *l, int32_t *r)
{
    ps1_cdaudio *a = &m->cd.audio;
    *l = *r = 0;
    if (!a->n)
        return false;
    ps1_cd_frame f = a->frame[a->head];
    a->head = (a->head + 1u) % RL_PS1_CDAUDIO_FRAMES;
    a->n--;
    const ps1_cdrom *c = &m->cd;
    if (c->muted || (f.xa && (c->adpctl & 1u)))
        return true;
    *l = clamp16((f.l * c->atv[0] + f.r * c->atv[3]) >> 7);
    *r = clamp16((f.r * c->atv[2] + f.l * c->atv[1]) >> 7);
    return true;
}
