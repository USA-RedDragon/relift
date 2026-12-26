/**
 * @file display.c
 * @brief sceDisplay (display.h). The refresh is 60000/1001 Hz: a frame is
 * 1001000/60 microseconds of virtual time and 286 lines of 3500/60
 * microseconds each, the first 818 microseconds of a frame are the vertical
 * blank, and a thread waiting for the blank's start runs again 81
 * microseconds after it, as the pspautotests display tests measured on a
 * PSP. The vertical blanks are run when the program next calls the display
 * or the controller: each one takes the framebuffer a latched
 * sceDisplaySetFrameBuf asked for, advances the input script's frame and
 * takes a controller sample, and the last one hands the picture to the
 * window and the sink.
 */
#include "display.h"

#include <relift/finish.h>
#include <relift/frame.h>
#include <relift/ports.h>
#include <relift/window.h>

#include <stdlib.h>

enum {
    SCE_INVALID_POINTER = 0x80000103u,
    SCE_INVALID_SIZE = 0x80000104u,
    SCE_INVALID_MODE = 0x80000107u,
    SCE_INVALID_FORMAT = 0x80000108u,
};

/** @brief A frame in sixtieths of a microsecond. */
#define FRAME60 1001000ull
/** @brief A line in sixtieths of a microsecond. */
#define LINE60 3500ull
/** @brief The vertical blank's length in sixtieths of a microsecond. */
#define VBLANK60 (818ull * 60ull)
/** @brief How long after the blank's start a thread waiting for it runs again. */
#define WAKE_US 81u

typedef struct fb {
    uint32_t addr;
    int32_t stride;
    uint32_t fmt;
} fb;

typedef struct disp {
    rl_psp *owner;
    fb cur, next;
    bool pending;
    uint64_t done;
    struct rl_window *win;
    rl_psp_frame_fn *fn;
    void *user;
    uint8_t rgb[RL_PSP_LCD_W * RL_PSP_LCD_H * 3];
    uint8_t shown[RL_PSP_LCD_W * RL_PSP_LCD_H * 3];
    bool shown_once;
} disp;

static disp *g_disp;

static disp *state(rl_psp *m)
{
    if (g_disp && g_disp->owner == m)
        return g_disp;
    if (!g_disp && !(g_disp = malloc(sizeof *g_disp)))
        rl_stop("host memory", "no host memory for the display");
    memset(g_disp, 0, sizeof *g_disp);
    g_disp->owner = m;
    g_disp->cur = (fb){0, 512, 3};
    return g_disp;
}

void rl_psp_set_window(rl_psp *m, struct rl_window *w) { state(m)->win = w; }

void rl_psp_set_frame_sink(rl_psp *m, rl_psp_frame_fn *fn, void *user)
{
    disp *d = state(m);
    d->fn = fn;
    d->user = user;
}

static uint8_t x5(uint32_t v) { return (uint8_t)((v << 3) | (v >> 2)); }
static uint8_t x6(uint32_t v) { return (uint8_t)((v << 2) | (v >> 4)); }
static uint8_t x4(uint32_t v) { return (uint8_t)(v * 17u); }

static void picture(rl_psp *m, const fb *f, uint8_t *rgb)
{
    memset(rgb, 0, RL_PSP_LCD_W * RL_PSP_LCD_H * 3);
    if (!f->addr || f->fmt > 3 || f->stride < (int32_t)RL_PSP_LCD_W)
        return;
    uint32_t bpp = f->fmt == 3 ? 4u : 2u;
    uint64_t span = ((uint64_t)(RL_PSP_LCD_H - 1) * (uint32_t)f->stride + RL_PSP_LCD_W) * bpp;
    if (span > RL_PSP_RAM_SIZE)
        return;
    const uint8_t *base = rl_psp_ptr(m, f->addr, (uint32_t)span);
    if (!base)
        return;
    for (uint32_t y = 0; y < RL_PSP_LCD_H; y++) {
        const uint8_t *row = base + (size_t)y * (uint32_t)f->stride * bpp;
        uint8_t *o = rgb + (size_t)y * RL_PSP_LCD_W * 3;
        for (uint32_t x = 0; x < RL_PSP_LCD_W; x++, o += 3) {
            const uint8_t *p = row + (size_t)x * bpp;
            uint32_t v = bpp == 4 ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 : (uint32_t)p[0] | (uint32_t)p[1] << 8;
            switch (f->fmt) {
            case 0:
                o[0] = x5(v & 31u), o[1] = x6((v >> 5) & 63u), o[2] = x5((v >> 11) & 31u);
                break;
            case 1:
                o[0] = x5(v & 31u), o[1] = x5((v >> 5) & 31u), o[2] = x5((v >> 10) & 31u);
                break;
            case 2:
                o[0] = x4(v & 15u), o[1] = x4((v >> 4) & 15u), o[2] = x4((v >> 8) & 15u);
                break;
            default:
                o[0] = (uint8_t)v, o[1] = (uint8_t)(v >> 8), o[2] = (uint8_t)(v >> 16);
                break;
            }
        }
    }
}

