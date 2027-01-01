/**
 * @file window_sdl3.c
 * @brief Host windows, Vulkan surfaces and input through SDL3 (zlib
 * license). Built with VIDEO=sdl3.
 *
 * SDL's video calls run on the thread that called init; open, close and
 * surface creation from other threads go through SDL_RunOnMainThread, which
 * the event loop in run serves. Keyboard, mouse and gamepads become
 * rl_input snapshots; with no gamepad connected, pad 0 follows the keyboard.
 * Fingers, the gamepad count, the view size and the back gesture go to the
 * on-screen controller (touchpad.h); when it is in use, frames are drawn at
 * the picture place it names with its overlay on top. While a text entry
 * panel is open (textentry.h), the window's presenter shows the panel over
 * the last picture, typed text and keys go to the panel and the guest gets
 * no input. The shader compile screen (warmup.h) is drawn the same two ways: the blocking card as the window's whole
 * picture while the game waits, the corner card as an overlay on the running game's frames.
 */
#include <relift/appinfo.h>
#include <relift/finish.h>
#include <relift/input.h>
#include <relift/mouse.h>
#include <relift/input_names.h>
#include <relift/menu.h>
#include <relift/padart.h>
#include <relift/ports.h>
#include <relift/post.h>
#include <relift/audio.h>
#include <relift/pad_audio.h>
#include <relift/settings.h>
#include <relift/textentry.h>
#include <relift/touchpad.h>
#include <relift/warmup.h>
#include <relift/window.h>

#ifdef __ANDROID__
#include <android/native_window.h>
#include <relift/android_surface.h>
#include <relift/android.h>
#endif

#include "core.h"
#include "driver_cache.h"
#include "fps_int.h"
#include "hostlib.h"
#include "menu_input.h"
#include "present.h"
#include "snapshot.h"
#include "vkmin.h"

#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define RL_MOBILE 1
#endif
#if !defined(RL_MOBILE) && (defined(__linux__) || defined(_WIN32) || defined(__APPLE__))
#define RL_DESKTOP_KEEP_AWAKE 1
#include "keep_awake.h"
#ifdef _WIN32
#include "keep_awake_win.h"
#endif
#endif

/** @brief SDL's sharp bilinear sampling: PIXELART from SDL 3.4 (blends only at texel edges), else linear. */
#if SDL_VERSION_ATLEAST(3, 4, 0)
#define SHARP_SCALE SDL_SCALEMODE_PIXELART
#else
#define SHARP_SCALE SDL_SCALEMODE_LINEAR
#endif

typedef struct stereo_pixels {
    uint8_t *px;
    size_t cap;
    const uint8_t *source;
    uint32_t width, height, eye;
} stereo_pixels;

typedef struct sdl_win {
    rl_window head;
    SDL_Window *w;
    SDL_WindowID id;
    uint32_t width, height;
    uint32_t screen_w, screen_h;
    /** @brief The screen's refresh rate in millihertz, 0 unknown. */
    uint32_t screen_mhz;
    SDL_Renderer *r;
    SDL_Texture *t;
    uint32_t tw, th;
    uint32_t lw, lh;
    SDL_Texture *ov;
    uint32_t ow, oh;
    SDL_Texture *menu;
    uint32_t menu_w, menu_h;
    SDL_Texture *te;
    uint32_t te_w, te_h;
    SDL_Texture *warmup, *stereo_ui;
    uint32_t warmup_w, warmup_h;
    uint32_t stereo_ui_w, stereo_ui_h;
    const uint8_t *stereo_ui_source;
    bool logical;
    bool fit;
    bool integer;
    int sampling;
    bool no_renderer;
    rl_present *pres;
    bool pres_tried;
    bool pres_unavailable;
    rl_window_stereo stereo;
    uint32_t stereo_frame_w, stereo_frame_h;
    stereo_pixels overlay_sbs, warmup_sbs, text_sbs, fps_sbs;
    struct sdl_win *next;
    struct surface_req *surface_requests;
    bool surface_closed;
} sdl_win;

static rl_window_stereo stereo_mode(const sdl_win *w)
{
    return w ? __atomic_load_n(&w->stereo, __ATOMIC_ACQUIRE) : RL_STEREO_OFF;
}

static uint32_t overlay_width(rl_window_stereo mode, uint32_t width)
{
    return mode == RL_STEREO_FULL && width >= 2 ? width / 2 : width;
}

static float overlay_x(const sdl_win *w, uint32_t width, float x)
{
    rl_window_stereo mode = stereo_mode(w);
    if (mode == RL_STEREO_OFF || width < 2)
        return x;
    uint32_t half = width / 2, eye = overlay_width(mode, width);
    if (x >= (float)half)
        return (x - (float)half) * (float)eye / (float)(width - half);
    return x * (float)eye / (float)half;
}

static void render_overlay(sdl_win *w, SDL_Texture *texture, uint32_t width, uint32_t height)
{
    if (stereo_mode(w) == RL_STEREO_OFF || width < 2) {
        SDL_RenderTexture(w->r, texture, NULL, NULL);
        return;
    }
    uint32_t half = width / 2;
    SDL_FRect left = { 0, 0, (float)half, (float)height };
    SDL_FRect right = { (float)half, 0, (float)(width - half), (float)height };
    SDL_RenderTexture(w->r, texture, NULL, &left);
    SDL_RenderTexture(w->r, texture, NULL, &right);
}

static const uint8_t *pack_stereo(stereo_pixels *out, const uint8_t *px, uint32_t eye, uint32_t width,
                                  uint32_t height, size_t src_bpp, size_t dst_bpp, int32_t dirty[4])
{
    if (!px || !eye || width < 2 || !height || (size_t)width > SIZE_MAX / dst_bpp / height) {
        out->source = NULL;
        return NULL;
    }
    size_t pitch = (size_t)width * dst_bpp;
    size_t need = pitch * height;
    if (need > out->cap) {
        uint8_t *buf = realloc(out->px, need);
        if (!buf) {
            out->source = NULL;
            return NULL;
        }
        out->px = buf;
        out->cap = need;
    }
    if (out->source != px || out->width != width || out->height != height || out->eye != eye) {
        out->source = px;
        out->width = width;
        out->height = height;
        out->eye = eye;
        dirty[1] = 0;
        dirty[2] = (int32_t)width;
        dirty[3] = (int32_t)height;
    }
    if (dirty[2] <= 0 || dirty[3] <= 0)
        return out->px;
    uint32_t y0 = dirty[1] > 0 ? (uint32_t)dirty[1] : 0;
    uint32_t y1 = y0 + (uint32_t)dirty[3];
    if (y1 > height)
        y1 = height;
    uint32_t half = width / 2;
    for (uint32_t y = y0; y < y1; y++) {
        const uint8_t *src = px + (size_t)y * eye * src_bpp;
        uint8_t *row = out->px + (size_t)y * pitch;
        for (uint32_t i = 0; i < 2; i++) {
            uint32_t count = i ? width - half : half;
            uint8_t *dst = row + (i ? (size_t)half * dst_bpp : 0);
            if (i && count == half) {
                memcpy(dst, row, (size_t)count * dst_bpp);
            } else if (eye == count && src_bpp == dst_bpp) {
                memcpy(dst, src, (size_t)count * dst_bpp);
            } else {
                for (uint32_t x = 0; x < count; x++) {
                    uint32_t sx = (uint32_t)(((uint64_t)x * 2 + 1) * eye / ((uint64_t)count * 2));
                    memcpy(dst + (size_t)x * dst_bpp, src + (size_t)sx * src_bpp, dst_bpp);
                }
            }
        }
    }
    dirty[0] = 0;
    dirty[1] = (int32_t)y0;
    dirty[2] = (int32_t)width;
    dirty[3] = (int32_t)(y1 - y0);
    return out->px;
}

static const rl_window_backend g_sdl;
static void pad_rumble(uint32_t player, float low, float high);
static void pad_speaker(float volume);
static rl_pad_output_result pad_output(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes);
static void pad_output_cancel(void);
static void pad_output_focus(bool focus);
static const rl_pad_hw g_pad_hw = { .rumble = pad_rumble, .speaker = pad_speaker, .output = pad_output };
static SDL_ThreadID g_loop;
static Uint32 g_wake_event;
static const char **g_exts;
static SDL_Mutex *g_lock;
static sdl_win *g_wins;

#ifdef RL_DESKTOP_KEEP_AWAKE
static rl_keep_awake g_display_awake;
#ifdef _WIN32
static rl_keep_awake g_system_awake;
static HANDLE g_system_request;

static bool system_awake(bool on) { return rl_win_keep_awake(&g_system_request, on); }
#endif

static bool display_awake(bool on)
{
    if (!on)
        return SDL_EnableScreenSaver();
    if (SDL_DisableScreenSaver())
        return true;
    (void)SDL_EnableScreenSaver();
    return false;
}

static void awake_failure(void)
{
    static bool warned;
    if (!warned) {
        warned = true;
        rl_log(RL_LOG_WARN, "window", "could not update desktop idle protection");
    }
}
#endif

static void awake_update(bool running)
{
#ifdef RL_DESKTOP_KEEP_AWAKE
    bool onscreen = false;
    if (running && rl_app_is_game()) {
        for (const sdl_win *w = g_wins; w; w = w->next) {
            if (w->head.extra)
                continue;
            const char *driver = SDL_GetCurrentVideoDriver();
            onscreen = driver && strcmp(driver, "dummy") && strcmp(driver, "offscreen");
            break;
        }
    }
    bool paused = onscreen && rl_menu_state() != RL_MENU_CLOSED;
    rl_keep_awake_update(&g_display_awake, onscreen, running, paused, display_awake, awake_failure);
#ifdef _WIN32
    rl_keep_awake_tick(&g_system_awake, onscreen, running, paused, GetTickCount64(), system_awake, awake_failure);
#endif
#else
    (void)running;
#endif
}

static void emit_close(rl_window *w)
{
    awake_update(false);
    rl_window_emit(w, RL_WINDOW_CLOSE);
}

static SDL_Gamepad *g_pads[RL_INPUT_PADS];
static rl_input_contact g_contacts[RL_INPUT_PADS][2];
static uint8_t g_contact_id[RL_INPUT_PADS];
typedef struct pad_wanted {
    Uint8 motors[2], led[3], effect[47];
    bool has_motors, has_led;
} pad_wanted;

static pad_wanted g_wanted[RL_INPUT_PADS];
static struct {
    Uint64 renew;
    unsigned player_plus_one;
    bool triggers;
} g_outputs[RL_INPUT_PADS];
static bool g_pad_focus = true;
static bool g_pad_menu;
static uint64_t g_keys[4];
/** @brief Per pad: Minus and the right stick were both down at the last publish (the snapshot chord). */
static bool g_chord[RL_INPUT_PADS];

/** @brief The text entry panel: the window it is shown in, the picture under it and the panel's pixels. */
static struct {
    SDL_Mutex *lock;
    sdl_win *w;
    uint8_t *under;
    uint32_t uw, uh;
    uint8_t *rgb;
    size_t cap;
    bool on;
    bool dirty;
    uint64_t drawn_ns;
} g_te;

/** @brief How often the panel is drawn again for its caret's blink. */
#define TE_BLINK_NS 265000000ull

#ifdef RL_MOBILE
#define TE_TOUCH true
#else
#define TE_TOUCH false
#endif

static void leave(void)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&e);
}

#ifdef __ANDROID__
static void android_menu_settings(void);
#endif

static const rl_touchpad_host g_touch_host = {
#ifdef __ANDROID__
    .haptic = rl_android_haptic,
    .settings = android_menu_settings,
#endif
    .leave = leave,
};

static void on_loop(SDL_MainThreadCallback fn, void *arg);
static void refresh_display_names(void);
static const rl_menu_host g_menu_host;
static bool renderer_open(sdl_win *w);
static bool overlay_upload(sdl_win *w, SDL_Texture **tex, uint32_t *tw, uint32_t *th, const uint8_t *px,
                           uint32_t ow, uint32_t oh, const int32_t dirty[4]);
static const uint8_t *window_pixels(sdl_win *w, uint64_t now_ns, uint32_t *width, uint32_t *height,
                                    int32_t dirty[4], uint32_t vw, uint32_t vh, bool *overlay);

static void sdl_wake(void);

/** @brief Shows the panel's pixels with the window's SDL renderer (loop thread, panel lock held). */
static void te_render(sdl_win *w, uint32_t W, uint32_t H)
{
    if (!w->r)
        return;
    if (!w->te || w->te_w != W || w->te_h != H) {
        if (w->te)
            SDL_DestroyTexture(w->te);
        w->te = SDL_CreateTexture(w->r, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, (int)W, (int)H);
        w->te_w = W;
        w->te_h = H;
        if (!w->te)
            return;
    }
    SDL_UpdateTexture(w->te, NULL, g_te.rgb, (int)(W * 3));
    SDL_SetRenderLogicalPresentation(w->r, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    w->logical = false;
    render_overlay(w, w->te, __atomic_load_n(&w->width, __ATOMIC_RELAXED), H);
    SDL_RenderPresent(w->r);
}

/**
 * @brief Draws the panel: into the window's presenter, or, for a window the SDL renderer draws (the on-screen
 * controller's), with the renderer on the loop thread.
 */
static void te_draw(void)
{
    SDL_LockMutex(g_te.lock);
    sdl_win *w = g_te.w;
    if (g_te.on && w && !w->pres) {
        if (SDL_GetCurrentThreadID() != g_loop) {
            g_te.dirty = true;
            SDL_UnlockMutex(g_te.lock);
            sdl_wake();
            return;
        }
        g_te.dirty = false;
    }
    if (g_te.on && w) {
        uint32_t width = __atomic_load_n(&w->width, __ATOMIC_RELAXED), H = __atomic_load_n(&w->height, __ATOMIC_RELAXED);
        rl_window_stereo mode = stereo_mode(w);
        uint32_t W = overlay_width(mode, width);
        size_t need = (size_t)W * H * 3;
        if (need > g_te.cap) {
            uint8_t *g = realloc(g_te.rgb, need);
            if (g) {
                g_te.rgb = g;
                g_te.cap = need;
            }
        }
        uint64_t now = rl_clock_ns();
        __atomic_store_n(&g_te.drawn_ns, now, __ATOMIC_RELAXED);
        if (W && H && need <= g_te.cap &&
            rl_text_entry_draw(g_te.rgb, W, H, g_te.under, g_te.uw, g_te.uh, TE_TOUCH, now)) {
            if (w->pres) {
                const uint8_t *px = g_te.rgb;
                if (mode != RL_STEREO_OFF && width >= 2) {
                    int32_t dirty[4] = { 0, 0, (int32_t)W, (int32_t)H };
                    px = pack_stereo(&w->text_sbs, px, W, width, H, 3, 3, dirty);
                }
                if (px)
                    rl_present_still(w->pres, px, width, H);
            } else
                te_render(w, W, H);
        }
    }
    SDL_UnlockMutex(g_te.lock);
}

static void te_start_input(void *arg)
{
    sdl_win *w = arg;
    memset(g_keys, 0, sizeof g_keys);
    int32_t f[4];
    uint32_t width = __atomic_load_n(&w->width, __ATOMIC_RELAXED);
    rl_window_stereo mode = stereo_mode(w);
    uint32_t eye = overlay_width(mode, width);
    rl_text_entry_field(eye, __atomic_load_n(&w->height, __ATOMIC_RELAXED), TE_TOUCH, f);
    if (mode != RL_STEREO_OFF && width >= 2) {
        f[0] = (int32_t)((int64_t)f[0] * (width / 2) / eye);
        f[2] = (int32_t)((int64_t)f[2] * (width / 2) / eye);
    }
    float density = SDL_GetWindowPixelDensity(w->w);
    if (density <= 0)
        density = 1;
    SDL_Rect area = { (int)((float)f[0] / density), (int)((float)f[1] / density), (int)((float)f[2] / density),
                      (int)((float)f[3] / density) };
    SDL_SetTextInputArea(w->w, &area, 0);
    SDL_StartTextInput(w->w);
}

static void te_stop_input(void *arg)
{
    sdl_win *w = arg;
    SDL_StopTextInput(w->w);
    memset(g_keys, 0, sizeof g_keys);
}

/**
 * @brief Shows the panel in the first window that has shown a frame, over the picture it shows now: read back from
 * its presenter, or for a window the SDL renderer draws, taken from the next frame it gets.
 */
static bool te_show(void)
{
    SDL_LockMutex(g_lock);
    sdl_win *w = g_wins;
    while (w && !w->pres && !w->r)
        w = w->next;
    SDL_UnlockMutex(g_lock);
    if (!w)
        return false;
    uint32_t uw = 0, uh = 0;
    uint8_t *under = NULL;
    if (w->pres) {
        rl_present_stats st;
        rl_present_stats_get(w->pres, &st);
        if (st.presented)
            under = rl_present_snapshot(w->pres, 1000, &uw, &uh);
    }
    SDL_LockMutex(g_te.lock);
    free(g_te.under);
    g_te.under = under;
    g_te.uw = uw;
    g_te.uh = uh;
    g_te.w = w;
    g_te.on = true;
    SDL_UnlockMutex(g_te.lock);
    on_loop(te_start_input, w);
    te_draw();
    return true;
}

static void te_hide(void)
{
    SDL_LockMutex(g_te.lock);
    sdl_win *w = g_te.w;
    g_te.on = false;
    g_te.w = NULL;
    free(g_te.under);
    g_te.under = NULL;
    SDL_UnlockMutex(g_te.lock);
    if (!w)
        return;
    if (w->pres)
        rl_present_still(w->pres, NULL, 0, 0);
    on_loop(te_stop_input, w);
}

static const rl_text_entry_host g_te_host = { te_show, te_hide, te_draw };

/** @brief While the panel is open, takes the events it uses and keeps keys, buttons and touches from the guest. */
static bool te_event(const SDL_Event *e)
{
    if (!rl_text_entry_active())
        return false;
    switch (e->type) {
    case SDL_EVENT_TEXT_INPUT:
        rl_text_entry_input(e->text.text);
        return true;
    case SDL_EVENT_KEY_DOWN: {
        int k = -1;
        switch (e->key.key) {
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            k = RL_TEXT_ENTRY_KEY_CONFIRM;
            break;
        case SDLK_ESCAPE:
        case SDLK_AC_BACK:
            k = RL_TEXT_ENTRY_KEY_CANCEL;
            break;
        case SDLK_BACKSPACE:
            k = RL_TEXT_ENTRY_KEY_BACKSPACE;
            break;
        case SDLK_DELETE:
            k = RL_TEXT_ENTRY_KEY_DELETE;
            break;
        case SDLK_LEFT:
            k = RL_TEXT_ENTRY_KEY_LEFT;
            break;
        case SDLK_RIGHT:
            k = RL_TEXT_ENTRY_KEY_RIGHT;
            break;
        case SDLK_HOME:
            k = RL_TEXT_ENTRY_KEY_HOME;
            break;
        case SDLK_END:
            k = RL_TEXT_ENTRY_KEY_END;
            break;
        default:
            break;
        }
        if (k >= 0)
            rl_text_entry_key(k);
        return true;
    }
    case SDL_EVENT_KEY_UP:
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_START)
            rl_text_entry_key(RL_TEXT_ENTRY_KEY_CONFIRM);
        else if (e->gbutton.button == SDL_GAMEPAD_BUTTON_BACK)
            rl_text_entry_key(RL_TEXT_ENTRY_KEY_CANCEL);
        return true;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        SDL_LockMutex(g_te.lock);
        sdl_win *w = g_te.w;
        uint32_t W = w ? __atomic_load_n(&w->width, __ATOMIC_RELAXED) : 0;
        uint32_t H = w ? __atomic_load_n(&w->height, __ATOMIC_RELAXED) : 0;
        float density = w ? SDL_GetWindowPixelDensity(w->w) : 1;
        SDL_UnlockMutex(g_te.lock);
        float x, y;
        if (e->type == SDL_EVENT_FINGER_DOWN) {
            x = e->tfinger.x * (float)W;
            y = e->tfinger.y * (float)H;
        } else {
            x = e->button.x * (density > 0 ? density : 1);
            y = e->button.y * (density > 0 ? density : 1);
        }
        if (W && H)
            rl_text_entry_tap(overlay_x(w, W, x), y, overlay_width(stereo_mode(w), W), H, TE_TOUCH);
        return true;
    }
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        return true;
    default:
        return false;
    }
}

