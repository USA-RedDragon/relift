/**
 * @file tsc_dsi.c
 * @brief The touch screen and sound controller (a TSC2117-style chip) in its DSi mode, as the ARM7's SPI bus reaches
 * it: the first byte of a transfer is the register index and the direction, index 0 selects the page, and reads and
 * writes step the index. Page 3 gives the touch status and the converted pen position, pressure, auxiliary and
 * temperature readings, page 0FCh the buffer of five X and five Y samples with the pen state, page 0FFh switches
 * the chip to the NDS compatibility mode (spi.c). The codec control pages also gate the microphone signal; most
 * other codec registers currently store the values written to them.
 *
 * Fresh C from GBATEK ("DSi Touchscreen/Sound Controller", "DSi TSC, Register Summary", "DSi TSC[3:xxh]").
 */
#include "nds_int.h"

#include <math.h>
#include <string.h>

enum { PAGE_TOUCH = 3, PAGE_BUFFER = 0xFC, PAGE_MODE = 0xFF, IDX_MODE = 5 };

typedef struct codec_reg {
    uint8_t mask, reset;
} codec_reg;

static const codec_reg codec[2][128] = {
    {
        [0x04] = {0x0F, 0}, [0x05] = {0xFF, 0x11}, [0x06] = {0x3F, 4}, [0x07] = {0x3F, 0}, [0x08] = {0xFF, 0},
        [0x0B] = {0xFF, 1}, [0x0C] = {0xFF, 1}, [0x0D] = {0x03, 0}, [0x0E] = {0xFF, 0x80}, [0x0F] = {0xFF, 0x80},
        [0x10] = {0x0F, 8}, [0x12] = {0xFF, 1}, [0x13] = {0xFF, 1}, [0x14] = {0xFF, 0x80}, [0x15] = {0xFF, 0x80},
        [0x16] = {0x0F, 4}, [0x19] = {0x07, 0}, [0x1A] = {0xFF, 1}, [0x1B] = {0xFD, 0}, [0x1C] = {0xFF, 0},
        [0x1D] = {0x3F, 0}, [0x1E] = {0xFF, 1}, [0x1F] = {0xFF, 0}, [0x20] = {0xEF, 0}, [0x21] = {0xFF, 0},
        [0x22] = {0x20, 0}, [0x30] = {0xFF, 0}, [0x31] = {0xFF, 0}, [0x32] = {0xE0, 0},
        [0x33] = {0x3D, 0}, [0x34] = {0x3D, 0}, [0x35] = {0x1F, 0x12}, [0x36] = {0x06, 2}, [0x37] = {0x1F, 2},
        [0x38] = {0x06, 2}, [0x39] = {0x66, 0}, [0x3A] = {0x60, 0}, [0x3C] = {0x1F, 1}, [0x3D] = {0x1F, 4},
        [0x3E] = {0x77, 0}, [0x3F] = {0xFF, 0x14}, [0x40] = {0x0F, 0x0C}, [0x41] = {0xFF, 0}, [0x42] = {0xFF, 0},
        [0x43] = {0x9F, 0}, [0x44] = {0x7F, 0x0F}, [0x45] = {0x7F, 0x38}, [0x46] = {0xFF, 0},
        [0x47] = {0xFF, 0}, [0x48] = {0xFF, 0}, [0x49] = {0xFF, 0}, [0x4A] = {0xFF, 0}, [0x4B] = {0xFF, 0xEE},
        [0x4C] = {0xFF, 0x10}, [0x4D] = {0xFF, 0xD8}, [0x4E] = {0xFF, 0x7E}, [0x4F] = {0xFF, 0xE3},
        [0x51] = {0xBB, 0}, [0x52] = {0xF0, 0x80}, [0x53] = {0x7F, 0}, [0x56] = {0xF0, 0}, [0x57] = {0xFE, 0},
        [0x58] = {0x7F, 0x7F}, [0x59] = {0xFF, 0}, [0x5A] = {0xFF, 0}, [0x5B] = {0x1F, 0}, [0x5C] = {0x0F, 0},
        [0x66] = {0xBF, 0}, [0x67] = {0x7F, 0}, [0x74] = {0xF7, 0},
    },
    {
        [0x1E] = {0x03, 0}, [0x1F] = {0xDA, 4}, [0x20] = {0xC0, 6}, [0x21] = {0xFF, 0x3E}, [0x22] = {0x70, 0},
        [0x23] = {0xFF, 0}, [0x24] = {0xFF, 0x7F}, [0x25] = {0xFF, 0x7F}, [0x26] = {0xFF, 0x7F}, [0x27] = {0xFF, 0x7F},
        [0x28] = {0x7E, 2}, [0x29] = {0x7E, 2}, [0x2A] = {0x1C, 0}, [0x2B] = {0x1C, 0}, [0x2C] = {0xFE, 0},
        [0x2E] = {0x8B, 0}, [0x2F] = {0xFF, 0x80}, [0x30] = {0xFC, 0}, [0x31] = {0xF0, 0}, [0x32] = {0xE0, 0},
    },
};

