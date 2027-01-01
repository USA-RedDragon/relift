/**
 * @file display.c
 * @brief SceDisplay and the run with its screen: the main thread starts, and
 * the run's own thread keeps the LCD's refresh, 60000/1001 Hz, on relift's
 * frame pacing. At each vertical blank the framebuffer a NEXTFRAME
 * sceDisplaySetFrameBuf asked for takes effect, the input script advances a
 * frame, the controller and touch panels take their samples (ctrl.c), the
 * threads waiting for the blank run again and the picture goes to the
 * window, or headless to PNG dumps (--png at the end of the run, --png-dir
 * every --png-every frames).
 *
 * Signatures, structures and error codes are vita-headers' (MIT)
 * psp2/display.h and psp2common/display.h: a framebuffer is
 * SceDisplayFrameBuf (size 24, base, pitch in pixels, pixel format, width,
 * height) at one of the resolutions 960x544, 720x408, 640x368 or 480x272,
 * in A8B8G8R8 (bytes R, G, B, A) or A2B10G10R10. The picture is the
 * framebuffer's own size; the window scales it. The callback variants
 * (...CB) wait as the plain ones do: this layer has no callbacks to run
 * while a thread waits.
 */
#include "vita.h"
#include "png.h"

#include <relift/frame.h>
#include <relift/pacing.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief The largest picture: the LCD's 960 x 544. */
#define LCD_W 960u
#define LCD_H 544u
/** @brief One frame is 1001/60000 s. */
#define FRAME_NUM_NS 1001000000000ull
#define FRAME_DEN 60000u

/** @name Error codes (psp2common/display.h). */
/** @{ */
#define SCE_DISPLAY_ERROR_INVALID_VALUE 0x80290001u
#define SCE_DISPLAY_ERROR_INVALID_ADDR 0x80290002u
#define SCE_DISPLAY_ERROR_INVALID_PIXELFORMAT 0x80290003u
#define SCE_DISPLAY_ERROR_INVALID_PITCH 0x80290004u
#define SCE_DISPLAY_ERROR_INVALID_RESOLUTION 0x80290005u
#define SCE_DISPLAY_ERROR_INVALID_UPDATETIMING 0x80290006u
/** @} */

#define FMT_A8B8G8R8 0x00000000u
#define FMT_A2B10G10R10 0x60800000u
#define FB_SIZE 24u

typedef struct fb {
    uint32_t base, pitch, fmt, w, h;
} fb;

static struct {
    fb cur, next;
    bool pending;
    uint64_t vcount;
    /** @brief What a thread waiting for a vertical blank waits on (no UID: never in the table). */
    vita_obj vblank;
} D;

typedef struct run {
    const vita_display_opts *o;
    uint32_t entry;
    uint32_t code;
    int status;
    rl_window *win;
    uint8_t rgb[LCD_W * LCD_H * 3];
    uint32_t w, h;
    uint8_t lit_rgb[LCD_W * LCD_H * 3];
    uint32_t lit_w, lit_h;
    bool lit;
    bool quit;
} run;

static run *g_run;

uint64_t vita_vcount(void) { return D.vcount; }

void vita_vblank_wait(vita_thread *t, uint64_t vcount)
{
    if (vcount <= D.vcount)
        return;
    t->wobj = &D.vblank;
    t->wneed = (uint32_t)vcount;
    t->wdone = false;
    vita_block(t, 0);
}

/** @brief One vertical blank (under the lock): the latch, the samples and the waiters. */
static void vblank(void)
{
    D.vcount++;
    if (D.pending) {
        D.cur = D.next;
        D.pending = false;
    }
    vita_ctrl_vblank(D.vcount);
    for (vita_thread *t = vita_p.threads; t; t = t->next)
        if (t->state == VITA_TS_WAITING && !t->wdone && t->wobj == &D.vblank && (int32_t)((uint32_t)D.vcount - t->wneed) >= 0)
            vita_wake(t, SCE_OK);
}

static uint8_t c10(uint32_t v) { return (uint8_t)((v & 0x3FFu) >> 2); }

