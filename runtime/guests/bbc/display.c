/**
 * @file display.c
 * @brief The 6845 scanline to pixels path; see display.h.
 */
#include "display.h"

#include <string.h>

uint32_t bbc_display_rgb(uint8_t colour)
{
    return 0xFF000000u | ((colour & 1u) ? 0x00FF0000u : 0u) | ((colour & 2u) ? 0x0000FF00u : 0u) |
           ((colour & 4u) ? 0x000000FFu : 0u);
}

void bbc_display_reset(bbc_display *d)
{
    bbc_display_frame_fn fn = d->on_frame;
    void *ctx = d->ctx;
    memset(d, 0, sizeof *d);
    d->on_frame = fn;
    d->ctx = ctx;
    for (size_t i = 0; i < BBC_DISPLAY_WIDTH * BBC_DISPLAY_HEIGHT; i++)
        d->pixels[i] = 0xFF000000u;
}

static void clear(bbc_display *d)
{
    for (size_t i = 0; i < BBC_DISPLAY_WIDTH * BBC_DISPLAY_HEIGHT; i++)
        d->pixels[i] = 0xFF000000u;
    d->rows = 0;
    d->width = 0;
}

void bbc_display_line(bbc_display *d, vidula *ula, const uint8_t *ram, const rl_mc6845_line *line, uint8_t mode,
                      unsigned field, bool c0, bool c1, bool ram_16k)
{
    bool weave = (mode & 3u) == 3u;
    if (line->frame_start) {
        if (!weave || field == 0 || !d->weave)
            clear(d);
        d->line = 0;
    }
    d->weave = weave;
    d->last_field = field & 1u;
    if (!line->display)
        return;
    uint8_t out[VIDULA_MAX_PIXELS + 16];
    unsigned n;
    bool interlaced = (mode & 1u) != 0;
    if (vidula_teletext(ula))
        n = vidula_draw_teletext(ula, ram, line->ma, line->ra, line->chars, line->cursor_x, true, c0, c1, ram_16k,
                                 interlaced, out);
    else
        n = vidula_draw_line(ula, ram, line->ma, line->ra, line->chars, line->cursor_x, true, c0, c1, ram_16k, out);
    if (n > BBC_DISPLAY_WIDTH)
        n = BBC_DISPLAY_WIDTH;
    unsigned row = weave ? d->line * 2u + (field & 1u) : d->line;
    d->line++;
    if (row >= BBC_DISPLAY_HEIGHT)
        return;
    uint32_t *p = d->pixels + (size_t)row * BBC_DISPLAY_WIDTH;
    for (unsigned i = 0; i < n; i++)
        p[i] = bbc_display_rgb(out[i]);
    if (row + 1 > d->rows)
        d->rows = row + 1;
    if (n > d->width)
        d->width = n;
}

void bbc_display_vsync(bbc_display *d)
{
    if (d->weave && d->last_field == 0)
        return;
    d->frames++;
    if (d->on_frame && d->width && d->rows)
        d->on_frame(d->ctx, d->pixels, d->width, d->rows, BBC_DISPLAY_WIDTH);
}
