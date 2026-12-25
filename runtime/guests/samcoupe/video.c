/**
 * @file video.c
 * @brief SAM Coupe screen modes 1-4, CLUT colours and border.
 */
#include <string.h>

#include "sam.h"
#include "video.h"

void rl_sam_colour(uint8_t colour, uint8_t rgb[3])
{
    unsigned bright = (colour >> 3) & 1u;
    unsigned g = ((colour >> 6) & 1u) * 4u + ((colour >> 2) & 1u) * 2u + bright;
    unsigned r = ((colour >> 5) & 1u) * 4u + ((colour >> 1) & 1u) * 2u + bright;
    unsigned b = ((colour >> 4) & 1u) * 4u + (colour & 1u) * 2u + bright;
    rgb[0] = (uint8_t)((r * 255u + 3u) / 7u);
    rgb[1] = (uint8_t)((g * 255u + 3u) / 7u);
    rgb[2] = (uint8_t)((b * 255u + 3u) / 7u);
}

uint8_t rl_sam_screen_byte(const rl_sam *m, unsigned page, uint32_t offset)
{
    unsigned p = (page + offset / RL_SAM_PAGE) & (unsigned)(m->ram_pages - 1u);
    return m->ram[(size_t)p * RL_SAM_PAGE + offset % RL_SAM_PAGE];
}

uint8_t rl_sam_border_index(const rl_sam *m)
{
    return (uint8_t)((m->border & 7u) | ((m->border >> 2) & 8u));
}

static bool flash_on(const rl_sam *m)
{
    return ((m->cycle / RL_SAM_FRAME_T) / RL_SAM_FLASH_FRAMES) & 1u;
}

uint8_t rl_sam_cell_bcd1(const rl_sam *m, unsigned y, unsigned cx)
{
    unsigned mode = (m->vmpr >> 5) & 3u;
    if (mode >= 2) {
        uint8_t b0 = rl_sam_screen_byte(m, m->vmpr & 0x1Eu, y * 128u + cx * 4u);
        if (mode == 2)
            return (uint8_t)(((b0 >> 1) | (b0 >> 3)) & 1u);
        return b0 & 1u;
    }
    unsigned page = m->vmpr & 0x1Fu;
    uint32_t pix, attr;
    if (mode == 0) {
        pix = ((y & 0xC0u) << 5) | ((y & 7u) << 8) | ((y & 0x38u) << 2) | cx;
        attr = 0x1800u + (y >> 3) * 32u + cx;
    } else {
        pix = y * 32u + cx;
        attr = 0x2000u + y * 32u + cx;
    }
    uint8_t p = rl_sam_screen_byte(m, page, pix), a = rl_sam_screen_byte(m, page, attr);
    bool ink = ((p & 0x40u) != 0) != ((a & 0x80u) && flash_on(m));
    return (uint8_t)((a >> (ink ? 0u : 3u)) & 1u);
}

void rl_sam_screen_line(const rl_sam *m, unsigned y, uint8_t idx[512])
{
    unsigned mode = (m->vmpr >> 5) & 3u;
    if (mode >= 2) {
        unsigned page = m->vmpr & 0x1Eu;
        if (m->border & RL_SAM_BORDER_SOFF) {
            memset(idx, 0xFF, 512);
            return;
        }
        for (unsigned xb = 0; xb < 128; xb++) {
            uint8_t v = rl_sam_screen_byte(m, page, y * 128u + xb);
            if (mode == 3) {
                idx[xb * 4] = idx[xb * 4 + 1] = (uint8_t)(v >> 4);
                idx[xb * 4 + 2] = idx[xb * 4 + 3] = (uint8_t)(v & 15u);
            } else {
                uint8_t hi = (uint8_t)(((m->hmpr >> 5) & 3u) << 2);
                for (unsigned p = 0; p < 4; p++) {
                    unsigned px = (v >> (6u - 2u * p)) & 3u;
                    idx[xb * 4 + p] = (uint8_t)(((px & 1u) << 1) | (px >> 1) | hi);
                }
            }
        }
        return;
    }
    unsigned page = m->vmpr & 0x1Fu;
    bool flash = flash_on(m);
    for (unsigned cx = 0; cx < 32; cx++) {
        uint32_t pix, attr;
        if (mode == 0) {
            pix = ((y & 0xC0u) << 5) | ((y & 7u) << 8) | ((y & 0x38u) << 2) | cx;
            attr = 0x1800u + (y >> 3) * 32u + cx;
        } else {
            pix = y * 32u + cx;
            attr = 0x2000u + y * 32u + cx;
        }
        uint8_t p = rl_sam_screen_byte(m, page, pix);
        uint8_t a = rl_sam_screen_byte(m, page, attr);
        uint8_t bright = (uint8_t)((a >> 3) & 8u);
        uint8_t ink = (uint8_t)((a & 7u) | bright), paper = (uint8_t)(((a >> 3) & 7u) | bright);
        if ((a & 0x80u) && flash) {
            uint8_t t = ink;
            ink = paper;
            paper = t;
        }
        for (unsigned b = 0; b < 8; b++) {
            uint8_t c = (p & (0x80u >> b)) ? ink : paper;
            idx[cx * 16 + b * 2] = idx[cx * 16 + b * 2 + 1] = c;
        }
    }
}

bool rl_sam_render(const rl_sam *m, uint8_t *rgb, size_t stride, size_t len)
{
    if (stride < RL_SAM_FRAME_W * 3u || len < stride * (RL_SAM_FRAME_H - 1u) + RL_SAM_FRAME_W * 3u)
        return false;
    uint8_t pal[17][3];
    for (unsigned i = 0; i < 16; i++)
        rl_sam_colour(m->clut[i], pal[i]);
    memset(pal[16], 0, 3);
    bool off = (((m->vmpr >> 5) & 3u) >= 2u) && (m->border & RL_SAM_BORDER_SOFF);
    const uint8_t *border = off ? pal[16] : pal[rl_sam_border_index(m)];
    uint8_t idx[512];
    for (unsigned y = 0; y < RL_SAM_FRAME_H; y++) {
        uint8_t *row = rgb + (size_t)y * stride;
        bool screen = y >= RL_SAM_BORDER_Y && y < RL_SAM_BORDER_Y + RL_SAM_SCREEN_LINES;
        if (screen)
            rl_sam_screen_line(m, y - RL_SAM_BORDER_Y, idx);
        for (unsigned x = 0; x < RL_SAM_FRAME_W; x++) {
            const uint8_t *c = border;
            if (screen && x >= RL_SAM_BORDER_X && x < RL_SAM_BORDER_X + 512u) {
                uint8_t i = idx[x - RL_SAM_BORDER_X];
                c = pal[i > 15u ? 16u : i];
            }
            memcpy(row + x * 3u, c, 3);
        }
    }
    return true;
}