/** @brief The register values GBATEK gives for page 0 and page 3 after a reset. */
void nds_tsc_reset(rl_nds *m)
{
    nds_tsc *t = &m->dd.tsc;
    bool dsi = t->dsi;
    memset(t, 0, sizeof *t);
    t->dsi = dsi;
    t->adc_gain = 1.0;
    for (unsigned page = 0; page < 2; ++page)
        for (unsigned i = 0; i < 128; ++i)
            t->regs[page][i] = codec[page][i].reset;
    static const uint8_t page3[][2] = {{0x06, 0x20}, {0x0D, 0x03}, {0x0E, 0x0F}, {0x0F, 0x40}, {0x10, 0x81}, {0x11, 0x81}};
    for (unsigned i = 0; i < sizeof page3 / sizeof page3[0]; i++)
        t->regs[PAGE_TOUCH][page3[i][0]] = page3[i][1];
}

static bool touch_hold(uint8_t control) { return (control & 0x60) == 0x60; }

void nds_tsc_pen_edge(rl_nds *m)
{
    nds_tsc *t = &m->dd.tsc;
    if (m->dsi.on && t->dsi && !touch_hold(t->regs[PAGE_TOUCH][0x12]))
        t->changed = true;
}

/**
 * @brief The 12-bit conversion of a touch channel as the NDS mode's controller gives it (spi.c): the pen position
 * scaled to 12 bits, pressure 400h and 800h while the pen is down, the readings of the other inputs fixed.
 */
static uint16_t value(const rl_nds *m, unsigned what)
{
    const rl_nds_input *in = &m->pad.in;
    const nds_tsc *t = &m->dd.tsc;
    bool hold = touch_hold(t->regs[PAGE_TOUCH][0x12]);
    bool pen = hold ? t->held_pen : in->touch;
    switch (what) {
    case 0:
        return pen ? (uint16_t)((unsigned)(hold ? t->held_x : in->touch_x) << 4) : 0;
    case 1:
        return pen ? (uint16_t)((unsigned)(hold ? t->held_y : in->touch_y) << 4) : 0;
    case 2:
        return pen ? 0x400 : 0;
    case 3:
        return pen ? 0x800 : 0xFFF;
    case 4:
        return 0x2EE;
    case 5:
        return 0x800;
    default:
        return 0x380;
    }
}

bool nds_tsc_mic_enabled(const rl_nds *m)
{
    const nds_tsc *t = &m->dd.tsc;
    return (t->regs[1][0x2E] & 3u) && (t->regs[0][0x51] & 0x88u) == 0x80u && !(t->regs[0][0x52] & 0x80u);
}

static void adc_set_gain(nds_tsc *t)
{
    unsigned code = t->regs[0][0x53] & 0x7Fu;
    int coarse = (int)(code ^ 0x40u) - 0x40;
    if (coarse > 40)
        coarse = 40;
    else if (coarse < -24)
        coarse = -24;
    unsigned fine = (t->regs[0][0x52] >> 4) & 7u;
    if (fine > 4)
        fine = 4;
    t->adc_gain = pow(10.0, (5 * coarse - (int)fine) / 200.0);
}

