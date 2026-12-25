/**
 * @file video.c
 * @brief TRS-80 text and block graphics drawn from video RAM to RGB888.
 */
#include "video.h"

#include <string.h>

#include "trs80.h"

static bool lowered(uint8_t c)
{
    return c == 0x2C || c == 0x3B || c == 0x67 || c == 0x6A || c == 0x70 || c == 0x71 || c == 0x79;
}

static uint8_t chargen_row(const rl_trs80 *m, unsigned index, unsigned row)
{
    size_t at = ((size_t)index << 3) | row;
    return at < m->chargen_len ? m->chargen[at] : 0;
}

static uint8_t font_row(uint8_t c, int row)
{
    if (c < 0x20)
        c = (uint8_t)(c + 0x40);
    if (c < 0x20 || c > 0x7F || row < 0 || row >= RL_TRS80_FONT_ROWS)
        return 0;
    return rl_trs80_font[c - 0x20][row];
}

static unsigned blocks(uint8_t c, unsigned ra, unsigned half)
{
    unsigned bit = (ra & 0x0Cu) >> 1;
    unsigned l = (c >> bit) & 1u, r = (c >> (bit + 1)) & 1u;
    return (l ? ((1u << half) - 1u) << half : 0u) | (r ? (1u << half) - 1u : 0u);
}

static unsigned model1_row(const rl_trs80 *m, uint8_t c, unsigned ra)
{
    if (c & 0x80)
        return blocks(c, ra, 3);
    if (c < 0x20)
        c = (uint8_t)(c + 0x40);
    if (!m->chargen)
        return (unsigned)font_row(c, (int)ra - 1) << 1;
    if (lowered(c))
        return ra >= 2 && ra < 10 ? chargen_row(m, c, ra - 2) & 0x3Fu : 0u;
    return ra < 8 ? chargen_row(m, c, ra) & 0x3Fu : 0u;
}

static unsigned model3_row(const rl_trs80 *m, uint8_t c, unsigned ra, unsigned lines)
{
    bool inverse = (m->mode & RL_TRS80_MODE_INVERSE) != 0;
    int frow = lines == 12 ? (int)ra - 1 : (int)ra;
    if ((c & 0xC0) == 0xC0 && !inverse) {
        unsigned index = c & ((m->mode & RL_TRS80_MODE_ALT) ? 0xBFu : 0xFFu);
        if (m->chargen)
            return ra < 8 ? chargen_row(m, index, ra) : 0u;
        return (unsigned)font_row((uint8_t)(index & 0x7Fu), frow) << 2;
    }
    if ((c & 0x80) && !inverse)
        return blocks(c, ra, 4);
    unsigned g;
    if (m->chargen)
        g = ra < 8 ? chargen_row(m, c & 0x7Fu, ra) : 0u;
    else
        g = (unsigned)font_row(c & 0x7F, frow) << 2;
    if (inverse && (c & 0x80))
        g ^= 0xFFu;
    return g & 0xFFu;
}

void rl_trs80_screen_size(const rl_trs80 *m, unsigned *width, unsigned *height)
{
    if (m->model == RL_TRS80_MODEL1) {
        *width = 384;
        *height = 192;
    } else if (m->mode & RL_TRS80_MODE_80) {
        *width = 640;
        *height = 240;
    } else {
        *width = 512;
        *height = 192;
    }
}

static void put(uint8_t *p, bool on)
{
    uint8_t v = on ? 0xFF : 0x00;
    p[0] = v;
    p[1] = v;
    p[2] = v;
}

bool rl_trs80_render(const rl_trs80 *m, uint8_t *rgb, size_t stride, size_t len)
{
    unsigned w, h;
    rl_trs80_screen_size(m, &w, &h);
    if (stride < (size_t)w * 3 || len < stride * (h - 1) + (size_t)w * 3)
        return false;
    bool m1 = m->model == RL_TRS80_MODEL1;
    bool eighty = !m1 && (m->mode & RL_TRS80_MODE_80);
    bool wide = m1 ? m->m1_wide : (m->mode & RL_TRS80_MODE_WIDE) != 0;
    unsigned cols = eighty ? 80 : 64, rows = eighty ? 24 : 16, lines = eighty ? 10 : 12;
    unsigned cw = m1 ? 6 : 8, step = wide ? 2 : 1;
    uint16_t start = m->model == RL_TRS80_MODEL4 ? m->start_address : 0;
    uint16_t vmask = m->model == RL_TRS80_MODEL4 ? 0x7FF : 0x3FF;
    for (unsigned y = 0; y < rows; y++) {
        for (unsigned ra = 0; ra < lines; ra++) {
            uint8_t *p = rgb + (size_t)(y * lines + ra) * stride;
            for (unsigned x = 0; x < cols; x += step) {
                uint8_t c = m->vram[(start + y * cols + x) & vmask];
                unsigned g = m1 ? model1_row(m, c, ra) : model3_row(m, c, ra, lines);
                for (unsigned b = 0; b < cw; b++) {
                    bool on = (g >> (cw - 1 - b)) & 1u;
                    for (unsigned r = 0; r < step; r++) {
                        put(p, on);
                        p += 3;
                    }
                }
            }
        }
    }
    return true;
}