/** @brief The compile screen's blocking card shown as the window's picture, and the buffers its drawing uses. */
static struct {
    bool still;
    uint8_t *comp;
    size_t comp_cap;
    uint8_t *fps;
    size_t fps_cap;
    const uint8_t *fps_base;
} g_wu;

/** @brief The first window of the program's own display that has a presenter: where the compile screen shows. */
static sdl_win *wu_window(void)
{
    SDL_LockMutex(g_lock);
    sdl_win *w = g_wins;
    while (w && (w->head.extra || (!w->pres && (stereo_mode(w) == RL_STEREO_OFF ||
                 (g_exts && !__atomic_load_n(&w->pres_unavailable, __ATOMIC_ACQUIRE))))))
        w = w->next;
    SDL_UnlockMutex(g_lock);
    return w;
}

/** @brief The compile screen takes the window's whole picture (on) or gives it back. */
static void wu_base(bool on)
{
    __atomic_store_n(&g_wu.still, on, __ATOMIC_RELEASE);
    if (!on) {
        sdl_win *w = wu_window();
        if (w && w->pres)
            rl_present_still(w->pres, NULL, 0, 0);
    }
    sdl_wake();
}

/** @brief The player chose Quit on the compile screen: end the program as a window close would. */
static void wu_quit(void)
{
    emit_close(NULL);
}

static void wu_wake(void) { sdl_wake(); }

static const rl_warmup_host g_wu_host = { wu_base, wu_quit, wu_wake };

/**
 * @brief RELIFT_WARM_SHOTS=<folder>:<seconds>,<seconds>...: writes the window as the presenter shows it (the compile
 * screen included) to <folder>/shot-<seconds>.png at those seconds after the loop starts; for checking the screen on
 * a host without a screenshot tool.
 */
static void wu_shots(void)
{
    static bool parsed, done;
    static char dir[1024];
    static uint32_t secs[16], n, taken;
    static uint64_t t0;
    if (done)
        return;
    if (!parsed) {
        parsed = true;
        t0 = rl_clock_ns();
        const char *e = getenv("RELIFT_WARM_SHOTS");
        const char *colon = e ? strrchr(e, ':') : NULL;
        if (!colon || colon == e || (size_t)(colon - e) >= sizeof dir) {
            done = true;
            return;
        }
        memcpy(dir, e, (size_t)(colon - e));
        for (const char *p = colon + 1; *p && n < 16; n++) {
            secs[n] = (uint32_t)strtoul(p, (char **)&p, 10);
            if (*p == ',')
                p++;
        }
    }
    if (taken >= n) {
        done = true;
        return;
    }
    if ((rl_clock_ns() - t0) / 1000000000ull < secs[taken])
        return;
    sdl_win *w = wu_window();
    uint32_t sw = 0, sh = 0;
    uint8_t *img = w && w->pres ? rl_present_snapshot(w->pres, 1500, &sw, &sh) : NULL;
    char path[1200];
    snprintf(path, sizeof path, "%s/shot-%02u.png", dir, secs[taken]);
    taken++;
    if (!img)
        return;
    SDL_Surface *surf = SDL_CreateSurfaceFrom((int)sw, (int)sh, SDL_PIXELFORMAT_RGBA32, img, (int)(sw * 4));
    if (surf) {
        SDL_SavePNG(surf, path);
        SDL_DestroySurface(surf);
    }
    free(img);
}

/** @brief Draws the blocking card into the window's presenter when it changed (loop thread). */
static void wu_draw(void)
{
    if (!__atomic_load_n(&g_wu.still, __ATOMIC_ACQUIRE))
        return;
    sdl_win *w = wu_window();
    if (!w)
        return;
    uint32_t W = __atomic_load_n(&w->width, __ATOMIC_RELAXED), H = __atomic_load_n(&w->height, __ATOMIC_RELAXED);
    rl_window_stereo mode = stereo_mode(w);
    if (mode == RL_STEREO_OFF || W < 2) {
        if (w->pres)
            rl_present_warmup(w->pres, W, H);
    } else if (H) {
        uint32_t eye = overlay_width(mode, W), ow, oh;
        int32_t dirty[4];
        rl_warmup_view(eye, H);
        const uint8_t *px = rl_warmup_pixels(rl_clock_ns(), &ow, &oh, dirty);
        if (px && ow == eye && oh == H) {
            if (w->pres) {
                px = pack_stereo(&w->warmup_sbs, px, eye, W, H, 4, 3, dirty);
                if (px && dirty[2] > 0 && dirty[3] > 0)
                    rl_present_still(w->pres, px, W, H);
            } else if (renderer_open(w) && overlay_upload(w, &w->warmup, &w->warmup_w, &w->warmup_h, px, ow, oh, dirty)) {
                SDL_SetRenderLogicalPresentation(w->r, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
                w->logical = false;
                SDL_SetRenderDrawColor(w->r, 0, 0, 0, 255);
                SDL_RenderClear(w->r);
                render_overlay(w, w->warmup, W, H);
                SDL_RenderPresent(w->r);
            }
        }
    }
    if (w->pres && !__atomic_load_n(&g_wu.still, __ATOMIC_ACQUIRE))
        rl_present_still(w->pres, NULL, 0, 0);
}

/**
 * @brief While the compile screen is up: the keys and taps it uses go to it, and the blocking card keeps all input
 * from the guest. True when the event is taken.
 */
static bool wu_event(const SDL_Event *e)
{
    if (!rl_warmup_active())
        return false;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: {
        int k = -1;
        switch (e->key.key) {
        case SDLK_ESCAPE:
        case SDLK_AC_BACK:
            k = RL_WARMUP_KEY_ESCAPE;
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            k = RL_WARMUP_KEY_ENTER;
            break;
        default:
            break;
        }
        if (k >= 0 && rl_warmup_key(k))
            return true;
        return rl_warmup_blocking();
    }
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        return rl_warmup_blocking();
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        sdl_win *w = wu_window();
        if (!w)
            return false;
        uint32_t W = __atomic_load_n(&w->width, __ATOMIC_RELAXED), H = __atomic_load_n(&w->height, __ATOMIC_RELAXED);
        float density = SDL_GetWindowPixelDensity(w->w);
        float x, y;
        if (e->type == SDL_EVENT_FINGER_DOWN) {
            x = e->tfinger.x * (float)W;
            y = e->tfinger.y * (float)H;
        } else {
            x = e->button.x * (density > 0 ? density : 1);
            y = e->button.y * (density > 0 ? density : 1);
        }
        if (rl_warmup_tap(overlay_x(w, W, x), y))
            return true;
        return rl_warmup_blocking();
    }
    default:
        return false;
    }
}

/**
 * @brief Under RenderDoc on Linux, asks SDL for its X11 driver: RenderDoc's Vulkan layer hides
 * VK_KHR_wayland_surface, so a Wayland window gets no swapchain and every frame is copied through host memory. The
 * layer is on when ENABLE_VULKAN_RENDERDOC_CAPTURE is 1 (its enable variable) or when RenderDoc's library is
 * already in the process (renderdoccmd and qrenderdoc inject it). A user's own SDL_VIDEO_DRIVER wins.
 */
static void prefer_x11_under_renderdoc(void)
{
#if defined(__linux__) && !defined(__ANDROID__)
    static const char *const rd[] = { "librenderdoc.so", NULL };
    const char *layer = getenv("ENABLE_VULKAN_RENDERDOC_CAPTURE");
    const char *display = getenv("DISPLAY");
    if (getenv("SDL_VIDEO_DRIVER") || !display || !*display)
        return;
    if ((layer && strcmp(layer, "1") == 0) || rl_hostlib_loaded(rd)) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
        rl_log(RL_LOG_INFO, "window", "RenderDoc's layer is on: using X11 (%s), as the layer has no Wayland surfaces",
               display);
    }
#endif
}

#ifndef RL_MOBILE
static SDL_DisplayID fullscreen_display(void)
{
    char pick[128] = "";
    rl_setting_text("video.fullscreen_display", RL_SOURCE_ENV, pick, sizeof pick);
    if (!*pick)
        return 0;
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n);
    SDL_DisplayID target = 0;
    SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    for (int i = 0; ids && i < n; i++) {
        const char *name = SDL_GetDisplayName(ids[i]);
        if (name && !strcmp(name, pick) && (!target || ids[i] == primary))
            target = ids[i];
    }
    SDL_free(ids);
    return target;
}

static void fullscreen_on(SDL_Window *sw, bool want)
{
    bool now = (SDL_GetWindowFlags(sw) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_DisplayID target = want ? fullscreen_display() : 0;
    if (target && target != SDL_GetDisplayForWindow(sw)) {
        if (now && !SDL_SetWindowFullscreen(sw, false)) {
            rl_log(RL_LOG_WARN, "window", "SDL could not leave fullscreen: %s", SDL_GetError());
            return;
        }
        if (now)
            SDL_SyncWindow(sw);
        now = false;
        if (!SDL_SetWindowPosition(sw, SDL_WINDOWPOS_CENTERED_DISPLAY(target), SDL_WINDOWPOS_CENTERED_DISPLAY(target)))
            rl_log(RL_LOG_WARN, "window", "SDL could not move fullscreen to the selected monitor: %s", SDL_GetError());
        else
            SDL_SyncWindow(sw);
    }
    if (want != now && !SDL_SetWindowFullscreen(sw, want))
        rl_log(RL_LOG_WARN, "window", "SDL could not change fullscreen: %s", SDL_GetError());
    else if (want != now)
        rl_log(RL_LOG_INFO, "window", "fullscreen %s", want ? "on" : "off");
}

/** @brief Applies video.fullscreen to the game's window (loop thread). */
static void apply_fullscreen(void *arg)
{
    (void)arg;
    SDL_LockMutex(g_lock);
    sdl_win *w = g_wins;
    while (w && w->next)
        w = w->next;
    SDL_Window *sw = w ? w->w : NULL;
    SDL_UnlockMutex(g_lock);
    if (!sw)
        return;
    fullscreen_on(sw, rl_setting_bool("video.fullscreen"));
}

/** @brief Settings the window follows while it runs. */
static void window_setting(void *user, const char *key)
{
    (void)user;
    if (!strcmp(key, "video.fullscreen") || !strcmp(key, "video.fullscreen_display"))
        SDL_RunOnMainThread(apply_fullscreen, NULL, false);
}
#endif

/** @brief Use the exact notice location picked by each package producer, never the working directory. */
static void menu_notices(void)
{
#ifdef __ANDROID__
    size_t n = 0;
    void *data = SDL_LoadFile("licenses/runtime-NOTICES", &n);
    if (!data) /* allow an APK produced before the common packager landed */
        data = SDL_LoadFile("licenses/runtime-NOTICES.txt", &n);
    rl_menu_set_notices(data, n);
    SDL_free(data);
#else
    char exe[4096], path[4096];
    if (!rl_exe_path(exe, sizeof exe))
        return;
    char *base = strrchr(exe, '/');
    if (!base)
        return;
    const char *slug = base + 1;
    *base = 0;
    int n;
#if defined(__APPLE__) && TARGET_OS_IPHONE
    n = snprintf(path, sizeof path, "%s/Relift.Licenses/runtime-NOTICES", exe);
#elif defined(__APPLE__)
    n = snprintf(path, sizeof path, "%s/../Resources/licenses/runtime-NOTICES", exe);
    if (n >= 0 && (size_t)n < sizeof path && rl_menu_load_notices(path))
        return;
    n = snprintf(path, sizeof path, "%s/licenses/runtime-NOTICES", exe);
#elif defined(__linux__)
    /* AppImage stores the program as usr/bin/<slug> and the notices under usr/share/licenses/<slug>. */
    n = snprintf(path, sizeof path, "%s/../share/licenses/%s/runtime-NOTICES", exe, slug);
    if (n >= 0 && (size_t)n < sizeof path && rl_menu_load_notices(path))
        return;
    n = snprintf(path, sizeof path, "%s/licenses/runtime-NOTICES", exe);
#else
    n = snprintf(path, sizeof path, "%s/licenses/runtime-NOTICES", exe);
#endif
    (void)slug;
    if (n >= 0 && (size_t)n < sizeof path)
        rl_menu_load_notices(path);
#endif
}

static int sdl_init(void)
{
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    prefer_x11_under_renderdoc();
#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    /* SDL's Android wait re-pushes the poll sentinel on every pump, and each push wakes the wait at once: with
     * sentinels on, sdl_run would spin a core. */
    SDL_SetHint(SDL_HINT_POLL_SENTINEL, "0");
#endif
#ifdef RL_MOBILE
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
    rl_touchpad_set_host(&g_touch_host);
    rl_menu_set_host(&g_menu_host);
    menu_notices();
#ifdef __ANDROID__
    {
        static char data_line[256];
        static rl_menu_extra extras[2] = {
            { .page = "Storage", .order = 20, .id = "game_data", .title = "Game data" },
            { .page = "On-screen controller", .order = 50, .id = "touch_pad", .title = "Edit layout",
              .sub = "Move and resize the buttons" },
        };
        /* the game data row, when the game has data to import (the Java side says how it stands) */
        rl_android_call_str("reliftDataLine", data_line, sizeof data_line);
        extras[0].sub = data_line;
        if (*data_line)
            rl_menu_set_extras(extras, 2);
        else
            rl_menu_set_extras(extras + 1, 1);
    }
#endif
#ifdef RL_MOBILE
    rl_menu_set_host_kind(
#ifdef __ANDROID__
        RL_HOST_ANDROID,
#else
        RL_HOST_IOS,
#endif
        false);
#else
    rl_menu_set_host_kind(RL_HOST_DESKTOP, true);
#endif
    rl_menu_set_dark(SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT);
#ifndef RL_MOBILE
    rl_settings_watch(window_setting, NULL);
#endif
    rl_text_entry_set_host(&g_te_host);
    rl_warmup_set_host(&g_wu_host);
    /* SDL's video init and SDL_Vulkan_LoadLibrary (which enumerates instance extensions) load the GPU driver, and
     * the driver reads its cache variables once, at load: set them first, not at the first instance. */
    rl_driver_cache_setup();
#ifdef RL_DESKTOP_KEEP_AWAKE
    SDL_SetHintWithPriority(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1", SDL_HINT_OVERRIDE);
#endif
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        rl_log(RL_LOG_INFO, "window", "SDL video init failed: %s", SDL_GetError());
        return -1;
    }
    g_loop = SDL_GetCurrentThreadID();
    refresh_display_names();
    rl_warmup_set_dark(SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT);
#ifndef RL_MOBILE
    rl_warmup_set_keyboard(true);
#endif
    g_lock = SDL_CreateMutex();
    g_wake_event = SDL_RegisterEvents(1);
    g_te.lock = SDL_CreateMutex();
    if (!g_lock || !g_wake_event || !g_te.lock) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
        return -1;
    }
    rl_pad_hw_set(&g_pad_hw);
    (void)rl_at_runtime_finish(pad_output_cancel);
#if defined(__APPLE__) && TARGET_OS_IPHONE && !defined(RL_VULKAN_LINKED)
    rl_log(RL_LOG_INFO, "window", "SDL %s video driver, no Vulkan", SDL_GetCurrentVideoDriver());
    return 0;
#endif
    if (!SDL_Vulkan_LoadLibrary(getenv("RELIFT_VULKAN_LIBRARY"))) {
        rl_log(RL_LOG_WARN, "window",
               "SDL could not load Vulkan: %s. The window gets no swapchain: frames go through host memory, many "
               "times slower",
               SDL_GetError());
        return 0;
    }
    Uint32 n = 0;
    const char *const *e = SDL_Vulkan_GetInstanceExtensions(&n);
    g_exts = calloc(n + 1, sizeof *g_exts);
    if (!g_exts)
        rl_stop("sdl", "cannot allocate the Vulkan instance extension list");
    for (Uint32 i = 0; e && i < n; i++)
        g_exts[i] = e[i];
    rl_log(RL_LOG_INFO, "window", "SDL %s video driver", SDL_GetCurrentVideoDriver());
    return 0;
}

static sdl_win *find(SDL_WindowID id)
{
    SDL_LockMutex(g_lock);
    sdl_win *w = g_wins;
    while (w && w->id != id)
        w = w->next;
    SDL_UnlockMutex(g_lock);
    return w;
}

static void menu_view(sdl_win *w, uint32_t width, uint32_t height, float scale)
{
    if (w->head.extra)
        return;
    width = overlay_width(stereo_mode(w), width);
#ifdef RL_MOBILE
    rl_menu_view(width, height, scale / 2.625f < 0.5f ? 0.5f : scale / 2.625f);
#else
    (void)scale;
    rl_menu_view(width, height, 0);
#endif
}