static int16_t sample_clip(double value)
{
    if (value >= 32767.0)
        return INT16_MAX;
    if (value <= -32768.0)
        return INT16_MIN;
    return (int16_t)(value + (value < 0 ? -0.5 : 0.5));
}

int16_t nds_tsc_adc_gain(const rl_nds *m, int16_t sample) { return sample_clip(sample * m->dd.tsc.adc_gain); }

void nds_tsc_beep_mix(const rl_nds *m, uint64_t now, int16_t *left, int16_t *right)
{
    const nds_tsc *t = &m->dd.tsc;
    if (now < t->beep_at || now >= t->beep_until)
        return;
    uint64_t sample = (now - t->beep_at) / t->beep_period;
    double level = sin((double)sample * t->beep_phase) * 32768.0;
    uint8_t dac = t->regs[0][0x3F];
    if (dac & 0x80)
        *left = sample_clip(*left + level * t->beep_gain[0]);
    if (dac & 0x40)
        *right = sample_clip(*right + level * t->beep_gain[1]);
}

static uint8_t touch_read(rl_nds *m, uint8_t i)
{
    nds_tsc *t = &m->dd.tsc;
    bool pen = m->pad.in.touch;
    uint8_t *r = t->regs[PAGE_TOUCH];
    unsigned half = (i & 1) ? 0 : 8;
    if (i == 0x09)
        return pen ? 0x80 : 0x40;
    if (i == 0x0E)
        return (uint8_t)((r[i] & ~3u) | (pen ? 0u : 3u));
    if (i >= 0x2A && i <= 0x2D)
        return (uint8_t)(value(m, (i - 0x2Au) >> 1) >> half);
    if (i >= 0x2E && i <= 0x31)
        return (uint8_t)(value(m, 2 + ((i - 0x2Eu) >> 1)) >> half);
    if (i >= 0x36 && i <= 0x39)
        return (uint8_t)(value(m, 5) >> half);
    if (i == 0x3A || i == 0x3B)
        return (uint8_t)(value(m, 6) >> half);
    if (i == 0x42 || i == 0x43)
        return (uint8_t)(value(m, 4) >> half);
    return r[i];
}

/**
 * @brief The buffer page: indices 1 to 10 are five X samples (high byte, low byte) and 11 to 20 five Y samples. A sample
 * has the 12-bit coordinate, the state in bits 12 to 14 (0 pressed, 7 released) and, in the first high byte only, bit 15
 * for a change of the pen since the last read.
 */
static uint8_t buffer_read(rl_nds *m, uint8_t i, bool continued)
{
    nds_tsc *t = &m->dd.tsc;
    if (i < 1 || i > 20)
        return 0;
    if (!(i & 1) && continued)
        return t->buffer_lo;
    bool pen = touch_hold(t->regs[PAGE_TOUCH][0x12]) ? t->held_pen : m->pad.in.touch;
    if (i == 1) {
        t->changed = t->changed || pen != t->pen_seen;
        t->pen_seen = pen;
    }
    uint16_t s = (uint16_t)((pen ? 0u : 0x7000u) | value(m, (i - 1) / 10) * (pen ? 1u : 0u));
    if (i == 1 && t->changed) {
        s |= 0x8000;
        t->changed = false;
    }
    if (!(i & 1))
        return (uint8_t)s;
    t->buffer_lo = (uint8_t)s;
    return (uint8_t)(s >> 8);
}

static uint8_t reg_read(rl_nds *m, uint8_t page, uint8_t i, bool continued)
{
    nds_tsc *t = &m->dd.tsc;
    if (i == 0)
        return page;
    if (page == PAGE_TOUCH)
        return touch_read(m, i);
    if (page == PAGE_BUFFER)
        return buffer_read(m, i, continued);
    return t->regs[page][i];
}

static bool read_only(uint8_t page, uint8_t i)
{
    if (page == PAGE_TOUCH)
        return i == 0x09 || i == 0x0A || i == 0x15 || (i >= 0x2A && i <= 0x45);
    return page == PAGE_BUFFER;
}