void rl_psp_display_picture(rl_psp *m, uint8_t *rgb) { picture(m, &state(m)->cur, rgb); }

static uint64_t t60(rl_psp *m) { return m->now * 60ull; }

uint64_t rl_psp_display_next_vblank(rl_psp *m)
{
    uint64_t k = t60(m) / FRAME60 + 1;
    return (k * FRAME60 + 59) / 60;
}

static void present(rl_psp *m, disp *d, uint64_t vcount)
{
    picture(m, &d->cur, d->rgb);
    rl_frame_presented();
    if (d->win)
        rl_window_present_rgb(d->win, d->rgb, RL_PSP_LCD_W, RL_PSP_LCD_H);
    if (d->shown_once && !memcmp(d->rgb, d->shown, sizeof d->rgb))
        return;
    memcpy(d->shown, d->rgb, sizeof d->rgb);
    d->shown_once = true;
    if (d->fn)
        d->fn(d->user, d->rgb, RL_PSP_LCD_W, RL_PSP_LCD_H, vcount);
}

void rl_psp_display_sync(rl_psp *m)
{
    disp *d = state(m);
    uint64_t k = t60(m) / FRAME60;
    if (k <= d->done)
        return;
    while (d->done < k) {
        d->done++;
        if (d->pending) {
            d->cur = d->next;
            d->pending = false;
        }
        rl_ports_script_frame(d->done);
        rl_psp_ctrl_vblank(m, (d->done * FRAME60 + 59) / 60);
    }
    present(m, d, k);
}

static bool in_vblank(rl_psp *m) { return t60(m) % FRAME60 < VBLANK60; }

static int32_t set_frame_buf(rl_psp *m, disp *d, uint32_t addr, int32_t stride, uint32_t fmt, uint32_t sync)
{
    if (sync > 1)
        return (int32_t)SCE_INVALID_MODE;
    if (addr) {
        uint32_t pa = addr & RL_PSP_PHYS_MASK;
        bool vram = pa >= RL_PSP_VRAM && pa < RL_PSP_VRAM + RL_PSP_VRAM_SIZE;
        bool ram = pa >= RL_PSP_RAM && pa < RL_PSP_RAM + RL_PSP_RAM_SIZE;
        if ((addr & 15u) || !(vram || ram))
            return (int32_t)SCE_INVALID_POINTER;
        if (!stride || (stride & 63))
            return (int32_t)SCE_INVALID_SIZE;
        if (fmt > 3)
            return (int32_t)SCE_INVALID_FORMAT;
    }
    (void)m;
    if (sync == 0) {
        if (fmt != d->cur.fmt || stride != d->cur.stride)
            return (int32_t)SCE_INVALID_MODE;
        d->cur.addr = addr;
        return 0;
    }
    d->next = (fb){addr, stride, fmt};
    d->pending = true;
    d->cur.stride = stride;
    d->cur.fmt = fmt;
    return 0;
}

static int32_t wait_vblank(rl_psp *m, rl_ctx *c, bool cb)
{
    int32_t r = rl_psp_wait_until(m, c, rl_psp_display_next_vblank(m) + WAKE_US, cb);
    rl_psp_display_sync(m);
    return r;
}