static void pixel_size(sdl_win *w)
{
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(w->w, &pw, &ph);
    __atomic_store_n(&w->width, (uint32_t)(pw > 0 ? pw : 0), __ATOMIC_RELAXED);
    __atomic_store_n(&w->height, (uint32_t)(ph > 0 ? ph : 0), __ATOMIC_RELAXED);
    float density = SDL_GetWindowPixelDensity(w->w), scale = SDL_GetWindowDisplayScale(w->w);
    if (density <= 0)
        density = 1;
    if (scale <= 0)
        scale = density;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(w->w, &ww, &wh);
    SDL_Rect safe = { 0, 0, ww, wh };
    int32_t in[4] = { 0, 0, 0, 0 };
    if (SDL_GetWindowSafeArea(w->w, &safe)) {
        in[0] = (int32_t)((float)safe.x * density);
        in[1] = (int32_t)((float)safe.y * density);
        in[2] = (int32_t)((float)(ww - safe.x - safe.w) * density);
        in[3] = (int32_t)((float)(wh - safe.y - safe.h) * density);
    }
    rl_touchpad_view((uint32_t)(pw > 0 ? pw : 0), (uint32_t)(ph > 0 ? ph : 0), scale, in);
    menu_view(w, (uint32_t)(pw > 0 ? pw : 0), (uint32_t)(ph > 0 ? ph : 0), scale);
    const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w->w));
    float md = mode && mode->pixel_density > 0 ? mode->pixel_density : 1;
    __atomic_store_n(&w->screen_w, mode && mode->w > 0 ? (uint32_t)((float)mode->w * md) : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&w->screen_h, mode && mode->h > 0 ? (uint32_t)((float)mode->h * md) : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&w->screen_mhz, mode && mode->refresh_rate > 0 ? (uint32_t)(mode->refresh_rate * 1000.0f) : 0,
                     __ATOMIC_RELAXED);
}

static uint32_t pad_count(void)
{
    uint32_t n = 0;
    for (int i = 0; i < RL_INPUT_PADS; i++)
        n += g_pads[i] != NULL;
    return n;
}

/** @brief The window that holds the mouse (relative mode), and the motion since the last publish. */
static sdl_win *g_grab;
static float g_motion_x, g_motion_y;
#ifndef RL_MOBILE
static float g_carry_x, g_carry_y;
#endif
/** @brief The generic vertical wheel keeps its fractional notches. */
static float g_wheel;
/** @brief Native HID keeps separate counts and hides capture/release buttons until physical release. */
static struct native_mouse {
    bool active;
    uint64_t generation;
    float dx, dy, wheel_x, wheel_y;
    SDL_MouseButtonFlags suppressed;
} g_hid_mouse;

static bool mouse_hid_sync(void)
{
    uint64_t generation;
    bool active = rl_mouse_hid_requested(&generation);
    if (g_hid_mouse.active != active)
        g_hid_mouse.suppressed = 0;
    if (g_hid_mouse.generation != generation) {
        g_hid_mouse.dx = g_hid_mouse.dy = g_hid_mouse.wheel_x = g_hid_mouse.wheel_y = 0;
        g_hid_mouse.generation = generation;
    }
    g_hid_mouse.active = active;
    return active;
}

static uint32_t pointer_buttons(SDL_MouseButtonFlags mb)
{
    return ((mb & SDL_BUTTON_LMASK) ? 1u << RL_PTR_LEFT : 0) | ((mb & SDL_BUTTON_RMASK) ? 1u << RL_PTR_RIGHT : 0) |
           ((mb & SDL_BUTTON_MMASK) ? 1u << RL_PTR_MIDDLE : 0) | ((mb & SDL_BUTTON_X1MASK) ? 1u << RL_PTR_BACK : 0) |
           ((mb & SDL_BUTTON_X2MASK) ? 1u << RL_PTR_FORWARD : 0);
}

/* Compare in double: INT32_MAX rounds up to an unrepresentable count in float. */
static int32_t mouse_count(double v)
{
    if (v != v)
        return 0;
    return v >= INT32_MAX ? INT32_MAX : v <= INT32_MIN ? INT32_MIN : (int32_t)v;
}

static int32_t mouse_counts_take(float *pending)
{
    double v = *pending;
    int32_t whole = mouse_count(v);
    /* Keep only a fraction, never overflow or a NaN to replay on later publishes. */
    *pending = v >= INT32_MIN && v <= INT32_MAX ? (float)(v - whole) : 0;
    return whole;
}

static void mouse_release(void)
{
    if (g_grab) {
        if (mouse_hid_sync()) {
            g_hid_mouse.suppressed |= SDL_GetMouseState(NULL, NULL);
            g_hid_mouse.dx = g_hid_mouse.dy = g_hid_mouse.wheel_x = g_hid_mouse.wheel_y = 0;
        }
        SDL_SetWindowRelativeMouseMode(g_grab->w, false);
    }
    g_grab = NULL;
    rl_mouse_set_captured(false);
}

static void window_event(const SDL_Event *e)
{
    sdl_win *w = find(e->window.windowID);
    if (!w)
        return;
    switch (e->type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (w->head.extra)
            __atomic_store_n(&w->head.close_requested, true, __ATOMIC_RELEASE);
        else
            emit_close(&w->head);
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        if (!w->head.extra)
            pad_output_focus(true);
        rl_audio_set_focus(true);
        rl_window_emit(&w->head, RL_WINDOW_FOCUS_GAINED);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (g_grab == w)
            mouse_release();
        if (!w->head.extra)
            pad_output_focus(false);
        rl_audio_set_focus(false);
        rl_window_emit(&w->head, RL_WINDOW_FOCUS_LOST);
        break;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
#ifndef __ANDROID__
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
#endif
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        pixel_size(w);
#ifdef __ANDROID__
        rl_present_window_changed(&w->head, -1);
#else
        rl_present_window_resized(&w->head);
#endif
        rl_window_emit(&w->head, RL_WINDOW_RESIZED);
        break;
    default:
        break;
    }
}

/** @brief The motors of player's pad (rl_pad_hw): 0 to 1 each, the heavy one on the low band. */
static void pad_rumble(uint32_t player, float low, float high)
{
    if (player >= RL_INPUT_PADS || !g_pads[player])
        return;
    Uint16 l = (Uint16)(low * 65535.0f), h = (Uint16)(high * 65535.0f);
    SDL_RumbleGamepad(g_pads[player], l, h, 250);
}

/**
 * @brief Routes the sound of the first pad with a speaker to it, at volume 0 to 1 (0: back to the headphone jack, speaker
 * off). The pad is told through SDL's raw effect packet, whose layout is the pad's USB output report from its second
 * byte (the enable flags, the motors, the headphone and speaker volumes, the audio path), as the public descriptions
 * of that report give it. Pads of another make are left alone.
 */
static void pad_speaker(float volume)
{
    for (int i = 0; i < RL_INPUT_PADS; i++) {
        if (!g_pads[i] || SDL_GetGamepadType(g_pads[i]) != SDL_GAMEPAD_TYPE_PS5)
            continue;
        Uint8 fx[47];
        SDL_memset(fx, 0, sizeof fx);
        fx[0] = 0x20 | 0x80;
        fx[5] = (Uint8)(volume * 100.0f);
        fx[7] = volume > 0.0f ? 0x30 : 0x00;
        if (!SDL_SendGamepadEffect(g_pads[i], fx, (int)sizeof fx))
            rl_log(RL_LOG_WARN, "pad audio", "the pad did not take the speaker packet: %s", SDL_GetError());
        return;
    }
}

/** @brief PS5 HID payload: flag bits 2/3 select the right/left 11-byte records.
 * SDL ee578c013d20f275fdf14d51dd5d23b2a9b31b53 gives offsets 10/21;
 * duaLib at 03bad1bea2a36561b520846776f2a07ced6773e0 gives flags and Off 0x05.
 */
static void stop_rumble_locked(unsigned slot)
{
    if (g_pads[slot] && g_outputs[slot].renew)
        SDL_RumbleGamepad(g_pads[slot], 0, 0, 0);
    g_outputs[slot].renew = 0;
}

static void suspend_outputs_locked(unsigned slot)
{
    const Uint8 reset[47] = { [0] = 0x0c, [10] = 0x05, [21] = 0x05 };
    stop_rumble_locked(slot);
    if (g_pads[slot] && g_outputs[slot].triggers && SDL_SendGamepadEffect(g_pads[slot], reset, sizeof reset))
        g_outputs[slot].triggers = false;
}

static rl_pad_output_result send_output_locked(unsigned slot, rl_pad_output_kind kind, const pad_wanted *wanted)
{
    SDL_Gamepad *pad = g_pads[slot];
    const SDL_PropertiesID caps = SDL_GetGamepadProperties(pad);
    if (kind == RL_PAD_OUTPUT_RUMBLE && SDL_GetBooleanProperty(caps, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)) {
        const Uint16 low = wanted->motors[0] * 257u, high = wanted->motors[1] * 257u;
        const bool active = (low || high) && !g_pad_menu;
        if (!SDL_RumbleGamepad(pad, active ? low : 0, active ? high : 0, active ? 250 : 0))
            return RL_PAD_OUTPUT_FAILED;
        g_outputs[slot].renew = active ? SDL_GetTicks() + 100 : 0;
        return RL_PAD_OUTPUT_ACCEPTED;
    }
    if (kind == RL_PAD_OUTPUT_LED && SDL_GetBooleanProperty(caps, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false))
        return SDL_SetGamepadLED(pad, wanted->led[0], wanted->led[1], wanted->led[2]) ? RL_PAD_OUTPUT_ACCEPTED : RL_PAD_OUTPUT_FAILED;
    if (kind == RL_PAD_OUTPUT_EFFECT && SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5) {
        if (!SDL_SendGamepadEffect(pad, wanted->effect, sizeof wanted->effect))
            return RL_PAD_OUTPUT_FAILED;
        g_outputs[slot].triggers = true;
        return RL_PAD_OUTPUT_ACCEPTED;
    }
    return RL_PAD_OUTPUT_UNSUPPORTED;
}

static void replay_outputs_locked(unsigned slot, const pad_wanted *wanted)
{
    if (!g_pad_focus)
        return;
    if (wanted->has_motors)
        send_output_locked(slot, RL_PAD_OUTPUT_RUMBLE, wanted);
    if (wanted->has_led)
        send_output_locked(slot, RL_PAD_OUTPUT_LED, wanted);
    if (wanted->effect[0])
        send_output_locked(slot, RL_PAD_OUTPUT_EFFECT, wanted);
}

static void assign_outputs_locked(void)
{
    unsigned player = 0;
    for (unsigned i = 0; i < RL_INPUT_PADS; ++i) {
        if (!g_pads[i] || !SDL_GamepadConnected(g_pads[i]))
            continue;
        if (g_outputs[i].player_plus_one != player + 1) {
            suspend_outputs_locked(i);
            g_outputs[i].player_plus_one = player + 1;
            replay_outputs_locked(i, &g_wanted[player]);
        }
        ++player;
    }
}

static void pad_output_cancel(void)
{
    if (!SDL_WasInit(SDL_INIT_GAMEPAD))
        return;
    SDL_LockJoysticks();
    SDL_zeroa(g_wanted);
    for (unsigned i = 0; i < RL_INPUT_PADS; ++i)
        suspend_outputs_locked(i);
    SDL_UnlockJoysticks();
}

static void pad_output_focus(bool focus)
{
    const bool menu = rl_menu_state() != RL_MENU_CLOSED;
    SDL_LockJoysticks();
    if (g_pad_focus != focus) {
        g_pad_focus = focus;
        g_pad_menu = menu;
        for (unsigned i = 0; i < RL_INPUT_PADS; ++i) {
            if (!g_pads[i] || !g_outputs[i].player_plus_one)
                continue;
            if (focus && SDL_GamepadConnected(g_pads[i]))
                replay_outputs_locked(i, &g_wanted[g_outputs[i].player_plus_one - 1]);
            else
                suspend_outputs_locked(i);
        }
    }
    SDL_UnlockJoysticks();
}

static void pad_output_tick(void)
{
    const Uint64 now = SDL_GetTicks();
    const bool menu = rl_menu_state() != RL_MENU_CLOSED;
    SDL_LockJoysticks();
    const bool menu_changed = g_pad_menu != menu;
    g_pad_menu = menu;
    for (unsigned i = 0; i < RL_INPUT_PADS; ++i) {
        if (!g_pad_focus || !g_pads[i] || !g_outputs[i].player_plus_one)
            continue;
        if (menu) {
            stop_rumble_locked(i);
            continue;
        }
        const pad_wanted *wanted = &g_wanted[g_outputs[i].player_plus_one - 1];
        const Uint64 renew = g_outputs[i].renew;
        if (wanted->has_motors && (menu_changed || (renew && now >= renew)))
            if (send_output_locked(i, RL_PAD_OUTPUT_RUMBLE, wanted) != RL_PAD_OUTPUT_ACCEPTED)
                g_outputs[i].renew = 0;
    }
    SDL_UnlockJoysticks();
}

static rl_pad_output_result pad_output(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes)
{
    if (kind == RL_PAD_OUTPUT_CLEAR) {
        pad_output_cancel();
        return RL_PAD_OUTPUT_ACCEPTED;
    }
    if (player >= RL_INPUT_PADS || !value)
        return RL_PAD_OUTPUT_UNSUPPORTED;
    SDL_LockJoysticks();
    pad_wanted *wanted = &g_wanted[player];
    if (kind == RL_PAD_OUTPUT_RUMBLE && bytes == sizeof wanted->motors) {
        SDL_memcpy(wanted->motors, value, bytes);
        wanted->has_motors = true;
    } else if (kind == RL_PAD_OUTPUT_LED && bytes == sizeof wanted->led) {
        SDL_memcpy(wanted->led, value, bytes);
        wanted->has_led = true;
    } else if (kind == RL_PAD_OUTPUT_EFFECT && bytes == sizeof wanted->effect && (value[0] & 0x0c) && !(value[0] & ~0x0c)) {
        wanted->effect[0] |= value[0];
        if (value[0] & 0x04)
            SDL_memcpy(wanted->effect + 10, value + 10, 11);
        if (value[0] & 0x08)
            SDL_memcpy(wanted->effect + 21, value + 21, 11);
    } else {
        SDL_UnlockJoysticks();
        return RL_PAD_OUTPUT_UNSUPPORTED;
    }
    rl_pad_output_result result = g_pad_focus ? RL_PAD_OUTPUT_NO_DEVICE : RL_PAD_OUTPUT_ACCEPTED;
    if (g_pad_focus)
        for (unsigned i = 0; i < RL_INPUT_PADS; ++i)
            if (g_pads[i] && SDL_GamepadConnected(g_pads[i]) && g_outputs[i].player_plus_one == player + 1) {
                result = send_output_locked(i, kind, wanted);
                break;
            }
    SDL_UnlockJoysticks();
    return result;
}

static void pad_event_locked(const SDL_Event *e)
{
    char name[128] = "";
    if (e->type == SDL_EVENT_GAMEPAD_ADDED) {
        for (int i = 0; i < RL_INPUT_PADS; i++)
            if (!g_pads[i]) {
                g_pads[i] = SDL_OpenGamepad(e->gdevice.which);
                if (!g_pads[i])
                    return;
                const char *n = SDL_GetGamepadName(g_pads[i]);
                SDL_strlcpy(name, n ? n : "", sizeof name);
                assign_outputs_locked();
                rl_touchpad_gamepad(true, name, pad_count());
                return;
            }
        return;
    }
    for (int i = 0; i < RL_INPUT_PADS; i++)
        if (g_pads[i] && SDL_GetGamepadID(g_pads[i]) == e->gdevice.which) {
            const char *n = SDL_GetGamepadName(g_pads[i]);
            SDL_strlcpy(name, n ? n : "", sizeof name);
            suspend_outputs_locked((unsigned)i);
            SDL_zero(g_outputs[i]);
            memset(g_contacts[i], 0, sizeof g_contacts[i]);
            SDL_CloseGamepad(g_pads[i]);
            g_pads[i] = NULL;
            assign_outputs_locked();
            rl_touchpad_gamepad(false, name, pad_count());
        }
}

static void pad_event(const SDL_Event *e)
{
    SDL_LockJoysticks();
    pad_event_locked(e);
    SDL_UnlockJoysticks();
}

static void finger_event(const SDL_Event *e)
{
    sdl_win *w = find(e->tfinger.windowID);
    if (!w)
        w = g_wins;
    if (!w)
        return;
    int phase = e->type == SDL_EVENT_FINGER_DOWN     ? RL_TOUCHPAD_DOWN
                : e->type == SDL_EVENT_FINGER_MOTION ? RL_TOUCHPAD_MOVE
                : e->type == SDL_EVENT_FINGER_UP     ? RL_TOUCHPAD_UP
                                                     : RL_TOUCHPAD_CANCEL;
    float x = e->tfinger.x * (float)__atomic_load_n(&w->width, __ATOMIC_RELAXED);
    float y = e->tfinger.y * (float)__atomic_load_n(&w->height, __ATOMIC_RELAXED);
    rl_touchpad_finger((uint64_t)e->tfinger.fingerID, phase, x, y);
}

/** @brief Where a point lies against a window's picture (picture_point). */
enum { PICTURE_UNKNOWN, PICTURE_OUTSIDE, PICTURE_INSIDE };

/**
 * @brief Maps (x, y), in w's window coordinates as SDL reports the mouse, to the picture w shows: u and v from 0 to 1
 * across it ((0, 0) its top left corner) and its size in its own pixels. PICTURE_UNKNOWN (zeroes) when w has shown
 * no picture, PICTURE_OUTSIDE when the point lies off it (in the letterbox bars). On the event loop.
 */
static int picture_point(sdl_win *w, float x, float y, float *u, float *v, uint32_t *fw, uint32_t *fh)
{
    *u = *v = 0;
    *fw = *fh = 0;
    float px, py, aw, ah;
    if (w->pres) {
        int pw = 0, ph = 0;
        SDL_GetWindowSize(w->w, &pw, &ph);
        float sx = pw > 0 ? (float)w->width / (float)pw : 1.0f, sy = ph > 0 ? (float)w->height / (float)ph : 1.0f;
        rl_present_rect at;
        if (!rl_present_shown(w->pres, &at, fw, fh) || !*fw || !*fh)
            return PICTURE_UNKNOWN;
        px = x * sx - (float)at.x;
        py = y * sy - (float)at.y;
        aw = (float)at.w;
        ah = (float)at.h;
    } else {
        if (!w->r || !w->logical || !w->lw || !w->lh || !w->tw || !w->th ||
            !SDL_RenderCoordinatesFromWindow(w->r, x, y, &px, &py))
            return PICTURE_UNKNOWN;
        *fw = w->tw;
        *fh = w->th;
        aw = (float)w->lw;
        ah = (float)w->lh;
    }
    if (px < 0 || py < 0 || px >= aw || py >= ah)
        return PICTURE_OUTSIDE;
    *u = px / aw;
    *v = py / ah;
    return PICTURE_INSIDE;
}

