/**
 * @file offscreen.c
 * @brief The offscreen window backend (`video=offscreen`): one window without a display. Its surface and swapchain
 * are relift's own (a virtual display on any driver: device images and a refresh clock), so the presenter, the
 * picture passes, frame generation and their pacing run as in a window, and headless runs and tests measure them;
 * nothing is shown. RELIFT_OFFSCREEN_HZ (default 120) is the virtual display's refresh rate. FIFO shows each present
 * at the next free refresh and blocks while one waits, mailbox shows the newest at each refresh, immediate at once.
 * Every 5 s the log says what the display showed: pictures a second, the time between them and the refreshes that
 * showed no new picture.
 */
#include <relift/warmup.h>
#include <relift/window.h>

#include "core.h"
#include "present.h"
#include "vkdev.h"
#include "vkmin.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct off_win {
    rl_window head;
    uint32_t w, h;
    rl_present *pres;
} off_win;

static off_win g_win;
static bool g_open;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static bool g_woken;

static bool g_still;

static void off_base(bool on)
{
    pthread_mutex_lock(&g_lock);
    g_still = on;
    if (!on && g_win.pres)
        rl_present_still(g_win.pres, NULL, 0, 0);
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

static int off_init(void)
{
    const rl_warmup_host host = { .base = off_base };
    rl_warmup_set_host(&host);
    return 0;
}

static void off_run(bool (*done)(void *user), void *user)
{
    pthread_mutex_lock(&g_lock);
    while (!done(user)) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += 50000000L;
        if (t.tv_nsec >= 1000000000L) {
            t.tv_sec++;
            t.tv_nsec -= 1000000000L;
        }
        if (!g_woken)
            pthread_cond_timedwait(&g_cond, &g_lock, &t);
        g_woken = false;
        if (g_still && g_win.pres)
            rl_present_warmup(g_win.pres, g_win.w, g_win.h);
    }
    g_still = false;
    pthread_mutex_unlock(&g_lock);
    rl_warmup_set_host(NULL);
}