#define RET(v)                                                                                                         \
    do {                                                                                                               \
        rl_psp_ret(c, (uint32_t)(v));                                                                                  \
        return true;                                                                                                   \
    } while (0)

bool rl_psp_display_hle(rl_psp *m, rl_ctx *c, uint32_t id, int *rc)
{
    *rc = 0;
    uint32_t a0 = rl_psp_arg(c, 0), a1 = rl_psp_arg(c, 1), a2 = rl_psp_arg(c, 2), a3 = rl_psp_arg(c, 3);
    switch (id) {
    case RL_PSP_HLE_DISPLAY_SET_MODE:
    case RL_PSP_HLE_DISPLAY_GET_MODE:
    case RL_PSP_HLE_DISPLAY_GET_FRAME_PER_SEC:
    case RL_PSP_HLE_DISPLAY_SET_HOLD_MODE:
    case RL_PSP_HLE_DISPLAY_SET_RESUME_MODE:
    case RL_PSP_HLE_DISPLAY_SET_FRAME_BUF:
    case RL_PSP_HLE_DISPLAY_GET_FRAME_BUF:
    case RL_PSP_HLE_DISPLAY_IS_FOREGROUND:
    case RL_PSP_HLE_DISPLAY_GET_VCOUNT:
    case RL_PSP_HLE_DISPLAY_IS_VBLANK:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_CB:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_CB:
    case RL_PSP_HLE_DISPLAY_GET_CURRENT_HCOUNT:
    case RL_PSP_HLE_DISPLAY_GET_ACCUMULATED_HCOUNT:
        break;
    default:
        return false;
    }
    disp *d = state(m);
    rl_psp_display_sync(m);
    switch (id) {
    case RL_PSP_HLE_DISPLAY_SET_MODE:
        if (a0 != 0)
            RET(SCE_INVALID_MODE);
        if (a1 != RL_PSP_LCD_W || a2 != RL_PSP_LCD_H)
            RET(SCE_INVALID_SIZE);
        RET(wait_vblank(m, c, false));
    case RL_PSP_HLE_DISPLAY_GET_MODE:
        rl_psp_wr32(m, a0, 0);
        rl_psp_wr32(m, a1, RL_PSP_LCD_W);
        rl_psp_wr32(m, a2, RL_PSP_LCD_H);
        RET(0);
    case RL_PSP_HLE_DISPLAY_GET_FRAME_PER_SEC: {
        float fps = 59.94006f;
        memcpy(&c->f[0], &fps, 4);
        RET(0);
    }
    case RL_PSP_HLE_DISPLAY_SET_HOLD_MODE:
    case RL_PSP_HLE_DISPLAY_SET_RESUME_MODE:
        RET(0);
    case RL_PSP_HLE_DISPLAY_SET_FRAME_BUF:
        RET(set_frame_buf(m, d, a0, (int32_t)a1, a2, a3));
    case RL_PSP_HLE_DISPLAY_GET_FRAME_BUF: {
        const fb *f = a3 == 1 && d->pending ? &d->next : &d->cur;
        rl_psp_wr32(m, a0, f->addr);
        rl_psp_wr32(m, a1, (uint32_t)f->stride);
        rl_psp_wr32(m, a2, f->fmt);
        RET(0);
    }
    case RL_PSP_HLE_DISPLAY_IS_FOREGROUND:
        RET(d->cur.addr != 0);
    case RL_PSP_HLE_DISPLAY_GET_VCOUNT:
        RET(t60(m) / FRAME60);
    case RL_PSP_HLE_DISPLAY_IS_VBLANK:
        RET(in_vblank(m));
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_CB:
        if (in_vblank(m))
            RET(0);
        RET(wait_vblank(m, c, id == RL_PSP_HLE_DISPLAY_WAIT_VBLANK_CB));
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_CB:
        RET(wait_vblank(m, c, id == RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_CB));
    case RL_PSP_HLE_DISPLAY_GET_CURRENT_HCOUNT:
        RET(t60(m) % FRAME60 / LINE60);
    default:
        RET(t60(m) / LINE60);
    }
}