/**
 * @brief Tells the mouse layer where the free pointer is over the picture of the main window it is in (rl_mouse_point);
 * over nothing while the window holds the mouse or the pointer is in no window of the program's own display.
 */
static void point_picture(float x, float y)
{
    SDL_Window *focus = SDL_GetMouseFocus();
    sdl_win *w = focus && !g_grab ? find(SDL_GetWindowID(focus)) : NULL;
    float u = 0, v = 0;
    uint32_t fw = 0, fh = 0;
    int at = w && !w->head.extra ? picture_point(w, x, y, &u, &v, &fw, &fh) : PICTURE_UNKNOWN;
    rl_mouse_point(at == PICTURE_INSIDE, u, v, pointer_buttons(SDL_GetMouseState(NULL, NULL)), fw, fh);
}

static void mouse_input_event(const SDL_Event *e)
{
#ifndef RL_MOBILE
    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (e->motion.which == SDL_TOUCH_MOUSEID)
            return;
        g_motion_x += e->motion.xrel;
        g_motion_y += e->motion.yrel;
        if (mouse_hid_sync()) {
            g_hid_mouse.dx += e->motion.xrel;
            g_hid_mouse.dy += e->motion.yrel;
        }
        if (!g_grab)
            return;
        float fx = e->motion.xrel + g_carry_x, fy = e->motion.yrel + g_carry_y;
        float rx = SDL_roundf(fx), ry = SDL_roundf(fy);
        int32_t ix = mouse_count(rx), iy = mouse_count(ry);
        g_carry_x = (double)rx >= INT32_MIN && (double)rx <= INT32_MAX ? fx - rx : 0;
        g_carry_y = (double)ry >= INT32_MIN && (double)ry <= INT32_MAX ? fy - ry : 0;
        rl_mouse_motion(ix, iy);
    } else if (e->type == SDL_EVENT_MOUSE_WHEEL) {
        if (e->wheel.which == SDL_TOUCH_MOUSEID)
            return;
        float sign = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        g_wheel += sign * e->wheel.y;
        if (mouse_hid_sync()) {
            g_hid_mouse.wheel_x += sign * e->wheel.x;
            g_hid_mouse.wheel_y += sign * e->wheel.y;
        }
        rl_mouse_wheel(sign * e->wheel.y);
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && !g_grab && e->button.which != SDL_TOUCH_MOUSEID) {
        sdl_win *w = rl_mouse_wanted() ? find(e->button.windowID) : NULL;
        if (w && SDL_SetWindowRelativeMouseMode(w->w, true)) {
            g_grab = w;
            g_carry_x = g_carry_y = 0;
            if (mouse_hid_sync()) {
                g_hid_mouse.dx = g_hid_mouse.dy = g_hid_mouse.wheel_x = g_hid_mouse.wheel_y = 0;
                if (e->button.button >= 1 && e->button.button <= 32)
                    g_hid_mouse.suppressed |= SDL_BUTTON_MASK(e->button.button);
            }
            rl_mouse_set_captured(true);
            return;
        }
        int b = e->button.button == SDL_BUTTON_LEFT     ? RL_PTR_LEFT
                : e->button.button == SDL_BUTTON_RIGHT  ? RL_PTR_RIGHT
                : e->button.button == SDL_BUTTON_MIDDLE ? RL_PTR_MIDDLE
                : e->button.button == SDL_BUTTON_X1     ? RL_PTR_BACK
                : e->button.button == SDL_BUTTON_X2     ? RL_PTR_FORWARD
                                                        : -1;
        if (b >= 0) {
            point_picture(e->button.x, e->button.y);
            rl_mouse_press((uint32_t)b);
        }
    }
#else
    (void)e;
#endif
}

static void key_event(const SDL_Event *e)
{
    if (g_grab && e->key.down && !e->key.repeat) {
        if (e->key.scancode == SDL_SCANCODE_ESCAPE) {
            mouse_release();
            return;
        }
        if (e->key.scancode == SDL_SCANCODE_MINUS || e->key.scancode == SDL_SCANCODE_EQUALS)
            rl_mouse_sensitivity_step(e->key.scancode == SDL_SCANCODE_EQUALS ? 1 : -1);
    }
    if (e->key.scancode == SDL_SCANCODE_AC_BACK) {
        if (e->key.down && !e->key.repeat) {
            if (rl_touchpad_current())
                rl_touchpad_back();
            else
                emit_close(NULL);
        }
        return;
    }
    /* docgen:region snapshot-key */
    if (e->key.scancode == SDL_SCANCODE_F12 && e->key.down && !e->key.repeat)
        rl_snapshot_request();
    /* docgen:end */
    unsigned sc = (unsigned)e->key.scancode;
    if (sc >= 256)
        return;
    if (e->key.down)
        g_keys[sc / 64] |= 1ull << (sc % 64);
    else
        g_keys[sc / 64] &= ~(1ull << (sc % 64));
}

static const struct {
    SDL_GamepadButton sdl;
    int rl;
} g_buttons[] = {
    { SDL_GAMEPAD_BUTTON_SOUTH, RL_BTN_SOUTH },
    { SDL_GAMEPAD_BUTTON_EAST, RL_BTN_EAST },
    { SDL_GAMEPAD_BUTTON_WEST, RL_BTN_WEST },
    { SDL_GAMEPAD_BUTTON_NORTH, RL_BTN_NORTH },
    { SDL_GAMEPAD_BUTTON_LEFT_STICK, RL_BTN_LEFT_STICK },
    { SDL_GAMEPAD_BUTTON_RIGHT_STICK, RL_BTN_RIGHT_STICK },
    { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, RL_BTN_LEFT_SHOULDER },
    { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, RL_BTN_RIGHT_SHOULDER },
    { SDL_GAMEPAD_BUTTON_START, RL_BTN_START },
    { SDL_GAMEPAD_BUTTON_BACK, RL_BTN_BACK },
    { SDL_GAMEPAD_BUTTON_DPAD_UP, RL_BTN_DPAD_UP },
    { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, RL_BTN_DPAD_RIGHT },
    { SDL_GAMEPAD_BUTTON_DPAD_DOWN, RL_BTN_DPAD_DOWN },
    { SDL_GAMEPAD_BUTTON_DPAD_LEFT, RL_BTN_DPAD_LEFT },
    { SDL_GAMEPAD_BUTTON_GUIDE, RL_BTN_GUIDE },
    { SDL_GAMEPAD_BUTTON_MISC1, RL_BTN_MISC },
    { SDL_GAMEPAD_BUTTON_TOUCHPAD, RL_BTN_TOUCHPAD },
    { SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, RL_BTN_RIGHT_PADDLE1 },
    { SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, RL_BTN_LEFT_PADDLE1 },
    { SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, RL_BTN_RIGHT_PADDLE2 },
    { SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, RL_BTN_LEFT_PADDLE2 },
};

static int16_t axis(SDL_Gamepad *g, SDL_GamepadAxis a, bool flip)
{
    int v = SDL_GetGamepadAxis(g, a);
    if (flip)
        v = -v;
    return (int16_t)(v < -32767 ? -32767 : v > 32767 ? 32767 : v);
}

static uint8_t pad_family(SDL_Gamepad *g)
{
    const char *name = SDL_GetGamepadName(g);
    if (name && (SDL_strcasestr(name, "steam deck") || SDL_strcasestr(name, "steam controller")))
        return RL_FAMILY_STEAM;
    switch (SDL_GetGamepadType(g)) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
        return RL_FAMILY_PLAYSTATION4;
    case SDL_GAMEPAD_TYPE_PS5:
        return RL_FAMILY_PLAYSTATION5;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return RL_FAMILY_SWITCH;
    default:
        return RL_FAMILY_XBOX;
    }
}

/** @brief SDL's joystick events while no window of ours has the focus follow input.pad_background. */
static void pad_background(void)
{
    static int set = -1;
    int on = rl_setting_bool("input.pad_background");
    if (on != set) {
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, on ? "1" : "0");
        set = on;
    }
}

static uint8_t pad_model(SDL_Gamepad *g)
{
    static const uint8_t kinds[SDL_GAMEPAD_TYPE_COUNT] = {
        [SDL_GAMEPAD_TYPE_STANDARD] = RL_PAD_KIND_STANDARD,
        [SDL_GAMEPAD_TYPE_XBOX360] = RL_PAD_KIND_XBOX360,
        [SDL_GAMEPAD_TYPE_XBOXONE] = RL_PAD_KIND_XBOXONE,
        [SDL_GAMEPAD_TYPE_PS3] = RL_PAD_KIND_PS3,
        [SDL_GAMEPAD_TYPE_PS4] = RL_PAD_KIND_PS4,
        [SDL_GAMEPAD_TYPE_PS5] = RL_PAD_KIND_PS5,
        [SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO] = RL_PAD_KIND_SWITCH_PRO,
        [SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT] = RL_PAD_KIND_SWITCH_JOYCON,
        [SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT] = RL_PAD_KIND_SWITCH_JOYCON,
        [SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR] = RL_PAD_KIND_SWITCH_JOYCON,
        [SDL_GAMEPAD_TYPE_GAMECUBE] = RL_PAD_KIND_GAMECUBE,
#if SDL_VERSION_ATLEAST(3, 4, 18)
        [SDL_GAMEPAD_TYPE_STEAM] = RL_PAD_KIND_STEAM,
#endif
    };
    SDL_GamepadType t = SDL_GetGamepadType(g);
    rl_pad_ident id = { .kind = t >= 0 && t < SDL_GAMEPAD_TYPE_COUNT ? kinds[t] : RL_PAD_KIND_UNKNOWN,
                        .vendor = SDL_GetGamepadVendor(g),
                        .product = SDL_GetGamepadProduct(g),
                        .name = SDL_GetGamepadName(g) };
    return (uint8_t)rl_pad_model_detect(&id);
}

static void menu_toggle(void);
static bool g_steam_hold_pending;

static bool steam_owns_guide(SDL_Gamepad *pad)
{
    if (!pad)
        return false;
    const char *name = SDL_GetGamepadName(pad);
    return SDL_GetGamepadSteamHandle(pad) != 0 ||
           (SDL_GetGamepadVendor(pad) == 0x28de && SDL_GetGamepadProduct(pad) == 0x11ff) ||
           (name && SDL_strcasecmp(name, "Steam Virtual Gamepad") == 0);
}

static bool steam_menu_hold(bool enabled, uint64_t now)
{
    static struct {
        SDL_JoystickID id;
        uint64_t since;
        bool fired;
    } holds[RL_INPUT_PADS];
    bool open = false;
    g_steam_hold_pending = false;
    for (int i = 0; i < RL_INPUT_PADS; i++) {
        SDL_Gamepad *pad = g_pads[i];
        if (!steam_owns_guide(pad) || !SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK) ||
            !SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START)) {
            holds[i].id = 0;
            continue;
        }
        SDL_JoystickID id = SDL_GetGamepadID(pad);
        if (holds[i].id == id && holds[i].fired)
            continue;
        if (!enabled) {
            holds[i].id = 0;
            continue;
        }
        if (holds[i].id != id) {
            holds[i].id = id;
            holds[i].since = now;
            holds[i].fired = false;
        }
        if (now - holds[i].since >= 1000000000ull) {
            holds[i].fired = true;
            open = true;
        } else {
            g_steam_hold_pending = true;
        }
    }
    return open;
}

/* Physical key state is kept even when menu navigation consumes the event. It is never published to the guest. */
static uint64_t g_menu_keys[4];
static bool g_menu_resumed;
static rl_input_snapshot g_menu_mute;

static void mute_axis(int16_t *held, int16_t *value)
{
    if (abs(*value) <= 16384)
        *held = 0;
    if (abs(*held) > 16384)
        *value = 0;
}

/** @brief A control left down when the sheet closed stays muted until its own release. */
static void mute_resumed_inputs(rl_input_snapshot *s)
{
    if (g_menu_resumed) {
        g_menu_mute = *s;
        memcpy(g_menu_mute.keys, g_menu_keys, sizeof g_menu_keys);
        s->pointer.dx = s->pointer.dy = s->pointer.wheel = s->pointer.wheel_x = 0;
        g_menu_resumed = false;
    }
    for (size_t i = 0; i < sizeof g_menu_keys / sizeof g_menu_keys[0]; i++) {
        g_menu_mute.keys[i] &= g_menu_keys[i];
        s->keys[i] &= ~g_menu_mute.keys[i];
    }
    for (int i = 0; i < RL_INPUT_PADS; i++) {
        rl_input_pad *p = &s->pads[i], *mute = &g_menu_mute.pads[i];
        mute->buttons &= p->buttons;
        p->buttons &= ~mute->buttons;
        mute_axis(&mute->lx, &p->lx);
        mute_axis(&mute->ly, &p->ly);
        mute_axis(&mute->rx, &p->rx);
        mute_axis(&mute->ry, &p->ry);
        if (p->lt <= 127)
            mute->lt = 0;
        if (p->rt <= 127)
            mute->rt = 0;
        if (mute->lt > 127)
            p->lt = 0;
        if (mute->rt > 127)
            p->rt = 0;
    }
    g_menu_mute.pointer.buttons &= s->pointer.buttons;
    s->pointer.buttons &= ~g_menu_mute.pointer.buttons;
    if (!s->touch_count)
        g_menu_mute.touch_count = 0;
    if (g_menu_mute.touch_count)
        s->touch_count = 0;
}

static void publish(void)
{
    pad_background();
    rl_input_snapshot s;
    memset(&s, 0, sizeof s);
    unsigned n = 0;
    for (int i = 0; i < RL_INPUT_PADS; i++) {
        SDL_Gamepad *g = g_pads[i];
        if (!g)
            continue;
        rl_input_pad *p = &s.pads[n++];
        p->connected = true;
        p->family = pad_family(g);
        p->model = pad_model(g);
        if (SDL_GetNumGamepadTouchpads(g) > 0) {
            const int fingers = SDL_GetNumGamepadTouchpadFingers(g, 0);
            for (int f = 0; f < 2 && f < fingers; f++) {
                rl_input_contact *contact = &p->contacts[f];
                if (SDL_GetGamepadTouchpadFinger(g, 0, f, &contact->down, &contact->x, &contact->y, NULL) && contact->down) {
                    const rl_input_contact *old = &g_contacts[i][f];
                    if (old->down) {
                        contact->id = old->id;
                    } else {
                        const rl_input_contact *other = f ? &p->contacts[0] : &g_contacts[i][1];
                        contact->id = ++g_contact_id[i];
                        if (other->down && contact->id == other->id)
                            contact->id = ++g_contact_id[i];
                    }
                } else {
                    *contact = (rl_input_contact){0};
                }
            }
        }
        memcpy(g_contacts[i], p->contacts, sizeof p->contacts);
        if (SDL_GamepadHasSensor(g, SDL_SENSOR_ACCEL)) {
            if (!SDL_GamepadSensorEnabled(g, SDL_SENSOR_ACCEL))
                SDL_SetGamepadSensorEnabled(g, SDL_SENSOR_ACCEL, true);
            p->accel_valid = SDL_GetGamepadSensorData(g, SDL_SENSOR_ACCEL, p->accel, 3);
        }
        if (SDL_GamepadHasSensor(g, SDL_SENSOR_GYRO)) {
            if (!SDL_GamepadSensorEnabled(g, SDL_SENSOR_GYRO))
                SDL_SetGamepadSensorEnabled(g, SDL_SENSOR_GYRO, true);
            p->gyro_valid = SDL_GetGamepadSensorData(g, SDL_SENSOR_GYRO, p->gyro, 3);
        }
        for (size_t b = 0; b < sizeof g_buttons / sizeof g_buttons[0]; b++)
            if (SDL_GetGamepadButton(g, g_buttons[b].sdl))
                p->buttons |= 1u << g_buttons[b].rl;
        /* docgen:region snapshot-chord */
        /* The diagnostic snapshot's chord: Minus held, then a click of the right stick. */
        bool chord = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_BACK) && SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
        if (chord && !g_chord[i] && rl_menu_input_owner() == RL_OWNER_GAME)
            rl_snapshot_request();
        g_chord[i] = chord;
        /* docgen:end */
        int lt = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        int rt = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        p->lt = lt > 0 ? (uint8_t)(lt >> 7) : 0;
        p->rt = rt > 0 ? (uint8_t)(rt >> 7) : 0;
        if (lt > 16384)
            p->buttons |= 1u << RL_BTN_LEFT_TRIGGER;
        if (rt > 16384)
            p->buttons |= 1u << RL_BTN_RIGHT_TRIGGER;
        p->lx = axis(g, SDL_GAMEPAD_AXIS_LEFTX, false);
        p->ly = axis(g, SDL_GAMEPAD_AXIS_LEFTY, true);
        p->rx = axis(g, SDL_GAMEPAD_AXIS_RIGHTX, false);
        p->ry = axis(g, SDL_GAMEPAD_AXIS_RIGHTY, true);
    }
    if (!n)
        s.pads[0].connected = true;
    memcpy(s.keys, g_keys, sizeof s.keys);
    SDL_Keymod m = SDL_GetModState();
    s.modifiers = ((m & SDL_KMOD_CTRL) ? 1u : 0) | ((m & SDL_KMOD_SHIFT) ? 2u : 0) | ((m & SDL_KMOD_ALT) ? 4u : 0) |
                  ((m & SDL_KMOD_GUI) ? 8u : 0) | ((m & SDL_KMOD_CAPS) ? 16u : 0) | ((m & SDL_KMOD_NUM) ? 32u : 0) |
                  ((m & SDL_KMOD_SCROLL) ? 64u : 0);
    float x = 0, y = 0;
    SDL_MouseButtonFlags mb = SDL_GetMouseState(&x, &y);
    s.pointer.x = mouse_count(x);
    s.pointer.y = mouse_count(y);
    if (g_grab && !rl_mouse_capture_allowed())
        mouse_release();
    bool native = mouse_hid_sync();
    point_picture(x, y);
    s.pointer.wheel = mouse_counts_take(&g_wheel);
    s.pointer.dx = mouse_count(SDL_roundf(g_motion_x));
    s.pointer.dy = mouse_count(SDL_roundf(g_motion_y));
    g_motion_x = g_motion_y = 0;
    if (native) {
        g_hid_mouse.suppressed &= mb;
        s.pointer.buttons = pointer_buttons(mb & ~g_hid_mouse.suppressed);
        s.pointer.wheel = mouse_counts_take(&g_hid_mouse.wheel_y);
        s.pointer.wheel_x = mouse_counts_take(&g_hid_mouse.wheel_x);
        s.pointer.dx = mouse_counts_take(&g_hid_mouse.dx);
        s.pointer.dy = mouse_counts_take(&g_hid_mouse.dy);
    } else {
        s.pointer.buttons = pointer_buttons(mb & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK | SDL_BUTTON_MMASK));
    }
    rl_mouse_look((int64_t)rl_clock_ns(), &s.pointer.look_x, &s.pointer.look_y);
    s.touch_count = rl_touchpad_game_touches(s.touches, RL_INPUT_TOUCHES);
    static rl_input_snapshot previous;
    static rl_binding_state *timed;
    const char *shortcuts = rl_setting_binding("input.menu");
    enum rl_input_owner owner = rl_menu_input_owner();
    bool enabled = shortcuts && *shortcuts &&
                   (owner == RL_OWNER_GAME || (owner == RL_OWNER_MENU && rl_menu_state() == RL_MENU_PAUSE));
    uint64_t now = rl_clock_ns();
    rl_input_snapshot raw = s;
    memcpy(raw.keys, g_menu_keys, sizeof raw.keys);
    if (enabled && !timed && strchr(shortcuts, '@'))
        timed = rl_binding_state_new();
    bool steam = steam_menu_hold(rl_app_is_game() && owner == RL_OWNER_GAME && (!shortcuts || !*shortcuts) &&
                                 rl_menu_opens_with(RL_MENU_PAD_HOME, false), now);
    if (rl_binding_poll(timed, shortcuts, &previous, enabled ? &raw : NULL, now) || steam)
        menu_toggle();
    previous = raw;
    if (rl_menu_state() == RL_MENU_CLOSED)
        mute_resumed_inputs(&s);
    rl_menu_filter_input(&s, now);
    rl_input_publish_mouse(&s, g_hid_mouse.generation);
}

