#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video.h"

#define ROM_SIZE 4096u
#define HEADER 8u
#define SCENARIO (HEADER + 65536u + 65536u)

enum { F_TEXT = 1, F_MIXED = 2, F_PAGE2 = 4, F_HIRES = 8, F_STORE80 = 16, F_COL80 = 32, F_ALT = 64, F_DHIRES = 128 };

static uint8_t main_ram[65536];
static uint8_t aux_ram[65536];
static uint8_t window[65536];
static uint8_t dots[A2_VISIBLE_LINES][A2_DOTS];
static uint32_t rgba[A2_VISIBLE_LINES][A2_DOTS];

static uint8_t reverse7(uint8_t v)
{
    uint8_t r = 0;
    for (unsigned i = 0; i < 7; i++)
        if ((v >> i) & 1u)
            r |= (uint8_t)(1u << (6u - i));
    return r;
}

static int write_rom(const char *path)
{
    static uint8_t rom[4][ROM_SIZE];
    a2_video ii, e, enh;
    a2_video_init(&ii, A2_II);
    a2_video_init(&e, A2_IIE);
    a2_video_init(&enh, A2_IIE_ENH);
    for (unsigned c = 0; c < 256; c++)
        for (unsigned r = 0; r < 8; r++) {
            rom[0][c * 8 + r] = reverse7(ii.chars[0][c][r]);
            if (c < 0x40u)
                rom[1][c * 8 + r] = (uint8_t)(e.chars[0][c][r] ^ 0x7Fu);
            else if (c >= 0x80u)
                rom[1][c * 8 + r] = e.chars[0][c][r];
            for (unsigned k = 0; k < 2; k++) {
                const a2_video *v = k ? &enh : &e;
                uint8_t *dst = rom[2 + k];
                if (c < 0x60u)
                    dst[c * 8 + r] = (uint8_t)(v->attr[1][c] == A2_ATTR_INVERSE ? v->chars[1][c][r] ^ 0x7Fu : v->chars[1][c][r]);
                else if (c < 0x80u)
                    dst[(c | 0x80u) * 8 + r] = v->chars[1][c][r];
                else
                    dst[c * 8 + r] = v->chars[1][c][r];
            }
        }
    FILE *f = fopen(path, "wb");
    if (!f)
        return 1;
    fwrite(rom, 1, sizeof rom, f);
    fclose(f);
    return 0;
}

static void apply_flags(a2_state *s, unsigned f)
{
    s->text = (f & F_TEXT) != 0;
    s->mixed = (f & F_MIXED) != 0;
    s->page2 = (f & F_PAGE2) != 0;
    s->hires = (f & F_HIRES) != 0;
    s->store80 = (f & F_STORE80) != 0;
    s->col80 = (f & F_COL80) != 0;
    s->altcharset = (f & F_ALT) != 0;
    s->ioudis = true;
    s->dhires = (f & F_DHIRES) != 0;
}

static void whole(a2_video *v, const a2_machine *m, a2_color color)
{
    v->color = color;
    a2_video_frame(v, m, dots[0], rgba[0]);
}

static void midline(a2_machine *m, unsigned flags_a, unsigned flags_b, unsigned col, unsigned line, unsigned flash, a2_color color)
{
    a2_display d;
    a2_display_init(&d, m);
    d.video.color = color;
    d.frame = flash ? 16u : 0u;
    uint64_t base = d.frame * A2_FRAME_CYCLES;
    apply_flags(&m->s, flags_a);
    a2_display_run(&d, base + (uint64_t)line * A2_LINE_CYCLES + 25u + col);
    apply_flags(&m->s, flags_b);
    a2_display_run(&d, base + (uint64_t)A2_VISIBLE_LINES * A2_LINE_CYCLES);
    memcpy(dots, d.dots, sizeof dots);
    memcpy(rgba, d.rgba, sizeof rgba);
}

static int run(const char *in, const char *out)
{
    FILE *fi = fopen(in, "rb");
    FILE *fo = fopen(out, "wb");
    if (!fi || !fo)
        return 1;
    static uint8_t buf[SCENARIO];
    while (fread(buf, 1, SCENARIO, fi) == SCENARIO) {
        unsigned model = buf[0], fa = buf[1], fb = buf[2], col = buf[3], line = buf[4], flash = buf[5];
        a2_machine m;
        a2_config cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.model = (a2_model)model;
        cfg.aux = model >= A2_IIE;
        if (a2_init(&m, &cfg, window) != 0)
            return 1;
        memcpy(main_ram, buf + HEADER, sizeof main_ram);
        memcpy(aux_ram, buf + HEADER + 65536u, sizeof aux_ram);
        a2_load_ram(&m, false, 0, main_ram, sizeof main_ram);
        if (cfg.aux)
            a2_load_ram(&m, true, 0, aux_ram, sizeof aux_ram);
        for (unsigned pass = 0; pass < 2; pass++) {
            a2_color color = pass ? A2_COLOR_NTSC : A2_COLOR_IDEAL;
            if (col) {
                midline(&m, fa, fb, col, line, flash, color);
            } else {
                a2_video v;
                a2_video_init(&v, (a2_model)model);
                v.flash = flash != 0;
                apply_flags(&m.s, fa);
                whole(&v, &m, color);
            }
            if (pass == 0)
                fwrite(dots, 1, sizeof dots, fo);
            fwrite(rgba, 1, sizeof rgba, fo);
        }
    }
    fclose(fi);
    fclose(fo);
    return 0;
}

static int edge(const char *in, const char *out)
{
    FILE *fi = fopen(in, "rb");
    FILE *fo = fopen(out, "wb");
    if (!fi || !fo)
        return 1;
    static uint8_t buf[SCENARIO];
    while (fread(buf, 1, SCENARIO, fi) == SCENARIO) {
        a2_machine m;
        a2_config cfg;
        uint8_t res[A2_VISIBLE_LINES];
        memset(&cfg, 0, sizeof cfg);
        cfg.model = (a2_model)buf[0];
        cfg.aux = buf[0] >= A2_IIE;
        if (a2_init(&m, &cfg, window) != 0)
            return 1;
        memcpy(main_ram, buf + HEADER, sizeof main_ram);
        a2_load_ram(&m, false, 0, main_ram, sizeof main_ram);
        apply_flags(&m.s, buf[1]);
        for (unsigned l = 0; l < A2_VISIBLE_LINES; l++)
            res[l] = a2_video_edge_dot(&m, l) ? 1 : 0;
        fwrite(res, 1, sizeof res, fo);
    }
    fclose(fi);
    fclose(fo);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "edge") == 0)
        return edge(argv[2], argv[3]);
    if (argc == 3 && strcmp(argv[1], "rom") == 0)
        return write_rom(argv[2]);
    if (argc == 4 && strcmp(argv[1], "run") == 0)
        return run(argv[2], argv[3]);
    return 2;
}