static void off_wake(void)
{
    pthread_mutex_lock(&g_lock);
    g_woken = true;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

static rl_window *off_open(const char *title, uint32_t width, uint32_t height)
{
    (void)title;
    pthread_mutex_lock(&g_lock);
    rl_window *w = NULL;
    if (!g_open) {
        g_open = true;
        g_win.w = width ? width : 1280;
        g_win.h = height ? height : 720;
        g_win.head.b = rl_offscreen_backend();
        w = &g_win.head;
    }
    pthread_mutex_unlock(&g_lock);
    if (w)
        rl_log(RL_LOG_INFO, "window", "offscreen window %ux%u (nothing is shown)", g_win.w, g_win.h);
    return w;
}

static void off_close(rl_window *w)
{
    (void)w;
    pthread_mutex_lock(&g_lock);
    rl_present *p = g_win.pres;
    g_win.pres = NULL;
    g_open = false;
    pthread_mutex_unlock(&g_lock);
    if (p)
        rl_present_close(p);
}

static void off_size(rl_window *w, uint32_t *width, uint32_t *height)
{
    (void)w;
    *width = g_win.w;
    *height = g_win.h;
}

static const char *const *off_exts(void)
{
    static const char *const exts[] = { "VK_KHR_surface", NULL };
    return exts;
}

/** @brief The virtual surface's handle: never a driver's object, only the virtual functions see it. */
#define SURFACE 0x0ff5c4eeu

static int32_t off_surface(rl_window *w, void *instance, uint64_t *surface)
{
    (void)w;
    (void)instance;
    *surface = SURFACE;
    return 0;
}

static uint32_t off_refresh_mhz(rl_window *w);

/* ------------------------------------------------------------------------------------------------ virtual display */

#define MAX_IMAGES 8u
#define STATS_NS 5000000000ll
#define SHOWN_MAX 4096u

typedef struct vswap {
    rlvk_handle images[MAX_IMAGES], memory[MAX_IMAGES];
    uint32_t n, next;
    int32_t mode;
} vswap;

/** @brief The real device functions the virtual ones call, and the display's clock. */
static struct {
    const rlvk_dev *d;
    pthread_mutex_t mu;
    int64_t t0, last_shown, since;
    uint32_t shown, repeats, replaced, n;
    int32_t gap_us[SHOWN_MAX];
} V = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void RLVK_CALL v_destroy_surface(rlvk_handle instance, rlvk_handle surface, const void *a)
{
    (void)instance;
    (void)surface;
    (void)a;
}

static rlvk_result RLVK_CALL v_support(rlvk_handle phys, uint32_t family, rlvk_handle surface, uint32_t *ok)
{
    (void)phys;
    (void)family;
    *ok = surface == SURFACE;
    return RLVK_SUCCESS;
}

static rlvk_result RLVK_CALL v_caps(rlvk_handle phys, rlvk_handle surface, rlvk_surface_capabilities *c)
{
    (void)phys;
    (void)surface;
    memset(c, 0, sizeof *c);
    c->minImageCount = 2;
    c->maxImageCount = MAX_IMAGES;
    c->currentExtent.width = g_win.w;
    c->currentExtent.height = g_win.h;
    c->minImageExtent = c->currentExtent;
    c->maxImageExtent = c->currentExtent;
    c->maxImageArrayLayers = 1;
    c->supportedTransforms = c->currentTransform = RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->supportedCompositeAlpha = RLVK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedUsageFlags = RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             0x10u /* COLOR_ATTACHMENT */ | RLVK_IMAGE_USAGE_STORAGE_BIT;
    return RLVK_SUCCESS;
}

static bool g_test_bgra;

void rl_offscreen_test_bgra(bool on) { g_test_bgra = on; }

static rlvk_result RLVK_CALL v_formats(rlvk_handle phys, rlvk_handle surface, uint32_t *n, rlvk_surface_format *f)
{
    (void)phys;
    (void)surface;
    const rlvk_surface_format all[] = {
        { g_test_bgra ? RLVK_FORMAT_B8G8R8A8_UNORM : RLVK_FORMAT_R8G8B8A8_UNORM, RLVK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { g_test_bgra ? RLVK_FORMAT_B8G8R8A8_SRGB : RLVK_FORMAT_R8G8B8A8_SRGB, RLVK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { RLVK_FORMAT_A2B10G10R10_UNORM_PACK32, RLVK_COLOR_SPACE_HDR10_ST2084_EXT },
    };
    const uint32_t count = sizeof all / sizeof all[0];
    if (!f) {
        *n = count;
        return RLVK_SUCCESS;
    }
    *n = *n < count ? *n : count;
    memcpy(f, all, *n * sizeof *f);
    return RLVK_SUCCESS;
}

static rlvk_result RLVK_CALL v_modes(rlvk_handle phys, rlvk_handle surface, uint32_t *n, int32_t *m)
{
    (void)phys;
    (void)surface;
    static const int32_t all[] = { RLVK_PRESENT_MODE_FIFO_KHR, RLVK_PRESENT_MODE_MAILBOX_KHR,
                                   RLVK_PRESENT_MODE_IMMEDIATE_KHR };
    if (!m) {
        *n = 3;
        return RLVK_SUCCESS;
    }
    *n = *n < 3 ? *n : 3;
    memcpy(m, all, *n * sizeof *m);
    return RLVK_SUCCESS;
}

static void RLVK_CALL v_destroy_swapchain(rlvk_handle device, rlvk_handle sc, const void *a)
{
    (void)a;
    vswap *v = (vswap *)(uintptr_t)sc;
    if (!v)
        return;
    for (uint32_t i = 0; i < v->n; i++) {
        V.d->vkDestroyImage(device, v->images[i], NULL);
        V.d->vkFreeMemory(device, v->memory[i], NULL);
    }
    free(v);
}

static rlvk_result RLVK_CALL v_create_swapchain(rlvk_handle device, const rlvk_swapchain_create_info *ci,
                                                const void *a, rlvk_handle *out)
{
    (void)a;
    vswap *v = calloc(1, sizeof *v);
    if (!v)
        return -1;
    v->n = ci->minImageCount < 2 ? 2 : ci->minImageCount > MAX_IMAGES ? MAX_IMAGES : ci->minImageCount;
    v->mode = ci->presentMode;
    for (uint32_t i = 0; i < v->n; i++) {
        rlvk_image_create_info ii = {
            .sType = RLVK_ST_IMAGE_CREATE_INFO,
            .imageType = RLVK_IMAGE_TYPE_2D,
            .format = ci->imageFormat,
            .extent = { ci->imageExtent.width, ci->imageExtent.height, 1 },
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = RLVK_SAMPLE_COUNT_1_BIT,
            .tiling = RLVK_IMAGE_TILING_OPTIMAL,
            .usage = ci->imageUsage,
            .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
        };
        rlvk_result r = V.d->vkCreateImage(device, &ii, NULL, &v->images[i]);
        rlvk_memory_requirements req;
        if (r == RLVK_SUCCESS) {
            V.d->vkGetImageMemoryRequirements(device, v->images[i], &req);
            int type = rl_vkdev_memory_type(V.d, req.memoryTypeBits, 0, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            rlvk_memory_allocate_info mi = { .sType = RLVK_ST_MEMORY_ALLOCATE_INFO,
                                             .allocationSize = req.size,
                                             .memoryTypeIndex = (uint32_t)(type < 0 ? 0 : type) };
            r = type < 0 ? -1 : V.d->vkAllocateMemory(device, &mi, NULL, &v->memory[i]);
            if (r == RLVK_SUCCESS)
                r = V.d->vkBindImageMemory(device, v->images[i], v->memory[i], 0);
        }
        if (r != RLVK_SUCCESS) {
            v->n = i + 1;
            v_destroy_swapchain(device, (rlvk_handle)(uintptr_t)v, NULL);
            return r;
        }
    }
    if (ci->oldSwapchain) {
        /* The presenter keeps its old chain until the new one is made, then drops it itself. */
    }
    *out = (rlvk_handle)(uintptr_t)v;
    return RLVK_SUCCESS;
}

static rlvk_result RLVK_CALL v_images(rlvk_handle device, rlvk_handle sc, uint32_t *n, rlvk_handle *images)
{
    (void)device;
    vswap *v = (vswap *)(uintptr_t)sc;
    if (!images) {
        *n = v->n;
        return RLVK_SUCCESS;
    }
    *n = *n < v->n ? *n : v->n;
    memcpy(images, v->images, *n * sizeof *images);
    return RLVK_SUCCESS;
}

/** @brief An empty batch on the core's queue that waits for and signals what is given (the caller holds the lock). */
static rlvk_result empty_submit(uint32_t nwait, const rlvk_handle *wait, rlvk_handle signal, rlvk_handle fence)
{
    uint32_t stages[8];
    for (uint32_t i = 0; i < nwait && i < 8; i++)
        stages[i] = RLVK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    rlvk_submit_info si = { .sType = RLVK_ST_SUBMIT_INFO,
                            .waitSemaphoreCount = nwait,
                            .pWaitSemaphores = wait,
                            .pWaitDstStageMask = stages,
                            .signalSemaphoreCount = signal ? 1u : 0u,
                            .pSignalSemaphores = &signal };
    return rl_vkdev_result(V.d->checked_QueueSubmit(V.d->queue, 1, &si, fence));
}

static rlvk_result RLVK_CALL v_acquire(rlvk_handle device, rlvk_handle sc, uint64_t timeout, rlvk_handle sem,
                                       rlvk_handle fence, uint32_t *index)
{
    (void)device;
    (void)timeout;
    vswap *v = (vswap *)(uintptr_t)sc;
    *index = v->next;
    v->next = (v->next + 1) % v->n;
    if (!sem && !fence)
        return RLVK_SUCCESS;
    rl_vkdev_queue_lock();
    rlvk_result r = empty_submit(0, NULL, sem, fence);
    rl_vkdev_queue_unlock();
    return r;
}

static int cmp_i32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

/** @brief Notes a picture the display shows at refresh time at (or replaces, for mailbox), and logs every 5 s. */
static void shown_at(int64_t at, int64_t period, bool replaced)
{
    if (replaced) {
        V.replaced++;
        return;
    }
    if (V.last_shown && V.n < SHOWN_MAX) {
        int64_t gap = at - V.last_shown;
        V.gap_us[V.n++] = (int32_t)(gap / 1000);
        if (gap > period + period / 2)
            V.repeats += (uint32_t)((gap + period / 2) / period - 1);
    }
    V.shown++;
    if (!V.since)
        V.since = at;
    if (at - V.since >= STATS_NS) {
        qsort(V.gap_us, V.n, sizeof V.gap_us[0], cmp_i32);
        double secs = (double)(at - V.since) / 1e9;
        rl_log(RL_LOG_INFO, "window",
               "offscreen display at %.1f Hz: %.1f pictures/s shown, between them p50 %.2f p90 %.2f p99 %.2f ms, "
               "%u refreshes showed no new picture, %u pictures replaced before a refresh",
               1e9 / (double)period, V.shown / secs, V.n ? V.gap_us[V.n / 2] / 1000.0 : 0,
               V.n ? V.gap_us[V.n * 9 / 10] / 1000.0 : 0, V.n ? V.gap_us[V.n * 99 / 100] / 1000.0 : 0, V.repeats,
               V.replaced);
        V.since = at;
        V.shown = V.repeats = V.replaced = V.n = 0;
    }
    V.last_shown = at;
}

static rlvk_result RLVK_CALL v_present(rlvk_handle queue, const rlvk_present_info *pi)
{
    (void)queue;
    /* The caller holds the queue's lock, as for vkQueuePresentKHR. */
    rlvk_result r = pi->waitSemaphoreCount ? empty_submit(pi->waitSemaphoreCount, pi->pWaitSemaphores, 0, 0)
                                           : RLVK_SUCCESS;
    for (uint32_t i = 0; pi->pResults && i < pi->swapchainCount; i++)
        pi->pResults[i] = r;
    vswap *v = pi->swapchainCount ? (vswap *)(uintptr_t)pi->pSwapchains[0] : NULL;
    if (!v)
        return r;
    int64_t period = (int64_t)(1000000000000ull / off_refresh_mhz(&g_win.head));
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&V.mu);
    if (!V.t0)
        V.t0 = now;
    int64_t tick = V.t0 + ((now - V.t0 + period - 1) / period) * period;
    int64_t at = tick;
    bool replaced = false;
    if (v->mode == RLVK_PRESENT_MODE_FIFO_KHR) {
        if (V.last_shown && at < V.last_shown + period)
            at = V.last_shown + period;
        /* One picture waits for its refresh at most: a present behind it blocks until that one is shown. */
        int64_t until = at - period;
        if (until > now) {
            pthread_mutex_unlock(&V.mu);
            rl_sleep_ns((uint64_t)(until - now));
            pthread_mutex_lock(&V.mu);
        }
    } else if (v->mode == RLVK_PRESENT_MODE_IMMEDIATE_KHR) {
        at = now;
    } else {
        replaced = V.last_shown == at;
    }
    shown_at(at, period, replaced);
    pthread_mutex_unlock(&V.mu);
    return r;
}

/**
 * @brief Puts the virtual display's surface and swapchain functions in d (the core's device, made with VK_KHR_surface
 * and VK_KHR_swapchain), so the presenter works with no driver surface.
 */
void rl_offscreen_wsi(rlvk_dev *d)
{
    V.d = d;
    d->vkDestroySurfaceKHR = v_destroy_surface;
    d->vkGetPhysicalDeviceSurfaceSupportKHR = v_support;
    d->vkGetPhysicalDeviceSurfaceCapabilitiesKHR = v_caps;
    d->vkGetPhysicalDeviceSurfaceFormatsKHR = v_formats;
    d->vkGetPhysicalDeviceSurfacePresentModesKHR = v_modes;
    d->vkCreateSwapchainKHR = v_create_swapchain;
    d->vkDestroySwapchainKHR = v_destroy_swapchain;
    d->vkGetSwapchainImagesKHR = v_images;
    d->vkAcquireNextImageKHR = v_acquire;
    d->vkQueuePresentKHR = v_present;
    d->present_wait = false;
    d->surfaces = true;
    rl_log(RL_LOG_INFO, "window", "offscreen: a virtual display at %.1f Hz", off_refresh_mhz(&g_win.head) / 1000.0);
}

static struct rl_present *off_presenter(rl_window *w)
{
    pthread_mutex_lock(&g_lock);
    if (!g_win.pres && w == &g_win.head)
        g_win.pres = rl_present_open(w);
    rl_present *p = g_win.pres;
    pthread_mutex_unlock(&g_lock);
    return p;
}

static void off_screen(rl_window *w, uint32_t *width, uint32_t *height) { off_size(w, width, height); }

/**
 * @brief An RGB frame (a guest that draws on the CPU, or reads its GL frame back) goes through the presenter as on a
 * desktop window, so the frame is paced, captured and counted the same way; with no Vulkan presenter it is dropped.
 */
static void off_present_rgb(rl_window *w, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t shown_w,
                            uint32_t shown_h)
{
    rl_present *p = off_presenter(w);
    if (!p)
        return;
    uint32_t ww = 0, wh = 0;
    off_size(w, &ww, &wh);
    rl_present_frame(p, rgb, width, height, shown_w, shown_h, true, ww, wh, NULL);
}

static int off_digit(char c, int base)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (base == 16 && c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (base == 16 && c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool off_parse_mhz(const char *s, uint32_t *out)
{
    size_t len = strlen(s);
    if (len > (size_t)(INT64_MAX / 8 - 100))
        return false;
    int64_t cap = (int64_t)len * 4 + 64;
    bool hex = s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    int base = hex ? 16 : 10;
    const char *p = s + (hex ? 2 : 0);
    bool dot = false, any = false, nonzero = false;
    int64_t frac = 0, zeros = 0, significant = 0;
    uint64_t value = 0;
    int last = 0;
    for (;;) {
        int digit = off_digit(*p, base);
        if (digit >= 0) {
            any = true;
            if (dot)
                ++frac;
            if (digit == 0) {
                if (nonzero)
                    ++zeros;
            } else {
                if (nonzero) {
                    if (significant + zeros + 1 > (hex ? 9 : 10))
                        return false;
                    significant += zeros;
                    while (zeros--)
                        value *= (unsigned)base;
                    zeros = 0;
                }
                value = value * (unsigned)base + (unsigned)digit;
                significant = nonzero ? significant + 1 : 1;
                nonzero = true;
                last = digit;
            }
            ++p;
        } else if (*p == '.' && !dot) {
            dot = true;
            ++p;
        } else {
            break;
        }
    }
    if (!any || !nonzero)
        return false;
    int64_t exponent = 0;
    if (*p == (hex ? 'p' : 'e') || *p == (hex ? 'P' : 'E')) {
        ++p;
        bool neg = *p == '-';
        if (*p == '-' || *p == '+')
            ++p;
        if (*p < '0' || *p > '9')
            return false;
        do {
            int digit = *p++ - '0';
            if (exponent <= (cap - digit) / 10)
                exponent = exponent * 10 + digit;
            else
                exponent = cap;
        } while (*p >= '0' && *p <= '9');
        if (neg)
            exponent = -exponent;
    }
    if (*p)
        return false;
    int64_t shift = exponent + 3 + (zeros - frac) * (hex ? 4 : 1);
    if (hex) {
        while (!(last & 1)) {
            last >>= 1;
            value >>= 1;
            ++shift;
        }
        if (shift < 0 || shift > 31 || value > UINT32_MAX / 125u)
            return false;
        value *= 125;
        if (value > (UINT32_MAX >> shift))
            return false;
        value <<= shift;
    } else {
        if (shift < 0 || shift > 10)
            return false;
        while (shift--) {
            if (value > UINT32_MAX / 10u)
                return false;
            value *= 10;
        }
    }
    if (!value || value > UINT32_MAX)
        return false;
    *out = (uint32_t)value;
    return true;
}

static uint32_t off_refresh_mhz(rl_window *w)
{
    (void)w;
    const char *e = getenv("RELIFT_OFFSCREEN_HZ");
    if (!e)
        return 120000u;
    uint32_t mhz;
    if (!off_parse_mhz(e, &mhz)) {
        fprintf(stderr, "invalid RELIFT_OFFSCREEN_HZ (expected 0.001..4294967.295 Hz, whole millihertz)\n");
        exit(2);
    }
    return mhz;
}

static const rl_window_backend g_offscreen = {
    .name = "offscreen",
    .init = off_init,
    .run = off_run,
    .wake = off_wake,
    .open = off_open,
    .close = off_close,
    .size = off_size,
    .vulkan_extensions = off_exts,
    .vulkan_surface = off_surface,
    .presenter = off_presenter,
    .present_rgb = off_present_rgb,
    .screen = off_screen,
    .refresh_mhz = off_refresh_mhz,
};

int64_t rl_offscreen_flip_ns(void)
{
    pthread_mutex_lock(&V.mu);
    int64_t at = V.last_shown;
    pthread_mutex_unlock(&V.mu);
    return at;
}

const rl_window_backend *rl_offscreen_backend(void) { return &g_offscreen; }