/** @brief Counts e when it is input from a real device (rl_input_host_event). */
static void count_host(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        rl_input_host_event(RL_INPUT_HOST_KEY);
        if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat)
            rl_input_used(RL_INPUT_USE_KEY, 0, 0);
        break;
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        if (e->type != SDL_EVENT_MOUSE_MOTION || e->motion.which != SDL_TOUCH_MOUSEID)
            rl_input_host_event(RL_INPUT_HOST_MOUSE);
        if ((e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.which != SDL_TOUCH_MOUSEID) ||
            (e->type == SDL_EVENT_MOUSE_WHEEL && e->wheel.which != SDL_TOUCH_MOUSEID))
            rl_input_used(RL_INPUT_USE_MOUSE_BUTTON, 0, 0);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        rl_input_host_event(RL_INPUT_HOST_PAD);
        const bool axis_moved = e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION;
        SDL_Gamepad *g = SDL_GetGamepadFromID(axis_moved ? e->gaxis.which : e->gbutton.which);
        if (g && axis_moved)
            rl_input_used(RL_INPUT_USE_PAD_AXIS, pad_family(g), e->gaxis.value);
        else if (g && e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)
            rl_input_used(RL_INPUT_USE_PAD_BUTTON, pad_family(g), 0);
        break;
    }
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_UP:
        rl_input_host_event(RL_INPUT_HOST_TOUCH);
        break;
    default:
        break;
    }
}

/* ---- the shared pause sheet and settings screen (menu.h) */

/** @brief The scancode's binding name (input_names.h), or NULL. */
static const char *key_name(unsigned sc)
{
#define X(kind, name, code)                                                                                            \
    if (!strcmp(#kind, "KEY") && (unsigned)(code) == sc)                                                              \
        return name;
    RL_INPUT_NAMES(X)
#undef X
    return NULL;
}

/** @brief The gamepad button's binding name (input_names.h), or NULL. */
static const char *pad_name(int rl)
{
#define X(kind, name, code)                                                                                            \
    if (!strcmp(#kind, "GAMEPAD") && (code) == rl)                                                                    \
        return name;
    RL_INPUT_NAMES(X)
#undef X
    return NULL;
}

static void menu_action(const char *id)
{
#ifdef __ANDROID__
    if (!strcmp(id, "video.gpu_driver") || !strcmp(id, "game_data")) {
        rl_menu_dismiss();
        rl_android_call("reliftOpenPage", id);
        return;
    }
#endif
    if (!strcmp(id, "touch_pad")) {
        rl_menu_dismiss();
        rl_touchpad_host_settings_done(RL_TOUCHPAD_HOST_CONTROLLER);
        return;
    }
    if (!strcmp(id, "copy_details")) {
        char t[1024];
        const char *game = rl_settings_game();
        snprintf(t, sizeof t, "game %s, guest %s, relift %s, %s %s", game ? game : "?",
                 rl_report_info_value("guest") ? rl_report_info_value("guest") : "?",
                 rl_report_info_value("relift") ? rl_report_info_value("relift") : "?", SDL_GetPlatform(),
                 SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "");
        SDL_SetClipboardText(t);
    } else if (!strcmp(id, "open_save")) {
        const char *dir = rl_setting_str("save.dir");
        char url[4200];
        if (dir && *dir) {
            snprintf(url, sizeof url, "file://%s", dir);
            SDL_OpenURL(url);
        }
    }
}

static uint32_t menu_choices(const char *key, char (*values)[128], char (*labels)[128], uint32_t max)
{
#ifdef __ANDROID__
    if (!strcmp(key, "video.gpu_driver") && max >= 2) {
        /* the row's words: the Java side knows the packages' names */
        char line[512] = "";
        rl_android_call_str("reliftDriverLine", line, sizeof line);
        char *tab = strchr(line, '\t');
        if (tab)
            *tab++ = 0;
        SDL_strlcpy(values[0], rl_setting_str(key), 128);
        SDL_strlcpy(labels[0], *line ? line : "Phone's own driver", 128);
        SDL_strlcpy(values[1], "", 128);
        SDL_strlcpy(labels[1], tab ? tab : "", 128);
        return 2;
    }
#endif
    if (!strcmp(key, "video.fullscreen_display") && max) {
        values[0][0] = 0;
        snprintf(labels[0], 128, "Automatic");
        uint32_t n = 1 + rl_window_display_names(values + 1, max - 1);
        for (uint32_t i = 1; i < n; i++)
            snprintf(labels[i], 128, "%s", values[i]);
        return n;
    }
    return 0;
}

static void menu_wake(void) { sdl_wake(); }

#if !defined(RL_MOBILE) && !defined(_WIN32)
#include <unistd.h>
/** @brief Starts the program again with its arguments, the settings screen's own flag left out (a next-start setting
 * changed): the new run reads the saved settings. */
static void menu_restart(void)
{
    int argc = 0;
    char *const *argv = NULL;
    rl_settings_argv(&argc, &argv);
    if (!argc || !argv)
        return;
    char **next = calloc((size_t)argc + 1, sizeof *next);
    if (!next)
        return;
    int n = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--relift-set") && i + 1 < argc && !strncmp(argv[i + 1], "menu.", 5)) {
            i++;
            continue;
        }
        next[n++] = argv[i];
    }
    unsetenv("RELIFT_MENU_LAUNCH");
    unsetenv("RELIFT_MENU_SCRIPT");
    rl_log(RL_LOG_INFO, "menu", "starting the game again for a next-start setting");
    fflush(NULL);
    execv("/proc/self/exe", next);
    execvp(argv[0], next);
    rl_log(RL_LOG_WARN, "menu", "could not start the game again; restart it to use the new setting");
    free(next);
}
#endif

#ifdef __ANDROID__
/** @brief Android: the runtime's settings screen over the paused game, opened from the on-screen controller's pause
 * sheet; the Java pages remain for what needs the system (the GPU driver packages, the game data import). */
static void android_menu_settings(void) { rl_menu_open(RL_MENU_SETTINGS, false); }

static void android_menu_closed(int next)
{
    if (rl_touchpad_paused())
        rl_touchpad_host_settings_done(next == RL_MENU_NEXT_PAUSE ? RL_TOUCHPAD_HOST_PAUSE : RL_TOUCHPAD_HOST_RESUME);
}

static void android_restart(void) { rl_android_call("reliftRestart", NULL); }

static bool android_opens(const char *key) { return !strcmp(key, "video.gpu_driver"); }
#endif

static void menu_closed(int next)
{
#ifdef __ANDROID__
    android_menu_closed(next);
#else
    (void)next;
#endif
}

static void menu_open_url(const char *url) { (void)SDL_OpenURL(url); }

static const rl_menu_host g_menu_host = {
    .open_url = menu_open_url,
    .wake = menu_wake,
    .leave = leave,
    .action = menu_action,
    .choices = menu_choices,
    .closed = menu_closed,
#ifdef __ANDROID__
    .restart = android_restart,
    .opens = android_opens,
#elif !defined(_WIN32) && !defined(RL_MOBILE)
    .restart = menu_restart,
#endif
};

/** @brief Whether the pause sheet's hotkeys (F1, the pad's Guide button, F2, F11, configured bindings) take input from the
 * program: only a game offers them (`game` in relift.toml, rl_app_is_game). An application keeps all its input. */
static bool hotkeys_on(void) { return rl_app_is_game() != 0; }

/**
 * @brief Whether key k opens and closes the menu by menu.shortcut (F1, with Insert, then Esc too; or F12 alone). An
 * F12 that opens the menu is not the dev build's snapshot key: key_event sees only its release.
 */
static bool menu_key(SDL_Keycode k, bool open)
{
    return (k == SDLK_F1 && rl_menu_opens_with(RL_MENU_KEY_F1, open)) ||
           (k == SDLK_F12 && rl_menu_opens_with(RL_MENU_KEY_F12, open)) ||
           (k == SDLK_INSERT && rl_menu_opens_with(RL_MENU_KEY_INSERT, open)) ||
           (k == SDLK_ESCAPE && rl_menu_opens_with(RL_MENU_KEY_ESCAPE, open));
}

/** @brief Whether controller button b opens and closes the menu by menu.pad_button. */
/** @brief When the pad's back button went down during a rebind (rl_menu_capture_held), else 0. */
static uint64_t g_capture_back_down;

/** @brief The binding token of SDL pad button b ("gamepad:east"); false for a button with no name. */
static bool pad_token(int b, char *t, size_t n)
{
    for (size_t i = 0; i < sizeof g_buttons / sizeof g_buttons[0]; i++)
        if ((int)g_buttons[i].sdl == b && pad_name(g_buttons[i].rl)) {
            snprintf(t, n, "gamepad:%s", pad_name(g_buttons[i].rl));
            return true;
        }
    return false;
}

static bool menu_button(int b, SDL_JoystickID id)
{
    return (((b == SDL_GAMEPAD_BUTTON_GUIDE && !steam_owns_guide(SDL_GetGamepadFromID(id))) ||
             b == SDL_GAMEPAD_BUTTON_TOUCHPAD) &&
            rl_menu_opens_with(RL_MENU_PAD_HOME, false)) ||
           (b == SDL_GAMEPAD_BUTTON_LEFT_PADDLE1 && rl_menu_opens_with(RL_MENU_PAD_PADDLE_LEFT, false)) ||
           (b == SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1 && rl_menu_opens_with(RL_MENU_PAD_PADDLE_RIGHT, false));
}

static void menu_toggle(void)
{
    if (!hotkeys_on() && rl_menu_state() == RL_MENU_CLOSED)
        return;
    if (rl_warmup_active() && rl_warmup_blocking())
        return;
    if (rl_menu_state() == RL_MENU_CLOSED)
        rl_menu_open(RL_MENU_PAUSE, false);
    else if (!rl_menu_launcher()) {
        g_menu_resumed = true;
        rl_menu_resume();
    }
}

static void toggle_fullscreen(void)
{
    rl_settings_save("video.fullscreen", rl_setting_bool("video.fullscreen") ? "false" : "true");
}

/** @brief The compact menu key (setting menu.compact_key, declared by a presenter that draws the compact bar). */
static SDL_Keycode compact_key(void)
{
    return rl_settings_def("menu.compact_key") && rl_setting_enum("menu.compact_key") == 1 ? SDLK_RCTRL : SDLK_RSHIFT;
}

/** @brief The compact menu key is down and no other key was pressed since: letting it go is RL_MENU_COMPACT. */
static bool g_compact_armed;
static rl_menu_repeat g_repeat;

/** @brief Keyboard keycodes occupy the low word alone. Pad IDs are nonzero. */
static uint64_t pad_source(SDL_JoystickID id, uint32_t control)
{
    return ((uint64_t)id << 32) | control;
}

static void menu_press(int nav, uint64_t source)
{
    rl_menu_nav(rl_menu_press(&g_repeat, nav, source, SDL_GetTicks()));
}

/** @brief An SDL keycode as the menu's key (menu_input.h). */
static int sdl_nav_key(SDL_Keycode k)
{
    switch (k) {
    case SDLK_UP: return RL_NAVKEY_UP;
    case SDLK_DOWN: return RL_NAVKEY_DOWN;
    case SDLK_LEFT: return RL_NAVKEY_LEFT;
    case SDLK_RIGHT: return RL_NAVKEY_RIGHT;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: return RL_NAVKEY_ENTER;
    case SDLK_SPACE: return RL_NAVKEY_SPACE;
    case SDLK_ESCAPE:
    case SDLK_AC_BACK: return RL_NAVKEY_ESCAPE;
    case SDLK_BACKSPACE: return RL_NAVKEY_BACKSPACE;
    case SDLK_TAB: return RL_NAVKEY_TAB;
    case SDLK_PAGEUP: return RL_NAVKEY_PAGEUP;
    case SDLK_PAGEDOWN: return RL_NAVKEY_PAGEDOWN;
    case SDLK_Q: return RL_NAVKEY_Q;
    case SDLK_E: return RL_NAVKEY_E;
    default: return RL_NAVKEY_OTHER;
    }
}

/** @brief An SDL gamepad button as the menu's button (menu_input.h). */
static int sdl_nav_pad(int b)
{
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return RL_NAVPAD_DPAD_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return RL_NAVPAD_DPAD_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return RL_NAVPAD_DPAD_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return RL_NAVPAD_DPAD_RIGHT;
    case SDL_GAMEPAD_BUTTON_SOUTH: return RL_NAVPAD_SOUTH;
    case SDL_GAMEPAD_BUTTON_EAST: return RL_NAVPAD_EAST;
    case SDL_GAMEPAD_BUTTON_START: return RL_NAVPAD_START;
    case SDL_GAMEPAD_BUTTON_WEST: return RL_NAVPAD_WEST;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return RL_NAVPAD_LEFT_SHOULDER;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return RL_NAVPAD_RIGHT_SHOULDER;
    default: return RL_NAVPAD_OTHER;
    }
}

/** @brief The keys every guest gets (F1, F2, F11) and the menu's own input; true when the event was the menu's. */
static bool menu_event(const SDL_Event *e)
{
    bool open = rl_menu_state() != RL_MENU_CLOSED;
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat)
        g_compact_armed = e->key.key == compact_key() && rl_menu_state() == RL_MENU_SETTINGS;
    if (e->type == SDL_EVENT_KEY_UP && e->key.key == compact_key() && g_compact_armed) {
        g_compact_armed = false;
        if (rl_menu_state() == RL_MENU_SETTINGS) {
            rl_menu_nav(RL_MENU_COMPACT);
            return true;
        }
    }
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e->key.key;
        if (open && e->key.repeat)
            return true;
        if (!hotkeys_on() && !open)
            return false;
        if (menu_key(k, open) && !e->key.repeat) {
            menu_toggle();
            return true;
        }
        if (k == SDLK_F2 && !e->key.repeat && !open) {
            if (rl_menu_toggle_console_mode() && rl_touchpad_current())
                rl_touchpad_notice(rl_setting_enum("system.console_mode") == 1 ? "TV mode (docked). F2 switches back"
                                                                              : "Handheld mode. F2 switches back");
            return rl_settings_def("system.console_mode") != NULL;
        }
        if ((k == SDLK_F11 || ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && (e->key.mod & SDL_KMOD_ALT))) &&
            !e->key.repeat) {
            toggle_fullscreen();
            return true;
        }
        if (!open)
            return false;
        int nav = rl_menu_key_nav(sdl_nav_key(k), (e->key.mod & SDL_KMOD_SHIFT) != 0);
        if (nav >= 0 && !(e->key.repeat && nav == RL_MENU_ACCEPT))
            menu_press(nav, k);
        return true;
    }
    case SDL_EVENT_KEY_UP:
        rl_menu_release(&g_repeat, e->key.key);
        return open || (hotkeys_on() && (menu_key(e->key.key, false) || e->key.key == SDLK_F11 ||
                        ((e->key.key == SDLK_RETURN || e->key.key == SDLK_KP_ENTER) && (e->key.mod & SDL_KMOD_ALT))));
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        int b = e->gbutton.button;
        if (menu_button(b, e->gbutton.which) && (hotkeys_on() || open)) {
            menu_toggle();
            return true;
        }
        if (!open)
            return false;
        uint64_t source = pad_source(e->gbutton.which, e->gbutton.button);
        int nav = rl_menu_pad_nav(sdl_nav_pad(b));
        if (nav >= 0)
            menu_press(nav, source);
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        rl_menu_release(&g_repeat, pad_source(e->gbutton.which, e->gbutton.button));
        return open;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (!open)
            return false;
        if (e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTY) {
            uint64_t source = pad_source(e->gaxis.which, UINT32_MAX - 1);
            int nav = rl_menu_notice_stick(&g_repeat, source, e->gaxis.value, SDL_GetTicks());
            if (nav >= 0)
                rl_menu_nav(nav);
        } else if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            SDL_Gamepad *pad = SDL_GetGamepadFromID(e->gaxis.which);
            int x = e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX ? e->gaxis.value : SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
            int y = e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY ? e->gaxis.value : SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
            int nav = rl_menu_stick(&g_repeat, pad_source(e->gaxis.which, UINT32_MAX), x, y, SDL_GetTicks());
            if (nav >= 0)
                rl_menu_nav(nav);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_MOTION: {
        if (!open)
            return false;
        if (e->type != SDL_EVENT_MOUSE_MOTION && e->button.which == SDL_TOUCH_MOUSEID)
            return true;
        if (e->type == SDL_EVENT_MOUSE_MOTION && !(e->motion.state & SDL_BUTTON_LMASK))
            return true;
        sdl_win *w = find(e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.windowID : e->button.windowID);
        float d = w ? SDL_GetWindowPixelDensity(w->w) : 1;
        float x = (e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.x : e->button.x) * d;
        float y = (e->type == SDL_EVENT_MOUSE_MOTION ? e->motion.y : e->button.y) * d;
        if (w)
            x = overlay_x(w, __atomic_load_n(&w->width, __ATOMIC_RELAXED), x);
        if (e->type == SDL_EVENT_MOUSE_MOTION)
            rl_menu_pointer(1, x, y);
        else if (e->button.button == SDL_BUTTON_LEFT)
            rl_menu_pointer(e->type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 0 : 2, x, y);
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (open)
            rl_menu_wheel(-e->wheel.y);
        return open;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: {
        if (!open)
            return false;
        sdl_win *w = find(e->tfinger.windowID);
        if (!w)
            w = g_wins;
        if (w) {
            uint32_t width = __atomic_load_n(&w->width, __ATOMIC_RELAXED);
            rl_menu_pointer(e->type == SDL_EVENT_FINGER_DOWN ? 0 : e->type == SDL_EVENT_FINGER_MOTION ? 1
                            : e->type == SDL_EVENT_FINGER_UP ? 2 : 3,
                            overlay_x(w, width, e->tfinger.x * (float)width),
                            e->tfinger.y * (float)__atomic_load_n(&w->height, __ATOMIC_RELAXED));
        }
        return true;
    }
    default:
        return false;
    }
}