static bool readable(const fb *f)
{
    uint64_t bytes = ((uint64_t)f->pitch * (f->h - 1u) + f->w) * 4u;
    return f->base && bytes <= UINT32_MAX && vita_mem_ok(f->base, (uint32_t)bytes, false);
}

/** @brief The framebuffer f as RGB888 into rgb (under the lock); false when it shows nothing. */
static bool picture(const fb *f, uint8_t *rgb, uint32_t *w, uint32_t *h)
{
    *w = f->base ? f->w : LCD_W;
    *h = f->base ? f->h : LCD_H;
    size_t row = (size_t)f->pitch * 4u;
    if (!readable(f)) {
        memset(rgb, 0, (size_t)*w * *h * 3u);
        return false;
    }
    const uint8_t *src = (const uint8_t *)vita_p.vm.base + f->base;
    for (uint32_t y = 0; y < f->h; y++) {
        const uint8_t *s = src + row * y;
        uint8_t *o = rgb + (size_t)y * f->w * 3u;
        for (uint32_t x = 0; x < f->w; x++, s += 4, o += 3) {
            if (f->fmt == FMT_A2B10G10R10) {
                uint32_t v = (uint32_t)s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | (uint32_t)s[3] << 24;
                o[0] = c10(v), o[1] = c10(v >> 10), o[2] = c10(v >> 20);
            } else {
                o[0] = s[0], o[1] = s[1], o[2] = s[2];
            }
        }
    }
    return true;
}

static void dump(const uint8_t *rgb, uint32_t w, uint32_t h, const char *path)
{
    if (!rl_png_write_rgb24(path, w, h, rgb, (size_t)w * 3u))
        fprintf(stderr, "relift-vita: could not write %s\n", path);
}

static void on_window(void *user, rl_window *w, int event)
{
    (void)user;
    (void)w;
    if (event == RL_WINDOW_CLOSE && g_run)
        __atomic_store_n(&g_run->quit, true, __ATOMIC_RELEASE);
}

/** @brief Waits until the process ended or ns passed; true when it ended. */
static bool ended_within(uint64_t ns)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    uint64_t at = (uint64_t)ts.tv_nsec + ns;
    ts.tv_sec += (time_t)(at / 1000000000ull);
    ts.tv_nsec = (long)(at % 1000000000ull);
    vita_lock();
    while (!vita_p.exited && ns) {
        if (pthread_cond_timedwait(&vita_p.exit_cv, &vita_p.lock, &ts) != 0)
            break;
    }
    bool done = vita_p.exited;
    vita_unlock();
    return done;
}

/** @brief One frame: the input script's frame, the vertical blank, the picture, the window and the dumps. */
static void frame(run *r)
{
    vita_lock();
    rl_ports_script_frame(D.vcount + 1u);
    vblank();
    uint64_t n = D.vcount;
    bool lit = picture(&D.cur, r->rgb, &r->w, &r->h);
    if (lit && r->o->png) {
        memcpy(r->lit_rgb, r->rgb, (size_t)r->w * r->h * 3u);
        r->lit_w = r->w;
        r->lit_h = r->h;
        r->lit = true;
    }
    vita_unlock();
    rl_frame_presented();
    if (r->win)
        rl_window_present_rgb(r->win, r->rgb, r->w, r->h);
    const vita_display_opts *o = r->o;
    if (o->png_dir && o->png_every && n % o->png_every == 0) {
        char path[4096];
        snprintf(path, sizeof path, "%s/frame%06llu.png", o->png_dir, (unsigned long long)n);
        dump(r->rgb, r->w, r->h, path);
    }
}

