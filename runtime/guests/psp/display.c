/**
 * @file display.c
 * @brief sceDisplay (display.h). The refresh is 60000/1001 Hz: a frame is
 * 1001000/60 microseconds of virtual time and 286 lines of 3500/60
 * microseconds each, the first 818 microseconds of a frame are the vertical
 * blank (its last two lines the vertical sync), and a thread waiting for the
 * blank's start runs again 81 microseconds after it, as the pspautotests
 * display tests measured on a PSP. The vertical blanks are run when the
 * program next calls the display or the controller: each one takes the
 * framebuffer a latched sceDisplaySetFrameBuf asked for, advances the input
 * script's frame and takes a controller sample, and the last one hands the
 * picture to the window and the sink. The sub-interrupt handlers of the
 * vertical blank interrupt (PSP_VBLANK_INT) run at its start, as the
 * kernel runs alarms, before that blank's controller sample.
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
    SCE_INVALID_VALUE = 0x800001FEu,
    SCE_PRIV_REQUIRED = 0x80000023u,
    PSP_ILLEGAL_INTRCODE = 0x80020065u,
};

/** @brief The vertical blank's interrupt number (pspintrman.h's PSP_VBLANK_INT). */
#define VBLANK_INT 30u
/** @brief Its sub-interrupt handlers. */
#define SUBS 16u
/** @brief The span of VRAM and its mirrors a framebuffer may start in. */
#define VRAM_MIRRORS 0x800000u
/** @brief The end of the RAM span a framebuffer may start in. */
#define RAM_SPAN_END 0x10000000u

/** @brief A frame in sixtieths of a microsecond. */
#define FRAME60 1001000ull
/** @brief A line in sixtieths of a microsecond. */
#define LINE60 3500ull
/** @brief The vertical blank's length in sixtieths of a microsecond. */
#define VBLANK60 (818ull * 60ull)
/** @brief Where the vertical sync starts, in sixtieths of a microsecond: the last two lines of the blank. */
#define VSYNC60 (12ull * LINE60)
/** @brief How long after the blank's start a thread waiting for it runs again. */
#define WAKE_US 81u
/** @brief The backlight level sceDisplayGetBrightness reports (of 0 to 100). */
#define BRIGHTNESS 72u
/** @brief What a display or controller call costs on the clock. */
#define CALL_US 1u
/** @brief From the blank's start to its sub-interrupt handlers' first instruction. */
#define INTR_ENTRY 29u
/** @brief From the handlers' return to the interrupted code. */
#define INTR_EXIT 49u

typedef struct fb {
    uint32_t addr;
    int32_t stride;
    uint32_t fmt;
} fb;

typedef struct sub {
    uint32_t fn, arg;
    bool on;
} sub;

typedef struct disp {
    rl_psp *owner;
    fb cur, next;
    bool pending;
    /** @brief The framebuffer the last vertical blank showed was not NULL (sceDisplayIsForeground). */
    bool fg;
    uint64_t done;
    /** @brief What sceDisplayAdjustAccumulatedHcount added to the line count. */
    int64_t hbase;
    sub subs[SUBS];
    /** @brief The last vertical blank whose interrupt ran. */
    uint64_t intr_done;
    /** @brief The handlers run: the blank they run in is not synced yet. */
    bool holding;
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
    if (d->holding && k)
        k--;
    if (k <= d->done)
        return;
    while (d->done < k) {
        d->done++;
        if (d->pending) {
            d->cur = d->next;
            d->pending = false;
        }
        d->fg = d->cur.addr != 0;
        rl_ports_script_frame(d->done);
        rl_psp_ctrl_vblank(m, (d->done * FRAME60 + 59) / 60);
    }
    present(m, d, k);
}

static bool in_vblank(rl_psp *m) { return t60(m) % FRAME60 < VBLANK60; }

/** @brief A pointer into the kernel segments, which a user program's out pointer may not be. */
static bool kernel_ptr(uint32_t va) { return (va & 0x80000000u) != 0; }

static uint64_t vblank_at(uint64_t k) { return (k * FRAME60 + 59) / 60; }

static bool any_sub(const disp *d)
{
    for (unsigned i = 0; i < SUBS; i++)
        if (d->subs[i].on && d->subs[i].fn)
            return true;
    return false;
}

uint64_t rl_psp_display_intr_at(rl_psp *m)
{
    disp *d = g_disp;
    return d && d->owner == m && any_sub(d) ? vblank_at(d->intr_done + 1) : UINT64_MAX;
}