#include "png.h"

/** @brief menu.script's next step and the time the window opened. */
static size_t g_script_at;
static uint64_t g_script_t0;

/** @brief Runs the steps of menu.script whose time has come (loop thread). */
static void menu_script(void)
{
    const char *s = rl_setting_str("menu.script");
    if (!s || !*s || !g_wins)
        return;
    uint64_t now = rl_clock_ns();
    if (!g_script_t0)
        g_script_t0 = now;
    size_t len = strlen(s);
    while (g_script_at < len) {
        const char *p = s + g_script_at;
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char step[600];
        snprintf(step, sizeof step, "%.*s", (int)(n < sizeof step ? n : sizeof step - 1), p);
        char *colon = strchr(step, ':');
        unsigned long ms = strtoul(step, NULL, 10);
        if (!colon || now - g_script_t0 < (uint64_t)ms * 1000000ull)
            return;
        g_script_at += n + (e ? 1 : 0);
        const char *a = colon + 1;
        static const struct {
            const char *name;
            int nav;
        } navs[] = { { "up", RL_MENU_UP },         { "down", RL_MENU_DOWN },     { "left", RL_MENU_LEFT },
                     { "right", RL_MENU_RIGHT },   { "accept", RL_MENU_ACCEPT }, { "back", RL_MENU_BACK },
                     { "next", RL_MENU_NEXT },     { "prev", RL_MENU_PREV } };
        bool done = false;
        for (size_t i = 0; i < sizeof navs / sizeof navs[0]; i++)
            if (!strcmp(a, navs[i].name)) {
                rl_menu_nav(navs[i].nav);
                done = true;
            }
        if (done)
            continue;
        if (!strcmp(a, "open") || !strcmp(a, "f1"))
            menu_toggle(); /* gated like the key: only a game offers the pause sheet */
        else if ((!strcmp(a, "f2") || !strcmp(a, "f11")) && !hotkeys_on())
            rl_log(RL_LOG_INFO, "menu", "menu.script: %s skipped: not a game", a);
        else if (!strcmp(a, "settings"))
            rl_menu_open(RL_MENU_SETTINGS, false);
        else if (!strncmp(a, "page=", 5))
            rl_menu_show_page(a + 5);
        else if (!strcmp(a, "f2"))
            rl_menu_toggle_console_mode();
        else if (!strcmp(a, "f11"))
            toggle_fullscreen();
        else if (!strcmp(a, "dark") || !strcmp(a, "light"))
            rl_menu_set_dark(!strcmp(a, "dark"));
        else if (!strcmp(a, "quit"))
            leave();
        else if (!strncmp(a, "shot=", 5)) {
            sdl_win *w = g_wins;
            while (w && w->next)
                w = w->next;
            rl_present *pr = w ? w->pres : NULL;
            uint32_t pw = 0, ph = 0;
            uint8_t *img = pr ? rl_present_snapshot(pr, 2000, &pw, &ph) : NULL;
            int32_t md[4];
            bool own = !img && rl_menu_window_shot(a + 5, 3000);
            const uint8_t *mp = !img && !own ? rl_menu_pixels(&pw, &ph, md) : NULL;
            if (img && rl_png_write_rgb(a + 5, pw, ph, img, (size_t)pw * 4, false))
                rl_log(RL_LOG_INFO, "menu", "screenshot %s (%ux%u)", a + 5, pw, ph);
            else if (own)
                /* a guest with its own swapchain (the Switch's): read back from the image the window shows */
                rl_log(RL_LOG_INFO, "menu", "screenshot %s (the guest's own window image)", a + 5);
            else if (mp && rl_png_write_rgb(a + 5, pw, ph, mp, (size_t)pw * 4, false))
                /* no read-back for this window: the screen's own pixels, as its overlay shows them */
                rl_log(RL_LOG_INFO, "menu", "screenshot %s (%ux%u, the settings screen's pixels)", a + 5, pw, ph);
            else
                rl_log(RL_LOG_WARN, "menu", "screenshot %s not taken", a + 5);
            free(img);
        } else {
            rl_log(RL_LOG_WARN, "menu", "menu.script: unknown step %s", a);
        }
    }
}

/** @brief Rebinding owns even keys normally handled as hotkeys. Back on the pad can itself be bound. */
static void bind_event(const SDL_Event *e)
{
    char token[64];
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
        if (e->key.key == SDLK_ESCAPE)
            rl_menu_nav(RL_MENU_BACK);
        else if (e->key.key == SDLK_DELETE)
            rl_menu_nav(RL_MENU_CLEAR);
        else {
            const char *name = key_name((unsigned)e->key.scancode);
            if (name) {
                snprintf(token, sizeof token, "key:%s", name);
                rl_menu_capture(token);
            }
        }
    } else if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (e->gbutton.button == SDL_GAMEPAD_BUTTON_EAST)
            g_capture_back_down = SDL_GetTicksNS();
        else if (pad_token(e->gbutton.button, token, sizeof token))
            rl_menu_capture(token);
    } else if (e->type == SDL_EVENT_GAMEPAD_BUTTON_UP && e->gbutton.button == SDL_GAMEPAD_BUTTON_EAST) {
        if (g_capture_back_down && pad_token(e->gbutton.button, token, sizeof token))
            rl_menu_capture_held(token, SDL_GetTicksNS() - g_capture_back_down);
        g_capture_back_down = 0;
    } else if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY || e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTY)
            rl_menu_capture_stick_y(e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTY, rl_menu_stick_y_direction(-(int)e->gaxis.value));
        else if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER && e->gaxis.value > 16384)
            rl_menu_capture("gamepad:left_trigger");
        else if (e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER && e->gaxis.value > 16384)
            rl_menu_capture("gamepad:right_trigger");
    }
}

/** @brief An opt-in binding owns its controls before a built-in hotkey or pause navigation can take them. */
static bool menu_owns_shortcut(const SDL_Event *e)
{
    const char *shortcuts = rl_setting_binding("input.menu");
    if (!shortcuts || !*shortcuts)
        return false;
    char token[64];
    if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) {
        const char *name = key_name((unsigned)e->key.scancode);
        if (!name)
            return false;
        snprintf(token, sizeof token, "key:%s", name);
        return rl_ports_binding_uses(shortcuts, token, -1);
    }
    SDL_JoystickID id;
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        if (!pad_token(e->gbutton.button, token, sizeof token))
            return false;
        id = e->gbutton.which;
    } else if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
        const char *const axes[] = { [SDL_GAMEPAD_AXIS_LEFTX] = "left_x", [SDL_GAMEPAD_AXIS_LEFTY] = "left_y",
                                    [SDL_GAMEPAD_AXIS_RIGHTX] = "right_x", [SDL_GAMEPAD_AXIS_RIGHTY] = "right_y",
                                    [SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = "left_trigger",
                                    [SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = "right_trigger" };
        unsigned axis_id = e->gaxis.axis;
        if (axis_id >= sizeof axes / sizeof axes[0] || !axes[axis_id])
            return false;
        snprintf(token, sizeof token, "gamepad:%s", axes[axis_id]);
        id = e->gaxis.which;
    } else {
        return false;
    }
    int pad = 0;
    for (int i = 0; i < RL_INPUT_PADS; ++i) {
        if (!g_pads[i])
            continue;
        if (SDL_GetGamepadID(g_pads[i]) == id)
            return rl_ports_binding_uses(shortcuts, token, pad);
        pad++;
    }
    return false;
}

/** @brief Dispatch once, before hotkeys and the game. Device and window lifecycle events always pass through. */
static bool dispatch_input(const SDL_Event *e)
{
    bool pointer = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP ||
                   e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_FINGER_DOWN ||
                   e->type == SDL_EVENT_FINGER_MOTION || e->type == SDL_EVENT_FINGER_UP ||
                   e->type == SDL_EVENT_FINGER_CANCELED;
    if (!pointer && e->type != SDL_EVENT_MOUSE_WHEEL && e->type != SDL_EVENT_TEXT_INPUT &&
        e->type != SDL_EVENT_KEY_DOWN && e->type != SDL_EVENT_KEY_UP && e->type != SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
        e->type != SDL_EVENT_GAMEPAD_BUTTON_UP && e->type != SDL_EVENT_GAMEPAD_AXIS_MOTION)
        return false;
    enum rl_input_owner owner = rl_menu_input_owner();
    if (owner != RL_OWNER_MENU)
        g_repeat.deadline = 0;
    if (owner != RL_OWNER_BIND)
        g_capture_back_down = 0;
    if (owner == RL_OWNER_GAME && hotkeys_on() && menu_owns_shortcut(e))
        return false; /* No built-in hotkey; gameplay still sees the control until the configured press fires. */
    if (owner == RL_OWNER_MENU && rl_menu_state() == RL_MENU_PAUSE && menu_owns_shortcut(e)) {
        /* Take the event without navigating, including presses released before the next loop tick. */
        g_repeat.deadline = 0;
        if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP)
            publish();
        return true;
    }
    if (owner == RL_OWNER_GAME || owner == RL_OWNER_MENU)
        return menu_event(e);
    g_compact_armed = false;
    if (owner == RL_OWNER_TEXT)
        te_event(e);
    else if (pointer && (owner == RL_OWNER_POINTER || owner == RL_OWNER_BIND))
        menu_event(e);
    else if (owner == RL_OWNER_BIND)
        bind_event(e);
    return true;
}

static void handle(const SDL_Event *e)
{
    if (e->type >= SDL_EVENT_DISPLAY_FIRST && e->type <= SDL_EVENT_DISPLAY_LAST)
        refresh_display_names();
    if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) {
        unsigned sc = (unsigned)e->key.scancode;
        if (sc < sizeof g_menu_keys * 8u) {
            const uint64_t bit = 1ull << (sc % 64);
            if (e->type == SDL_EVENT_KEY_DOWN)
                g_menu_keys[sc / 64] |= bit;
            else
                g_menu_keys[sc / 64] &= ~bit;
        }
    }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_UP && e->button.which != SDL_TOUCH_MOUSEID &&
        e->button.button >= 1 && e->button.button <= 32 && mouse_hid_sync())
        g_hid_mouse.suppressed &= ~SDL_BUTTON_MASK(e->button.button);
    if (g_grab && (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                   (e->type == SDL_EVENT_WINDOW_FOCUS_LOST && e->window.windowID == g_grab->id)) && mouse_hid_sync())
        mouse_release();
    if (g_grab && e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_ESCAPE && !e->key.repeat &&
        mouse_hid_sync()) {
        mouse_release();
        return;
    }
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND)
        pad_output_focus(false);
    if (e->type == SDL_EVENT_WINDOW_FOCUS_LOST || e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        memset(g_menu_keys, 0, sizeof g_menu_keys);
        g_repeat.deadline = 0;
        if (rl_menu_input_owner() == RL_OWNER_POINTER)
            rl_menu_pointer(3, 0, 0);
    } else if (e->type == SDL_EVENT_GAMEPAD_REMOVED && (g_repeat.source >> 32) == e->gdevice.which)
        g_repeat.deadline = 0;
    count_host(e);
#ifdef __ANDROID__
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND || e->type == SDL_EVENT_DID_ENTER_FOREGROUND ||
        e->type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED || e->type == SDL_EVENT_DISPLAY_ORIENTATION ||
        e->type == SDL_EVENT_DISPLAY_REMOVED) {
        for (sdl_win *w = g_wins; w; w = w->next) {
            int background = e->type == SDL_EVENT_WILL_ENTER_BACKGROUND ? 1 :
                             e->type == SDL_EVENT_DID_ENTER_FOREGROUND ? 0 : -1;
            if (background == 0 || (background < 0 && !__atomic_load_n(&w->head.background, __ATOMIC_ACQUIRE)))
                pixel_size(w);
            rl_present_window_changed(&w->head, background);
        }
    }
#endif
    if (e->type == SDL_EVENT_SYSTEM_THEME_CHANGED)
        rl_menu_set_dark(SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT);
    if (dispatch_input(e)) {
        if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP)
            key_event(&(SDL_Event){ .key = { .type = SDL_EVENT_KEY_UP, .scancode = e->key.scancode } });
        return;
    }
    if (e->type == SDL_EVENT_SYSTEM_THEME_CHANGED)
        rl_warmup_set_dark(SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT);
    if (wu_event(e))
        return;
    if (e->type >= SDL_EVENT_WINDOW_FIRST && e->type <= SDL_EVENT_WINDOW_LAST) {
        window_event(e);
        if (e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && rl_text_entry_active())
            te_draw();
    }
    else if (e->type == SDL_EVENT_GAMEPAD_ADDED || e->type == SDL_EVENT_GAMEPAD_REMOVED)
        pad_event(e);
    else if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) {
        key_event(e);
        if (hotkeys_on() && menu_owns_shortcut(e))
            publish();
    } else if (e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
             e->type == SDL_EVENT_MOUSE_WHEEL)
        mouse_input_event(e);
    else if (e->type == SDL_EVENT_FINGER_DOWN || e->type == SDL_EVENT_FINGER_MOTION ||
             e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED)
        finger_event(e);
    else if (e->type == SDL_EVENT_QUIT) {
        emit_close(NULL);
    } else if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND || e->type == SDL_EVENT_TERMINATING)
        rl_window_emit(NULL, RL_WINDOW_BACKGROUND);
}

/**
 * @brief How long sdl_run waits for an event, in ms. SDL polls HIDAPI
 * controllers only when it pumps, and its Android wait does not wake for
 * their reports (other hosts poll by themselves), so Android pumps every
 * millisecond while a controller is connected, as SDL does elsewhere.
 */
static Sint32 wait_ms(void)
{
#ifdef __ANDROID__
    if (SDL_HasJoystick())
        return 1;
#endif
    Sint32 wait = rl_mouse_captured() || rl_mouse_pointing() ? 10 : 100;
    if (g_repeat.deadline) {
        uint64_t now = SDL_GetTicks();
        if (now >= g_repeat.deadline)
            return 0;
        if (g_repeat.deadline - now < (uint64_t)wait)
            wait = (Sint32)(g_repeat.deadline - now);
    }
    return wait;
}

static void service_surface_requests(void);

static void sdl_run(bool (*done)(void *user), void *user)
{
    while (!done(user)) {
        SDL_Event e;
        bool got = SDL_WaitEventTimeout(&e, wait_ms());
        if (got) {
            handle(&e);
            while (SDL_PollEvent(&e))
                handle(&e);
        }
        service_surface_requests();
        pad_output_tick();
        const char *menu_bindings = rl_setting_binding("input.menu");
        if (got || g_steam_hold_pending || rl_input_measuring() || rl_mouse_captured() || rl_mouse_pointing() ||
            (menu_bindings && strchr(menu_bindings, '@')))
            publish();
        static bool launched;
        if (!launched && g_wins && rl_setting_bool("menu.launch")) {
            launched = true;
            rl_menu_open(RL_MENU_SETTINGS, true);
        }
        menu_script();
        if (g_repeat.deadline) {
            if (rl_menu_input_owner() != RL_OWNER_MENU)
                g_repeat.deadline = 0;
            else {
                int nav = rl_menu_tick(&g_repeat, SDL_GetTicks());
                if (nav >= 0)
                    rl_menu_nav(nav);
            }
        }
        awake_update(true);
        wu_draw();
        wu_shots();
        if (rl_text_entry_active() && (g_te.dirty || rl_clock_ns() - __atomic_load_n(&g_te.drawn_ns, __ATOMIC_RELAXED) >=
                                                            TE_BLINK_NS))
            te_draw();
    }
    awake_update(false);
    pad_output_cancel();
    rl_pad_hw_set(NULL);
}

static void sdl_wake(void)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = g_wake_event;
    SDL_PushEvent(&e);
}

static void on_loop(SDL_MainThreadCallback fn, void *arg)
{
    if (SDL_GetCurrentThreadID() == g_loop)
        fn(arg);
    else
        SDL_RunOnMainThread(fn, arg, true);
}

#define TAG_MAX 8
#define TAG_LEN 64

/** @brief The game's title for this host: the language setting, then the host's preferred languages. */
static const char *app_title(char tags[TAG_MAX][TAG_LEN])
{
    const char *list[TAG_MAX];
    size_t n = 0;
    const char *setting = rl_setting_str("language");
    if (setting && *setting) {
        snprintf(tags[n], TAG_LEN, "%s", setting);
        list[n] = tags[n];
        n++;
    }
    int count = 0;
    SDL_Locale **loc = SDL_GetPreferredLocales(&count);
    for (int i = 0; loc && i < count && n < TAG_MAX; i++) {
        snprintf(tags[n], TAG_LEN, "%s%s%s", loc[i]->language, loc[i]->country ? "_" : "", loc[i]->country ? loc[i]->country : "");
        list[n] = tags[n];
        n++;
    }
    SDL_free(loc);
    return rl_app_title(list, n);
}