static int body(void *arg)
{
    run *r = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb && !r->o->headless)
        r->win = rl_window_open_rgb(b, r->o->title && *r->o->title ? r->o->title : "relift", LCD_W, LCD_H);
    vita_lock();
    int started = vita_start_main(r->entry);
    vita_unlock();
    if (started != 0) {
        r->status = -1;
        return 1;
    }
    rl_pacing_frame_clock clock = { 0 };
    for (;;) {
        uint64_t wait = rl_pacing_frame_wait_ratio_ns(&clock, rl_clock_ns(), FRAME_NUM_NS, FRAME_DEN);
        if (ended_within(wait))
            break;
        frame(r);
        bool stop = r->o->frames && D.vcount >= r->o->frames;
        if (stop || __atomic_load_n(&r->quit, __ATOMIC_ACQUIRE)) {
            vita_lock();
            if (!vita_p.exiting)
                vita_process_exit(0);
            vita_unlock();
        }
    }
    vita_lock();
    bool lit = picture(&D.cur, r->rgb, &r->w, &r->h);
    r->code = vita_p.exit_code;
    vita_unlock();
    if (r->o->png) {
        if (!lit && r->lit)
            dump(r->lit_rgb, r->lit_w, r->lit_h, r->o->png);
        else
            dump(r->rgb, r->w, r->h, r->o->png);
    }
    if (r->win)
        b->close(r->win);
    r->win = NULL;
    return 0;
}

int vita_display_run(const vita_display_opts *o, uint32_t entry, uint32_t *code)
{
    memset(&D, 0, sizeof D);
    D.vblank.kind = VITA_K_THREAD;
    run *r = calloc(1, sizeof *r);
    if (!r)
        return -1;
    r->o = o;
    r->entry = entry;
    g_run = r;
    rl_settings_declare_runtime();
    if (o->headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, NULL);
    int w = rl_window_main(body, r);
    rl_window_set_events(NULL, NULL);
    g_run = NULL;
    *code = r->code;
    int status = w != 0 || r->status ? -1 : 0;
    free(r);
    return status;
}

/** @brief Whether w x h is a resolution the display takes. */
static bool resolution_ok(uint32_t w, uint32_t h)
{
    return (w == 960u && h == 544u) || (w == 720u && h == 408u) || (w == 640u && h == 368u) || (w == 480u && h == 272u);
}

