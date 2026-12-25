/**
 * @file video.c
 * @brief The Channel F VRAM, its port write strobe and the per-row palette.
 * Relift's own code from the public hardware notes.
 */
#include "video.h"

#include <string.h>

static const uint32_t g_backgrounds[4] = {CHANNELF_BLACK, CHANNELF_GREY, CHANNELF_LIGHT_BLUE, CHANNELF_LIGHT_GREEN};
static const uint32_t g_inks[4] = {0, CHANNELF_BLUE, CHANNELF_RED, CHANNELF_GREEN};

void channelf_video_reset(channelf_video *v) { memset(v, 0, sizeof *v); }

void channelf_video_strobe(channelf_video *v, uint8_t p1, uint8_t p4, uint8_t p5)
{
    uint8_t x = (uint8_t)(~p4 & 0x7Fu);
    uint8_t y = (uint8_t)(~p5 & 0x3Fu);
    v->vram[y][x] = (uint8_t)((uint8_t)~p1 >> 6 & 3u);
}

uint8_t channelf_video_palette(const channelf_video *v, uint8_t y)
{
    y &= 0x3Fu;
    return (uint8_t)((v->vram[y][125] & 2u) | (v->vram[y][126] >> 1 & 1u));
}

uint32_t channelf_video_rgb(const channelf_video *v, uint8_t x, uint8_t y)
{
    y &= 0x3Fu;
    uint8_t c = v->vram[y][x & 0x7Fu] & 3u;
    uint8_t p = channelf_video_palette(v, y);
    if (p == 0)
        return c ? CHANNELF_WHITE : CHANNELF_BLACK;
    return c ? g_inks[c] : g_backgrounds[p];
}

void channelf_video_render(const channelf_video *v, uint32_t *out, uint32_t stride)
{
    for (uint32_t y = 0; y < CHANNELF_SCREEN_H; y++)
        for (uint32_t x = 0; x < CHANNELF_SCREEN_W; x++)
            out[y * stride + x] =
                channelf_video_rgb(v, (uint8_t)(x + CHANNELF_SCREEN_X), (uint8_t)(y + CHANNELF_SCREEN_Y));
}