/** @brief The line under the game's name on the settings screen: its console, from the run's guest. */
static const char *menu_line(void)
{
    static const struct {
        const char *id, *name;
    } t[] = { { "switch", "Nintendo Switch" }, { "gb", "Game Boy" },     { "gba", "Game Boy Advance" },
              { "nds", "Nintendo DS" },        { "n64", "Nintendo 64" }, { "sms", "Master System" } };
    const char *g = rl_report_info_value("guest");
    for (size_t i = 0; g && i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(g, t[i].id))
            return t[i].name;
    return "";
}

/** @brief Gives the compile screen the game's name and icon (RGBA8 decoded from the program's PNG). */
static void warmup_game(const char *name, SDL_Surface *icon)
{
    SDL_Surface *rgba = icon ? SDL_ConvertSurface(icon, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (!rgba || !SDL_LockSurface(rgba)) {
        rl_warmup_set_game(name, NULL, 0, 0);
        rl_menu_set_game(name, menu_line(), NULL, 0, 0);
        SDL_DestroySurface(rgba);
        return;
    }
    size_t row = (size_t)rgba->w * 4;
    uint8_t *tight = malloc(row * (size_t)rgba->h);
    for (int y = 0; tight && y < rgba->h; y++)
        memcpy(tight + row * (size_t)y, (const uint8_t *)rgba->pixels + (size_t)y * (size_t)rgba->pitch, row);
    rl_warmup_set_game(name, tight, (uint32_t)rgba->w, (uint32_t)rgba->h);
    rl_menu_set_game(name, menu_line(), tight, (uint32_t)rgba->w, (uint32_t)rgba->h);
    free(tight);
    SDL_UnlockSurface(rgba);
    SDL_DestroySurface(rgba);
}

static void set_icon(SDL_Window *sw, const char *title)
{
    size_t n = 0;
    const uint8_t *png = rl_app_icon_png(&n);
    if (!png) {
        warmup_game(title, NULL);
        return;
    }
    SDL_IOStream *io = SDL_IOFromConstMem(png, n);
    SDL_Surface *icon = io ? SDL_LoadPNG_IO(io, true) : NULL;
    if (!icon) {
        rl_log(RL_LOG_WARN, "window", "the game's icon could not be read: %s", SDL_GetError());
        warmup_game(title, NULL);
        return;
    }
    if (!SDL_SetWindowIcon(sw, icon))
        rl_log(RL_LOG_WARN, "window", "SDL could not set the window icon: %s", SDL_GetError());
    warmup_game(title, icon);
    SDL_DestroySurface(icon);
}

typedef struct open_req {
    const char *title;
    uint32_t width, height;
    bool secondary;
    sdl_win *out;
} open_req;

static void do_open(void *p)
{
    open_req *r = p;
    char tags[TAG_MAX][TAG_LEN];
    const char *title = r->title;
    if (!r->secondary) {
        const char *app = app_title(tags);
        if (app)
            title = app;
        SDL_SetAppMetadata(title, NULL, NULL);
    }
    SDL_WindowFlags flags = (g_exts ? SDL_WINDOW_VULKAN : 0) | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef RL_MOBILE
    flags |= SDL_WINDOW_FULLSCREEN;
#else
    bool start_fullscreen = !r->secondary && rl_setting_bool("video.fullscreen");
#endif
    int ww = (int)r->width, wh = (int)r->height;
#ifndef RL_MOBILE
    static const int sizes[][2] = { { 0, 0 }, { 1280, 720 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 } };
    uint32_t ws = rl_setting_enum("video.window_size");
    if (!g_wins && ws > 0 && ws < 5) {
        ww = sizes[ws][0];
        wh = sizes[ws][1];
    }
#endif
    SDL_Window *sw = SDL_CreateWindow(title, ww, wh, flags);
    if (!sw) {
        rl_log(RL_LOG_ERROR, "window", "SDL could not open a window: %s", SDL_GetError());
        return;
    }
    if (!r->secondary)
    #ifndef RL_MOBILE
    if (start_fullscreen)
        fullscreen_on(sw, true);
#endif
    set_icon(sw, title);
    sdl_win *w = calloc(1, sizeof *w);
    if (!w)
        rl_stop("sdl", "cannot allocate window state");
    w->fit = RL_PRESENT_DEFAULT_FIT;
    w->head.b = &g_sdl;
    w->head.extra = r->secondary;
    w->w = sw;
    w->id = SDL_GetWindowID(sw);
    pixel_size(w);
    SDL_LockMutex(g_lock);
    w->next = g_wins;
    g_wins = w;
    SDL_UnlockMutex(g_lock);
    r->out = w;
}

static bool pad_upload(sdl_win *w)
{
    uint32_t ow = 0, oh = 0;
    int32_t dirty[4];
    const uint8_t *px = rl_touchpad_pixels(&ow, &oh, dirty);
    return overlay_upload(w, &w->ov, &w->ow, &w->oh, px, ow, oh, dirty);
}

#if defined(__APPLE__) || defined(RL_SDL_PREPARE_PRESENT)
/** @brief Prepare Metal resources on SDL's thread without submitting a picture. */
static void prepare_renderer(void *arg)
{
    (void)renderer_open(arg);
}

/** @brief Compile the texture and overlay paths offscreen while audio starts. The window may have closed. */
static void prepare_textures(void *arg)
{
    sdl_win *w = find((SDL_WindowID)(uintptr_t)arg);
    if (!w || !w->r)
        return;
    bool pad = rl_touchpad_wanted() && pad_upload(w);
    SDL_Texture *target = SDL_CreateTexture(w->r, SDL_PIXELFORMAT_BGRA32, SDL_TEXTUREACCESS_TARGET, 1, 1);
    SDL_Texture *rgb = SDL_CreateTexture(w->r, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, 1, 1);
    if (target && rgb && SDL_SetRenderTarget(w->r, target)) {
        const uint8_t pixel[3] = { 0, 0, 0 };
        SDL_UpdateTexture(rgb, NULL, pixel, 3);
        SDL_SetTextureScaleMode(rgb, SDL_SCALEMODE_NEAREST);
        SDL_RenderTexture(w->r, rgb, NULL, NULL);
        if (pad)
            SDL_RenderTexture(w->r, w->ov, NULL, NULL);
        SDL_FlushRenderer(w->r);
        SDL_SetRenderTarget(w->r, NULL);
    }
    if (rgb)
        SDL_DestroyTexture(rgb);
    if (target)
        SDL_DestroyTexture(target);
}
#endif

static rl_window *sdl_open(const char *title, uint32_t width, uint32_t height)
{
    open_req r = { .title = title, .width = width, .height = height };
    on_loop(do_open, &r);
    return r.out ? &r.out->head : NULL;
}

#if !defined(RL_MOBILE) && !defined(__EMSCRIPTEN__)
static rl_window *sdl_open_secondary(const char *title, uint32_t width, uint32_t height)
{
    open_req r = {.title = title, .width = width, .height = height, .secondary = true};
    on_loop(do_open, &r);
    return r.out ? &r.out->head : NULL;
}
#endif

static void do_close(void *p)
{
    sdl_win *w = p;
    if (!w->head.extra) {
        pad_output_focus(false);
        pad_output_cancel();
    }
    if (g_grab == w)
        mouse_release();
    SDL_LockMutex(g_lock);
    for (sdl_win **pp = &g_wins; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            break;
        }
    SDL_UnlockMutex(g_lock);
    if (!w->head.extra)
        awake_update(true);
    if (w->t)
        SDL_DestroyTexture(w->t);
    if (w->ov)
        SDL_DestroyTexture(w->ov);
    if (w->menu)
        SDL_DestroyTexture(w->menu);
    if (w->te)
        SDL_DestroyTexture(w->te);
    if (w->warmup)
        SDL_DestroyTexture(w->warmup);
    if (w->stereo_ui)
        SDL_DestroyTexture(w->stereo_ui);
    if (w->r)
        SDL_DestroyRenderer(w->r);
    SDL_DestroyWindow(w->w);
    free(w->overlay_sbs.px);
    free(w->warmup_sbs.px);
    free(w->text_sbs.px);
    free(w->fps_sbs.px);
    free(w);
}

static void cancel_surface_requests(sdl_win *w);

static void sdl_close(rl_window *h)
{
    if (!h)
        return;
    sdl_win *w = (sdl_win *)h;
    cancel_surface_requests(w);
    rl_present_close(w->pres);
    w->pres = NULL;
    on_loop(do_close, h);
}

static void sdl_size(rl_window *h, uint32_t *width, uint32_t *height)
{
    sdl_win *w = (sdl_win *)h;
    *width = __atomic_load_n(&w->width, __ATOMIC_RELAXED);
    *height = __atomic_load_n(&w->height, __ATOMIC_RELAXED);
}

static void sdl_screen(rl_window *h, uint32_t *width, uint32_t *height)
{
    sdl_win *w = (sdl_win *)h;
    *width = __atomic_load_n(&w->screen_w, __ATOMIC_RELAXED);
    *height = __atomic_load_n(&w->screen_h, __ATOMIC_RELAXED);
}

static SDL_SpinLock g_display_names_lock;
static char g_display_names[64][128];
static uint32_t g_display_name_count;

static void refresh_display_names(void)
{
    char names[64][128];
    uint32_t count = 0;
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n);
    SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; ids && i < n && count < 64; i++) {
            if ((ids[i] == primary) != (pass == 0))
                continue;
            const char *name = SDL_GetDisplayName(ids[i]);
            if (!name || !*name || strlen(name) >= sizeof names[0])
                continue;
            uint32_t k = 0;
            while (k < count && strcmp(names[k], name))
                k++;
            if (k == count)
                snprintf(names[count++], sizeof names[0], "%s", name);
        }
    SDL_free(ids);
    SDL_LockSpinlock(&g_display_names_lock);
    memcpy(g_display_names, names, count * sizeof names[0]);
    g_display_name_count = count;
    SDL_UnlockSpinlock(&g_display_names_lock);
}

static uint32_t sdl_display_names(char (*names)[128], uint32_t max)
{
    SDL_LockSpinlock(&g_display_names_lock);
    uint32_t count = g_display_name_count < max ? g_display_name_count : max;
    memcpy(names, g_display_names, count * sizeof names[0]);
    SDL_UnlockSpinlock(&g_display_names_lock);
    return count;
}

static void sdl_desktop(uint32_t *width, uint32_t *height)
{
    const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    float d = mode && mode->pixel_density > 0 ? mode->pixel_density : 1;
    *width = mode && mode->w > 0 ? (uint32_t)((float)mode->w * d) : 0;
    *height = mode && mode->h > 0 ? (uint32_t)((float)mode->h * d) : 0;
}

static uint32_t sdl_refresh_mhz(rl_window *h) { return __atomic_load_n(&((sdl_win *)h)->screen_mhz, __ATOMIC_RELAXED); }

static const char *const *sdl_vulkan_extensions(void) { return g_exts; }

static void *sdl_vulkan_gipa(void)
{
#ifdef __ANDROID__
    return rl_hostlib_vulkan_gipa();
#else
    SDL_FunctionPointer f = SDL_Vulkan_GetVkGetInstanceProcAddr();
    void *p;
    memcpy(&p, &f, sizeof p);
    return p;
#endif
}

typedef struct surface_req {
    sdl_win *w;
    void (*run)(struct surface_req *);
    void *instance;
    uint64_t surface;
    SDL_Semaphore *finished;
    struct surface_req *next;
    rlvk_result result;
#ifdef __ANDROID__
    ASurfaceControl *layer;
    uint32_t hz;
#endif
} surface_req;

static void request_surface_work(surface_req *r);

#ifdef __ANDROID__
static void do_layer(surface_req *r)
{
    ANativeWindow *nw = SDL_GetPointerProperty(SDL_GetWindowProperties(r->w->w), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);
    if (nw)
        r->layer = ASurfaceControl_createFromWindow(nw, "relift-present");
}

static ASurfaceControl *sdl_layer(rl_window *h)
{
    surface_req r = { .w = (sdl_win *)h, .run = do_layer };
    request_surface_work(&r);
    return r.layer;
}

static void do_source_rate(surface_req *r)
{
    ANativeWindow *nw = SDL_GetPointerProperty(SDL_GetWindowProperties(r->w->w), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);
    if (nw) {
        int rc = ANativeWindow_setFrameRate(nw, (float)r->hz, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
        rl_log(rc ? RL_LOG_WARN : RL_LOG_INFO, "window", "Android fixed source %u Hz: %d", r->hz, rc);
    }
}

static void sdl_source_rate(rl_window *h, uint32_t hz)
{
    surface_req r = { .w = (sdl_win *)h, .run = do_source_rate, .hz = hz };
    request_surface_work(&r);
}
#endif

static void make_window_surface(surface_req *r)
{
#ifdef __ANDROID__
    void *nw = SDL_GetPointerProperty(SDL_GetWindowProperties(r->w->w), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);
    r->result = nw ? rl_android_vulkan_surface(nw, r->instance, &r->surface) : RLVK_NOT_READY;
#else
    VkSurfaceKHR s = 0;
    SDL_WindowFlags flags = SDL_GetWindowFlags(r->w->w);
    if (!(flags & SDL_WINDOW_VULKAN)) {
        r->result = RLVK_ERROR_EXTENSION_NOT_PRESENT;
    } else if (SDL_Vulkan_CreateSurface(r->w->w, (VkInstance)r->instance, NULL, &s)) {
        r->result = RLVK_SUCCESS;
        memcpy(&r->surface, &s, sizeof r->surface);
    } else {
        rl_log(RL_LOG_DEBUG, "window", "SDL could not create a Vulkan surface: %s", SDL_GetError());
        r->result = flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN) ? RLVK_NOT_READY : RLVK_ERROR_UNKNOWN;
    }
#endif
}

static void service_surface_requests(void)
{
    SDL_LockMutex(g_lock);
    for (sdl_win *w = g_wins; w; w = w->next)
        while (w->surface_requests) {
            surface_req *r = w->surface_requests;
            w->surface_requests = r->next;
            r->run(r);
            SDL_SignalSemaphore(r->finished);
        }
    SDL_UnlockMutex(g_lock);
}

static void cancel_surface_requests(sdl_win *w)
{
    SDL_LockMutex(g_lock);
    w->surface_closed = true;
    while (w->surface_requests) {
        surface_req *r = w->surface_requests;
        w->surface_requests = r->next;
        r->result = RLVK_ERROR_SURFACE_LOST_KHR;
        SDL_SignalSemaphore(r->finished);
    }
    SDL_UnlockMutex(g_lock);
}

static void request_surface_work(surface_req *r)
{
    sdl_win *w = r->w;
    bool main = SDL_GetCurrentThreadID() == g_loop;
    r->result = RLVK_ERROR_SURFACE_LOST_KHR;
    if (!main)
        r->finished = SDL_CreateSemaphore(0);
    SDL_LockMutex(g_lock);
    bool queued = false;
    if (!w->surface_closed) {
        if (main) {
            r->run(r);
        } else if (!r->finished) {
            r->result = RLVK_ERROR_OUT_OF_HOST_MEMORY;
        } else {
            r->next = w->surface_requests;
            w->surface_requests = r;
            queued = true;
        }
    }
    SDL_UnlockMutex(g_lock);
    if (queued) {
        sdl_wake();
        SDL_WaitSemaphore(r->finished);
        SDL_LockMutex(g_lock);
        SDL_UnlockMutex(g_lock);
    }
    if (r->finished)
        SDL_DestroySemaphore(r->finished);
}

static int32_t sdl_vulkan_surface(rl_window *h, void *instance, uint64_t *surface)
{
    surface_req r = { .w = (sdl_win *)h, .run = make_window_surface, .instance = instance };
    request_surface_work(&r);
    *surface = r.surface;
    return r.result;
}

typedef struct present_req {
    sdl_win *w;
    const uint8_t *rgb;
    uint32_t width, height, shown_w, shown_h;
} present_req;

/** @brief Sets the texture's sampling by rl_post_sampling for a w by h texture drawn at dw by dh (float pixels). */
static void sample(sdl_win *w, uint32_t tw, uint32_t th, float dw, float dh)
{
    int m = rl_post_sampling(tw, th, dw > 0 ? (uint32_t)(dw + 0.5f) : 0, dh > 0 ? (uint32_t)(dh + 0.5f) : 0);
    if (m == w->sampling)
        return;
    w->sampling = m;
    SDL_SetTextureScaleMode(w->t, m == RL_POST_SAMPLE_SHARP    ? SHARP_SCALE
                                  : m == RL_POST_SAMPLE_LINEAR ? SDL_SCALEMODE_LINEAR
                                                               : SDL_SCALEMODE_NEAREST);
}

static void picture_logical(sdl_win *w, bool on)
{
    SDL_SetRenderLogicalPresentation(w->r, on ? (int)w->lw : 0, on ? (int)w->lh : 0,
                                     !on ? SDL_LOGICAL_PRESENTATION_DISABLED
                                         : w->integer ? SDL_LOGICAL_PRESENTATION_INTEGER_SCALE
                                                      : SDL_LOGICAL_PRESENTATION_LETTERBOX);
}