static int set_frame_buf(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t p = c->r[0], sync = c->r[1];
    if (sync > 1u) {
        c->r[0] = SCE_DISPLAY_ERROR_INVALID_UPDATETIMING;
        return RL_OK;
    }
    fb f = { 0 };
    if (p) {
        uint32_t w[6];
        if (!vita_read(p, w, sizeof w)) {
            c->r[0] = SCE_DISPLAY_ERROR_INVALID_ADDR;
            return RL_OK;
        }
        if (w[0] != FB_SIZE) {
            c->r[0] = SCE_DISPLAY_ERROR_INVALID_VALUE;
            return RL_OK;
        }
        f = (fb){ w[1], w[2], w[3], w[4], w[5] };
        if (f.fmt != FMT_A8B8G8R8 && f.fmt != FMT_A2B10G10R10) {
            c->r[0] = SCE_DISPLAY_ERROR_INVALID_PIXELFORMAT;
            return RL_OK;
        }
        if (!resolution_ok(f.w, f.h)) {
            c->r[0] = SCE_DISPLAY_ERROR_INVALID_RESOLUTION;
            return RL_OK;
        }
        if (f.pitch < f.w) {
            c->r[0] = SCE_DISPLAY_ERROR_INVALID_PITCH;
            return RL_OK;
        }
        if ((f.base & 0xFu) || !readable(&f)) {
            c->r[0] = SCE_DISPLAY_ERROR_INVALID_ADDR;
            return RL_OK;
        }
    }
    if (sync == 0) {
        if (!f.base && g_run && g_run->o->png && readable(&D.cur))
            g_run->lit = picture(&D.cur, g_run->lit_rgb, &g_run->lit_w, &g_run->lit_h);
        D.cur = f;
        D.pending = false;
    } else {
        D.next = f;
        D.pending = true;
    }
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int get_frame_buf(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t p = c->r[0], sync = c->r[1];
    if (sync > 1u) {
        c->r[0] = SCE_DISPLAY_ERROR_INVALID_UPDATETIMING;
        return RL_OK;
    }
    uint32_t size = 0;
    if (!p || !vita_read(p, &size, 4) || size != FB_SIZE || !vita_mem_ok(p, FB_SIZE, true)) {
        c->r[0] = SCE_DISPLAY_ERROR_INVALID_VALUE;
        return RL_OK;
    }
    const fb *f = sync == 1u && D.pending ? &D.next : &D.cur;
    uint32_t w[6] = { FB_SIZE, f->base, f->pitch, f->fmt, f->w, f->h };
    vita_write(p, w, sizeof w);
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int wait_vblank(rl_ctx *c, vita_thread *t)
{
    vita_vblank_wait(t, D.vcount + 1u);
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int wait_vblank_multi(rl_ctx *c, vita_thread *t)
{
    uint32_t n = c->r[0];
    if (n == 0u || n > 0x7FFFFFFFu) {
        c->r[0] = SCE_DISPLAY_ERROR_INVALID_VALUE;
        return RL_OK;
    }
    vita_vblank_wait(t, D.vcount + n);
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int wait_set_frame_buf(rl_ctx *c, vita_thread *t)
{
    if (D.pending)
        vita_vblank_wait(t, D.vcount + 1u);
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int wait_set_frame_buf_multi(rl_ctx *c, vita_thread *t)
{
    uint32_t n = c->r[0];
    if (n == 0u || n > 0x7FFFFFFFu) {
        c->r[0] = SCE_DISPLAY_ERROR_INVALID_VALUE;
        return RL_OK;
    }
    vita_vblank_wait(t, D.vcount + n);
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int get_refresh_rate(rl_ctx *c, vita_thread *t)
{
    (void)t;
    float hz = 59.94005994f;
    if (!c->r[0] || !vita_write(c->r[0], &hz, sizeof hz)) {
        c->r[0] = SCE_DISPLAY_ERROR_INVALID_VALUE;
        return RL_OK;
    }
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int get_vcount(rl_ctx *c, vita_thread *t)
{
    (void)t;
    c->r[0] = (uint32_t)D.vcount & 0x7FFFFFFFu;
    return RL_OK;
}

/// coverage: vita/imports SceDisplayUser:0x7A410B64 SceDisplayUser:0x42AE6BBC SceDisplay:0x5795E898 SceDisplay:0x78B41B92 SceDisplay:0xDD0A13B8 SceDisplay:0x05F27764 SceDisplay:0x9423560C SceDisplay:0x814C90AF SceDisplay:0x7D9864A8 SceDisplay:0x3E796EF5 SceDisplay:0xA08CA60D SceDisplay:0xB6FDE0BA
const vita_hle vita_hle_display[] = {
    { VITA_LIB_SCEDISPLAYUSER, 0x7A410B64u, "sceDisplaySetFrameBuf", set_frame_buf },
    { VITA_LIB_SCEDISPLAYUSER, 0x42AE6BBCu, "sceDisplayGetFrameBuf", get_frame_buf },
    { VITA_LIB_SCEDISPLAY, 0x5795E898u, "sceDisplayWaitVblankStart", wait_vblank },
    { VITA_LIB_SCEDISPLAY, 0x78B41B92u, "sceDisplayWaitVblankStartCB", wait_vblank },
    { VITA_LIB_SCEDISPLAY, 0xDD0A13B8u, "sceDisplayWaitVblankStartMulti", wait_vblank_multi },
    { VITA_LIB_SCEDISPLAY, 0x05F27764u, "sceDisplayWaitVblankStartMultiCB", wait_vblank_multi },
    { VITA_LIB_SCEDISPLAY, 0x9423560Cu, "sceDisplayWaitSetFrameBuf", wait_set_frame_buf },
    { VITA_LIB_SCEDISPLAY, 0x814C90AFu, "sceDisplayWaitSetFrameBufCB", wait_set_frame_buf },
    { VITA_LIB_SCEDISPLAY, 0x7D9864A8u, "sceDisplayWaitSetFrameBufMulti", wait_set_frame_buf_multi },
    { VITA_LIB_SCEDISPLAY, 0x3E796EF5u, "sceDisplayWaitSetFrameBufMultiCB", wait_set_frame_buf_multi },
    { VITA_LIB_SCEDISPLAY, 0xA08CA60Du, "sceDisplayGetRefreshRate", get_refresh_rate },
    { VITA_LIB_SCEDISPLAY, 0xB6FDE0BAu, "sceDisplayGetVcount", get_vcount },
};
const uint32_t vita_hle_display_count = sizeof vita_hle_display / sizeof vita_hle_display[0];