void rl_psp_display_intr(rl_psp *m)
{
    disp *d = g_disp;
    if (!d || d->owner != m || !any_sub(d))
        return;
    uint64_t k = t60(m) / FRAME60;
    if (k <= d->intr_done || m->intr_off)
        return;
    d->intr_done = k;
    if (m->in_intr || !m->cur || !m->cur->rt)
        return;
    d->holding = true;
    rl_psp_display_sync(m);
    m->now += INTR_ENTRY;
    for (unsigned i = 0; i < SUBS; i++)
        if (d->subs[i].on && d->subs[i].fn)
            rl_psp_intr_call(m, d->subs[i].fn, i, d->subs[i].arg);
    d->holding = false;
    m->now += INTR_EXIT;
    m->timer_woke = true;
    rl_psp_display_sync(m);
}

static int32_t sub_intr(rl_psp *m, disp *d, uint32_t id, uint32_t intno, uint32_t no, uint32_t fn, uint32_t arg)
{
    if (intno != VBLANK_INT || no >= SUBS)
        return (int32_t)PSP_ILLEGAL_INTRCODE;
    sub *s = &d->subs[no];
    switch (id) {
    case RL_PSP_HLE_REGISTER_SUB_INTR_HANDLER:
        s->fn = fn;
        s->arg = arg;
        return 0;
    case RL_PSP_HLE_RELEASE_SUB_INTR_HANDLER:
        *s = (sub){0};
        return 0;
    case RL_PSP_HLE_ENABLE_SUB_INTR:
        if (!any_sub(d))
            d->intr_done = t60(m) / FRAME60;
        s->on = true;
        return 0;
    default:
        s->on = false;
        return 0;
    }
}