static void beep_start(rl_nds *m, uint64_t now)
{
    nds_tsc *t = &m->dd.tsc;
    uint8_t *r = t->regs[0];
    uint32_t count = (uint32_t)r[0x49] << 16 | (uint32_t)r[0x4A] << 8 | r[0x4B];
    uint16_t sndex = m->dd.mic.sndex;
    if (!(r[0x47] & 0x80) || (r[0x3C] & 0x1F) != 25 || !(r[0x3F] & 0xC0) || !(sndex & 0x8000) || !count) {
        t->beep_until = 0;
        r[0x47] &= 0x7F;
        return;
    }
    t->beep_at = now;
    t->beep_period = sndex & 0x2000 ? 1408 : RL_NDS_AUDIO_TICKS;
    t->beep_until = now + (uint64_t)count * t->beep_period;
    unsigned sine = (unsigned)r[0x4C] << 8 | r[0x4D];
    unsigned cosine = (unsigned)r[0x4E] << 8 | r[0x4F];
    t->beep_phase = atan2((int)(sine ^ 0x8000) - 0x8000, (int)(cosine ^ 0x8000) - 0x8000);
    int left = r[0x47] & 0x3F, right = r[0x48] & 0x3F;
    if ((r[0x48] >> 6) == 1) left = right;
    if ((r[0x48] >> 6) == 2) right = left;
    t->beep_gain[0] = pow(10.0, (2 - left) / 20.0);
    t->beep_gain[1] = pow(10.0, (2 - right) / 20.0);
}

static void reg_write(rl_nds *m, uint8_t i, uint8_t in, uint64_t now)
{
    nds_tsc *t = &m->dd.tsc;
    if (i == 0) {
        t->page = in;
        return;
    }
    if (t->page == 0 && i == 1 && (in & 1)) {
        nds_tsc_reset(m);
        return;
    }
    if (t->page == PAGE_MODE && i == IDX_MODE && in == 0)
        t->dsi = false;
    if (!read_only(t->page, i)) {
        uint8_t mask = t->page < 2 ? codec[t->page][i].mask : UINT8_MAX;
        uint8_t *reg = &t->regs[t->page][i];
        if (t->page == PAGE_TOUCH && i == 0x12 && touch_hold(in) && !touch_hold(*reg)) {
            t->held_pen = m->pad.in.touch;
            t->held_x = m->pad.in.touch_x;
            t->held_y = m->pad.in.touch_y;
        }
        *reg = (uint8_t)((*reg & ~mask) | (in & mask));
        if (t->page == 0 && (i == 0x52 || i == 0x53))
            adc_set_gain(t);
        if (t->page == 0 && i == 0x47)
            beep_start(m, now);
    }
}

/**
 * coverage: nds/dsi tsc.mode.select tsc.mode.dsi tsc.spi.access tsc.spi.clock tsc.page0.pll tsc.page0.codec
 * coverage: nds/dsi tsc.page0.status tsc.page0.pins tsc.page0.dacadc tsc.page0.agc tsc.page1 tsc.page3.touch
 * coverage: nds/dsi tsc.pagefc.buffer tsc.page4.adccoef tsc.page8.daccoef tsc.page20.instr tsc.touch.xy
 * coverage: nds/dsi tsc.touch.pen tsc.touch.pressure tsc.touch.temp tsc.touch.aux tsc.init tsc.mode.nds tsc.dac tsc.adc.mic
 */
uint8_t nds_tsc_byte(rl_nds *m, unsigned pos, uint8_t in, uint64_t now)
{
    nds_tsc *t = &m->dd.tsc;
    if (t->beep_until || (pos && !t->read && t->page == 0 && t->index == 0x47))
        nds_snd_run(m, now);
    if (t->beep_until && now >= t->beep_until) {
        t->regs[0][0x47] &= 0x7F;
        t->beep_until = 0;
    }
    if (pos == 0) {
        t->read = in & 1;
        t->index = in >> 1;
        return 0;
    }
    uint8_t i = t->index & 0x7F, out = 0;
    t->index = (uint8_t)((i + 1) & 0x7F);
    if (t->read)
        out = reg_read(m, t->page, i, pos > 1);
    else
        reg_write(m, i, in, now);
    return out;
}

void rl_nds_dsi_set_tsc_mode(rl_nds *m, bool dsi) { m->dd.tsc.dsi = dsi && m->dsi.on; }