/** @brief Uploads a premultiplied overlay, updating only its dirty rectangle when possible. */
static bool overlay_upload(sdl_win *w, SDL_Texture **tex, uint32_t *tw, uint32_t *th, const uint8_t *px,
                           uint32_t ow, uint32_t oh, const int32_t dirty[4])
{
    if (!px)
        return false;
    if (!*tex || *tw != ow || *th != oh) {
        if (*tex)
            SDL_DestroyTexture(*tex);
        *tex = SDL_CreateTexture(w->r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, (int)ow, (int)oh);
        if (!*tex)
            return false;
        SDL_SetTextureBlendMode(*tex, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
        *tw = ow;
        *th = oh;
        SDL_UpdateTexture(*tex, NULL, px, (int)(ow * 4));
    } else if (dirty[2] > 0 && dirty[3] > 0) {
        SDL_Rect r = { dirty[0], dirty[1], dirty[2], dirty[3] };
        SDL_UpdateTexture(*tex, &r, px + ((size_t)dirty[1] * ow + (size_t)dirty[0]) * 4, (int)(ow * 4));
    }
    return true;
}

static bool renderer_open(sdl_win *w)
{
    if (w->no_renderer)
        return false;
    if (!w->r) {
        w->r = SDL_CreateRenderer(w->w, NULL);
        if (!w->r) {
            rl_log(RL_LOG_ERROR, "window", "SDL could not make a renderer: %s", SDL_GetError());
            w->no_renderer = true;
            return false;
        }
    }
    return true;
}

static void do_present(void *p)
{
    present_req *q = p;
    sdl_win *w = q->w;
    if (!renderer_open(w))
        return;
    if (!w->t || w->tw != q->width || w->th != q->height) {
        if (w->t)
            SDL_DestroyTexture(w->t);
        w->t = SDL_CreateTexture(w->r, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, (int)q->width, (int)q->height);
        if (!w->t) {
            rl_log(RL_LOG_ERROR, "window", "SDL could not make a texture: %s", SDL_GetError());
            w->no_renderer = true;
            return;
        }
        SDL_SetTextureScaleMode(w->t, SDL_SCALEMODE_NEAREST);
        w->sampling = RL_POST_SAMPLE_NEAREST;
        w->tw = q->width;
        w->th = q->height;
        w->logical = false;
    }
    if (w->lw != q->shown_w || w->lh != q->shown_h) {
        w->lw = q->shown_w;
        w->lh = q->shown_h;
        w->logical = false;
    }
    bool integer = rl_post_integer(w->fit);
    if (integer != w->integer) {
        w->integer = integer;
        w->logical = false;
    }
    SDL_UpdateTexture(w->t, NULL, q->rgb, (int)(q->width * 3));
    SDL_LockMutex(g_te.lock);
    bool te_here = g_te.on && g_te.w == w;
    if (te_here && !g_te.under) {
        g_te.under = malloc((size_t)q->width * q->height * 4);
        if (g_te.under) {
            for (size_t i = 0; i < (size_t)q->width * q->height; i++) {
                memcpy(g_te.under + i * 4, q->rgb + i * 3, 3);
                g_te.under[i * 4 + 3] = 255;
            }
            g_te.uw = q->width;
            g_te.uh = q->height;
            g_te.dirty = true;
        }
    }
    SDL_UnlockMutex(g_te.lock);
    if (te_here) {
        te_draw();
        return;
    }
    bool pad = rl_touchpad_wanted();
    if (w->logical == pad) {
        picture_logical(w, !pad);
        w->logical = !pad;
    }
    SDL_FRect at = { 0 };
    if (pad) {
        rl_touchpad_tick(rl_clock_ns());
        int32_t pic[4];
        rl_touchpad_picture(pic);
        at = (SDL_FRect){ (float)pic[0], (float)pic[1], (float)pic[2], (float)pic[3] };
    } else {
        SDL_GetRenderLogicalPresentationRect(w->r, &at);
    }
    sample(w, q->width, q->height, at.w, at.h);
    SDL_SetRenderDrawColor(w->r, 0, 0, 0, 255);
    SDL_RenderClear(w->r);
    SDL_RenderTexture(w->r, w->t, NULL, pad ? &at : NULL);

    uint32_t ow = 0, oh = 0;
    int32_t dirty[4];
    rl_window_stereo mode = stereo_mode(w);
    uint32_t W = __atomic_load_n(&w->width, __ATOMIC_RELAXED), H = __atomic_load_n(&w->height, __ATOMIC_RELAXED);
    bool overlay = true;
    bool menu_drawn = false;
    SDL_Texture *ui = NULL;
    if (!w->head.extra && mode != RL_STEREO_OFF) {
        const uint8_t *px = window_pixels(w, rl_clock_ns(), &ow, &oh, dirty, overlay_width(mode, W), H, &overlay);
        if (px && w->stereo_ui_source != px) {
            dirty[0] = dirty[1] = 0;
            dirty[2] = (int32_t)ow;
            dirty[3] = (int32_t)oh;
        }
        w->stereo_ui_source = px;
        menu_drawn = overlay_upload(w, &w->stereo_ui, &w->stereo_ui_w, &w->stereo_ui_h, px, ow, oh, dirty);
        ui = w->stereo_ui;
    } else {
        w->stereo_ui_source = NULL;
        const uint8_t *menu = w->head.extra ? NULL : rl_menu_pixels(&ow, &oh, dirty);
        menu_drawn = overlay_upload(w, &w->menu, &w->menu_w, &w->menu_h, menu, ow, oh, dirty);
        ui = w->menu;
    }
    if (menu_drawn) {
        /* The menu is laid out against the whole window, including the game's letterbox bars. */
        if (w->logical)
            picture_logical(w, false);
        if (overlay)
            render_overlay(w, ui, W, H);
        else
            SDL_RenderTexture(w->r, ui, NULL, NULL);
    } else if (pad && pad_upload(w)) {
        SDL_RenderTexture(w->r, w->ov, NULL, NULL);
    }
    SDL_RenderPresent(w->r);
    if (menu_drawn && w->logical)
        picture_logical(w, true);
}

/** @brief Where the on-screen controller puts the picture, while it is in use. */
static bool pad_place(void *user, int32_t rect[4])
{
    (void)user;
    if (!rl_touchpad_wanted())
        return false;
    rl_touchpad_picture(rect);
    return true;
}

/**
 * @brief The compile screen's corner card laid over the on-screen controller's pixels (premultiplied over) in one
 * buffer, since a presenter takes one overlay. Returns the buffer, or NULL when the controller's pixels do not match
 * the card's view.
 */
static const uint8_t *wu_over_pad(uint64_t now_ns, const uint8_t *card, uint32_t cw, uint32_t ch, const int32_t cd[4],
                                  uint32_t *width, uint32_t *height, int32_t dirty[4])
{
    rl_touchpad_tick(now_ns);
    uint32_t pw = 0, ph = 0;
    int32_t pd[4];
    const uint8_t *pad = rl_touchpad_pixels(&pw, &ph, pd);
    if (!pad || pw != cw || ph != ch)
        return NULL;
    size_t bytes = (size_t)cw * ch * 4;
    bool fresh = bytes != g_wu.comp_cap;
    if (fresh) {
        uint8_t *g = realloc(g_wu.comp, bytes);
        if (!g)
            return NULL;
        g_wu.comp = g;
        g_wu.comp_cap = bytes;
    }
    *width = cw;
    *height = ch;
    memset(dirty, 0, 4 * sizeof *dirty);
    if (!fresh && !(pd[2] > 0 && pd[3] > 0) && !(cd[2] > 0 && cd[3] > 0))
        return g_wu.comp;
    memcpy(g_wu.comp, pad, bytes);
    int32_t ext[4];
    rl_warmup_extent(ext);
    for (int32_t y = ext[1]; y < ext[3] && y < (int32_t)ch; y++)
        for (int32_t x = ext[0]; x < ext[2] && x < (int32_t)cw; x++) {
            size_t at = ((size_t)y * cw + (size_t)x) * 4;
            uint32_t a = card[at + 3];
            if (!a)
                continue;
            for (int k = 0; k < 4; k++)
                g_wu.comp[at + (size_t)k] = (uint8_t)(card[at + (size_t)k] + g_wu.comp[at + (size_t)k] * (255 - a) / 255);
        }
    dirty[2] = (int32_t)cw;
    dirty[3] = (int32_t)ch;
    return g_wu.comp;
}

/**
 * @brief The window's overlay, its time moved on first: the compile screen's corner card while it shows (over the
 * on-screen controller when that is in use), else the controller; NULL when neither is.
 */
static const uint8_t *base_pixels(sdl_win *w, uint64_t now_ns, uint32_t *width, uint32_t *height, int32_t dirty[4],
                                  uint32_t vw, uint32_t vh, bool *overlay)
{
    *overlay = true;
    if (w && !w->head.extra && rl_menu_state() != RL_MENU_CLOSED) {
        const uint8_t *m = rl_menu_pixels(width, height, dirty);
        if (m)
            return m;
    }
    if (w && !w->head.extra && rl_warmup_active() && !rl_warmup_blocking()) {
        rl_warmup_view(vw, vh);
        uint32_t cw = 0, ch = 0;
        int32_t cd[4];
        const uint8_t *card = rl_warmup_pixels(now_ns, &cw, &ch, cd);
        if (card) {
            if (stereo_mode(w) == RL_STEREO_OFF && rl_touchpad_wanted()) {
                const uint8_t *both = wu_over_pad(now_ns, card, cw, ch, cd, width, height, dirty);
                if (both)
                    return both;
            }
            *width = cw;
            *height = ch;
            memcpy(dirty, cd, sizeof cd);
            return card;
        }
    }
    if (!rl_touchpad_wanted())
        return NULL;
    *overlay = false;
    rl_touchpad_tick(now_ns);
    return rl_touchpad_pixels(width, height, dirty);
}

/**
 * @brief The window's overlay with the FPS counter's card over it (premultiplied over) in one buffer, since a presenter
 * takes one overlay: the menu, the compile screen or the controller from base_pixels, or the card alone.
 */
static const uint8_t *window_pixels(sdl_win *w, uint64_t now_ns, uint32_t *width, uint32_t *height,
                                    int32_t dirty[4], uint32_t vw, uint32_t vh, bool *overlay)
{
    uint32_t bw = 0, bh = 0;
    int32_t bd[4] = { 0 };
    const uint8_t *base = base_pixels(w, now_ns, &bw, &bh, bd, vw, vh, overlay);
    bool stereo_pad = !*overlay && base && stereo_mode(w) != RL_STEREO_OFF;
    int32_t cd[4] = { 0 };
    const uint8_t *card = w && !w->head.extra ? rl_fps_pixels(now_ns, vw, vh, cd) : NULL;
    if (stereo_pad && card) {
        card = vh == bh ? pack_stereo(&w->fps_sbs, card, vw, bw, bh, 4, 4, cd) : NULL;
        vw = bw;
        vh = bh;
    } else if (w) {
        w->fps_sbs.source = NULL;
    }
    if (!card) {
        g_wu.fps_base = NULL;
        *width = bw;
        *height = bh;
        memcpy(dirty, bd, sizeof bd);
        return base;
    }
    if (!base || bw != vw || bh != vh) {
        g_wu.fps_base = NULL;
        *width = vw;
        *height = vh;
        memcpy(dirty, cd, sizeof cd);
        return card;
    }
    size_t bytes = (size_t)vw * vh * 4;
    bool fresh = bytes != g_wu.fps_cap || g_wu.fps_base != base;
    if (fresh) {
        uint8_t *g = realloc(g_wu.fps, bytes);
        if (!g) {
            *width = bw;
            *height = bh;
            memcpy(dirty, bd, sizeof bd);
            return base;
        }
        g_wu.fps = g;
        g_wu.fps_cap = bytes;
    }
    g_wu.fps_base = base;
    *width = vw;
    *height = vh;
    memset(dirty, 0, 4 * sizeof *dirty);
    if (!fresh && !(bd[2] > 0 && bd[3] > 0) && !(cd[2] > 0 && cd[3] > 0))
        return g_wu.fps;
    memcpy(g_wu.fps, base, bytes);
    int32_t ext[4];
    rl_fps_extent(ext);
    if (stereo_pad) {
        ext[0] = 0;
        ext[2] = (int32_t)vw;
    }
    for (int32_t y = ext[1]; y < ext[3] && y < (int32_t)vh; y++)
        for (int32_t x = ext[0]; x < ext[2] && x < (int32_t)vw; x++) {
            size_t at = ((size_t)y * vw + (size_t)x) * 4;
            uint32_t a = card[at + 3];
            if (!a)
                continue;
            for (int k = 0; k < 4; k++)
                g_wu.fps[at + (size_t)k] = (uint8_t)(card[at + (size_t)k] + g_wu.fps[at + (size_t)k] * (255 - a) / 255);
        }
    dirty[2] = (int32_t)vw;
    dirty[3] = (int32_t)vh;
    return g_wu.fps;
}

static const uint8_t *pad_pixels(void *user, uint64_t now_ns, uint32_t *width, uint32_t *height, int32_t dirty[4])
{
    sdl_win *w = user;
    uint32_t W = __atomic_load_n(&w->width, __ATOMIC_RELAXED), H = __atomic_load_n(&w->height, __ATOMIC_RELAXED);
    rl_window_stereo mode = stereo_mode(w);
    uint32_t eye = overlay_width(mode, W);
    bool overlay;
    const uint8_t *px = window_pixels(w, now_ns, width, height, dirty, eye, H, &overlay);
    if (!overlay || mode == RL_STEREO_OFF || W < 2) {
        w->overlay_sbs.source = NULL;
        return px;
    }
    if (*width != eye || *height != H) {
        w->overlay_sbs.source = NULL;
        return NULL;
    }
    *width = W;
    return pack_stereo(&w->overlay_sbs, px, eye, W, H, 4, 4, dirty);
}

/**
 * @brief The window's presenter, opened with the first ask unless the host has no Vulkan device with swapchains (the
 * renderer shows the frames). The on-screen controller is the presenter's overlay, drawn over the picture on the GPU.
 */
static rl_present *sdl_presenter(rl_window *h)
{
    sdl_win *w = (sdl_win *)h;
    if (!w->pres_tried) {
        w->pres_tried = true;
        if (g_exts) {
            w->pres = rl_present_open(h);
            if (w->pres) {
                rl_present_set_fit(w->pres, w->fit);
                rl_present_overlay ov = { .place = pad_place, .pixels = pad_pixels, .user = w };
                rl_present_set_overlay(w->pres, &ov);
            } else {
                __atomic_store_n(&w->pres_unavailable, true, __ATOMIC_RELEASE);
            }
        }
#if defined(__APPLE__) || defined(RL_SDL_PREPARE_PRESENT)
        if (!w->pres && h->prepare_rgb) {
            on_loop(prepare_renderer, w);
            SDL_RunOnMainThread(prepare_textures, (void *)(uintptr_t)w->id, false);
        }
#endif
    }
    return w->pres;
}

static void sdl_present_rgb(rl_window *h, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t shown_w,
                            uint32_t shown_h)
{
    sdl_win *w = (sdl_win *)h;
    if (stereo_mode(w) != RL_STEREO_OFF) {
        __atomic_store_n(&w->stereo_frame_w, shown_w, __ATOMIC_RELAXED);
        __atomic_store_n(&w->stereo_frame_h, shown_h, __ATOMIC_RELAXED);
    }
    rl_present *p = sdl_presenter(h);
    if (p) {
        uint32_t ww = 0, wh = 0;
        sdl_size(h, &ww, &wh);
        rl_present_frame(p, rgb, width, height, shown_w, shown_h, w->fit, ww, wh, NULL);
        return;
    }
    present_req q = {
        .w = w, .rgb = rgb, .width = width, .height = height, .shown_w = shown_w, .shown_h = shown_h
    };
    on_loop(do_present, &q);
}

typedef struct point_req {
    sdl_win *w;
    float x, y;
    uint32_t fx, fy;
    bool ok;
} point_req;

static void do_point(void *p)
{
    point_req *q = p;
    if (g_wins && g_wins->next && SDL_GetMouseFocus() != q->w->w)
        return;
    float u, v;
    uint32_t fw, fh;
    if (picture_point(q->w, q->x, q->y, &u, &v, &fw, &fh) != PICTURE_INSIDE)
        return;
    if (stereo_mode(q->w) != RL_STEREO_OFF) {
        fw = __atomic_load_n(&q->w->stereo_frame_w, __ATOMIC_RELAXED);
        fh = __atomic_load_n(&q->w->stereo_frame_h, __ATOMIC_RELAXED);
    }
    q->fx = (uint32_t)(u * (float)fw);
    q->fy = (uint32_t)(v * (float)fh);
    q->ok = q->fx < fw && q->fy < fh;
}

static bool sdl_frame_point(rl_window *h, int32_t x, int32_t y, uint32_t *fx, uint32_t *fy)
{
    point_req q = { .w = (sdl_win *)h, .x = (float)x + 0.5f, .y = (float)y + 0.5f };
    on_loop(do_point, &q);
    if (q.ok) {
        *fx = q.fx;
        *fy = q.fy;
    }
    return q.ok;
}

typedef struct fit_req {
    sdl_win *w;
    bool fit;
} fit_req;

static void do_fit(void *p)
{
    fit_req *q = p;
    if (q->w->fit != q->fit) {
        q->w->fit = q->fit;
        q->w->logical = false;
        if (q->w->pres)
            rl_present_set_fit(q->w->pres, q->fit);
    }
}

static void sdl_set_fit(rl_window *h, bool fit)
{
    fit_req q = { .w = (sdl_win *)h, .fit = fit };
    on_loop(do_fit, &q);
}

typedef struct stereo_req {
    sdl_win *w;
    rl_window_stereo mode;
} stereo_req;

static void do_stereo(void *p)
{
    const stereo_req *q = p;
    sdl_win *w = q->w;
    if (w->head.extra || stereo_mode(w) == q->mode)
        return;
    __atomic_store_n(&w->stereo, q->mode, __ATOMIC_RELEASE);
    w->menu_w = 0;
    uint32_t width = __atomic_load_n(&w->width, __ATOMIC_RELAXED);
    uint32_t height = __atomic_load_n(&w->height, __ATOMIC_RELAXED);
    float scale = SDL_GetWindowDisplayScale(w->w);
    if (scale <= 0)
        scale = SDL_GetWindowPixelDensity(w->w);
    menu_view(w, width, height, scale > 0 ? scale : 1);
}

static void sdl_set_stereo(rl_window *h, rl_window_stereo mode)
{
    if (mode != RL_STEREO_OFF && mode != RL_STEREO_FULL && mode != RL_STEREO_HALF)
        return;
    stereo_req q = { .w = (sdl_win *)h, .mode = mode };
    on_loop(do_stereo, &q);
}

#ifdef __ANDROID__
static uint32_t sdl_display_count(void) { return rl_android_display_count(); }

static rl_window *sdl_open_display(uint32_t index) { return rl_android_display_open(index); }
#endif

static const rl_window_backend g_sdl = {
    .name = "SDL3",
    .init = sdl_init,
    .run = sdl_run,
    .wake = sdl_wake,
    .open = sdl_open,
    .close = sdl_close,
    .size = sdl_size,
    .vulkan_extensions = sdl_vulkan_extensions,
    .vulkan_gipa = sdl_vulkan_gipa,
    .vulkan_surface = sdl_vulkan_surface,
    .present_rgb = sdl_present_rgb,
    .presenter = sdl_presenter,
    .screen = sdl_screen,
    .display_names = sdl_display_names,
    .desktop = sdl_desktop,
#ifdef __ANDROID__
    .create_layer = sdl_layer,
    .source_rate = sdl_source_rate,
#endif
    .refresh_mhz = sdl_refresh_mhz,
    .frame_point = sdl_frame_point,
#if !defined(RL_MOBILE) && !defined(__EMSCRIPTEN__)
    .open_secondary = sdl_open_secondary,
#endif
    .set_fit = sdl_set_fit,
    .set_stereo = sdl_set_stereo,
#ifdef __ANDROID__
    .display_count = sdl_display_count,
    .open_display = sdl_open_display,
#endif
};

const rl_window_backend *rl_host_window_backend(void) { return &g_sdl; }