static int32_t set_frame_buf(rl_psp *m, disp *d, uint32_t addr, int32_t stride, uint32_t fmt, uint32_t sync)
{
    if (sync > 1)
        return (int32_t)SCE_INVALID_MODE;
    if (addr) {
        uint32_t pa = addr & RL_PSP_PHYS_MASK, seg = addr >> 29;
        bool vram = pa >= RL_PSP_VRAM && pa < RL_PSP_VRAM + VRAM_MIRRORS;
        bool ram = pa >= RL_PSP_RAM && pa < RAM_SPAN_END;
        if ((addr & 15u) || seg == 1u || seg > 5u || !(vram || ram))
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

static int32_t wait_vblank_k(rl_psp *m, rl_ctx *c, uint64_t k, bool cb)
{
    int32_t r = rl_psp_wait_until(m, c, vblank_at(k) + WAKE_US, cb);
    rl_psp_display_sync(m);
    if (m->cur)
        m->cur->vblank_seen = k;
    return r;
}

static int32_t wait_vblank(rl_psp *m, rl_ctx *c, bool cb) { return wait_vblank_k(m, c, t60(m) / FRAME60 + 1, cb); }

/** @brief Why a vertical blank wait cannot block here, 0 when it can. */
static int32_t no_wait(rl_psp *m)
{
    if (m->in_intr)
        return (int32_t)PSP_ILLEGAL_CONTEXT;
    if (m->dispatch_off || m->intr_off)
        return (int32_t)PSP_CAN_NOT_WAIT;
    return 0;
}

static int32_t vblank_rest(rl_psp *m)
{
    uint64_t at = t60(m) % FRAME60;
    return at < VBLANK60 ? (int32_t)((VBLANK60 - at + LINE60 - 1) / LINE60) : -1;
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
    case RL_PSP_HLE_DISPLAY_GET_BRIGHTNESS:
    case RL_PSP_HLE_DISPLAY_GET_RESUME_MODE:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_MULTI:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_MULTI_CB:
    case RL_PSP_HLE_DISPLAY_ADJUST_ACCUMULATED_HCOUNT:
    case RL_PSP_HLE_DISPLAY_GET_VBLANK_REST:
    case RL_PSP_HLE_DISPLAY_IS_VSYNC:
    case RL_PSP_HLE_REGISTER_SUB_INTR_HANDLER:
    case RL_PSP_HLE_RELEASE_SUB_INTR_HANDLER:
    case RL_PSP_HLE_ENABLE_SUB_INTR:
    case RL_PSP_HLE_DISABLE_SUB_INTR:
        break;
    default:
        return false;
    }
    disp *d = state(m);
    rl_psp_tick(m, CALL_US);
    rl_psp_display_sync(m);
    switch (id) {
    case RL_PSP_HLE_DISPLAY_SET_MODE:
        if (a0 != 0)
            RET(SCE_INVALID_MODE);
        if (a1 != RL_PSP_LCD_W || a2 != RL_PSP_LCD_H)
            RET(SCE_INVALID_SIZE);
        RET(wait_vblank(m, c, false));
    case RL_PSP_HLE_DISPLAY_GET_MODE:
        if (kernel_ptr(a0) || kernel_ptr(a1) || kernel_ptr(a2))
            RET(SCE_PRIV_REQUIRED);
        rl_psp_wr32(m, a0, 0);
        rl_psp_wr32(m, a1, RL_PSP_LCD_W);
        rl_psp_wr32(m, a2, RL_PSP_LCD_H);
        RET(0);
    case RL_PSP_HLE_DISPLAY_GET_BRIGHTNESS:
        if (kernel_ptr(a0) || kernel_ptr(a1))
            RET(SCE_PRIV_REQUIRED);
        rl_psp_wr32(m, a0, BRIGHTNESS);
        rl_psp_wr32(m, a1, 0);
        RET(0);
    case RL_PSP_HLE_DISPLAY_GET_RESUME_MODE:
        if (kernel_ptr(a0))
            RET(SCE_PRIV_REQUIRED);
        rl_psp_wr32(m, a0, 0);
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
        if (!a0)
            RET(SCE_INVALID_POINTER);
        if (kernel_ptr(a0) || kernel_ptr(a1) || kernel_ptr(a2))
            RET(SCE_PRIV_REQUIRED);
        const fb *f = a3 == 1 && d->pending ? &d->next : &d->cur;
        rl_psp_wr32(m, a0, f->addr);
        rl_psp_wr32(m, a1, (uint32_t)f->stride);
        rl_psp_wr32(m, a2, f->fmt);
        RET(0);
    }
    case RL_PSP_HLE_DISPLAY_IS_FOREGROUND:
        RET(d->fg);
    case RL_PSP_HLE_DISPLAY_GET_VCOUNT:
        RET(t60(m) / FRAME60);
    case RL_PSP_HLE_DISPLAY_IS_VBLANK:
        RET(in_vblank(m));
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_CB:
        if (in_vblank(m)) {
            if (m->cur && !m->in_intr)
                m->cur->vblank_seen = t60(m) / FRAME60;
            RET(1);
        }
        if (no_wait(m))
            RET(no_wait(m));
        RET(wait_vblank(m, c, id == RL_PSP_HLE_DISPLAY_WAIT_VBLANK_CB));
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_CB:
        if (no_wait(m))
            RET(no_wait(m));
        RET(wait_vblank(m, c, id == RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_CB));
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_MULTI:
    case RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_MULTI_CB: {
        if ((int32_t)a0 <= 0)
            RET(SCE_INVALID_VALUE);
        if (no_wait(m))
            RET(no_wait(m));
        uint64_t k = m->cur->vblank_seen + a0, next = t60(m) / FRAME60 + 1;
        RET(wait_vblank_k(m, c, k > next ? k : next, id == RL_PSP_HLE_DISPLAY_WAIT_VBLANK_START_MULTI_CB));
    }
    case RL_PSP_HLE_DISPLAY_GET_CURRENT_HCOUNT:
        RET(t60(m) % FRAME60 / LINE60);
    case RL_PSP_HLE_DISPLAY_ADJUST_ACCUMULATED_HCOUNT:
        if ((int32_t)a0 < 0)
            RET(SCE_INVALID_VALUE);
        d->hbase = (int64_t)a0 - (int64_t)(t60(m) / LINE60);
        RET(0);
    case RL_PSP_HLE_DISPLAY_GET_VBLANK_REST:
        RET(vblank_rest(m));
    case RL_PSP_HLE_DISPLAY_IS_VSYNC:
        RET(in_vblank(m) && t60(m) % FRAME60 >= VSYNC60);
    case RL_PSP_HLE_DISPLAY_GET_ACCUMULATED_HCOUNT:
        RET((uint64_t)((int64_t)(t60(m) / LINE60) + d->hbase) & 0x7FFFFFFFu);
    default:
        RET(sub_intr(m, d, id, a0, a1, a2, a3));
    }
}
