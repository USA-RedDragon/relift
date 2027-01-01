/**
 * @file present.c
 * @brief The window presenter (present.h).
 *
 * One frame in flight per presenter: the thread waits for the previous
 * frame's fence, acquires a swapchain image, packs the frame into a host
 * buffer, copies it into a source image, clears the swapchain image to black
 * and blits the source into the picture's place by rl_post_sampling
 * (through a prescale image for sharp bilinear), then presents. Each swapchain image has its own
 * semaphore for the present to wait on.
 */
#include "capture.h"
#include "flashwatch.h"
#include "framegen.h"
#if defined(__ANDROID__)
#include "afme_phase.h"
#include "afme_vk.h"
#endif
#include "number.h"
#include "place.h"
#include "png.h"
#include "present.h"
#include "vkacct.h"

#include <relift/perf.h>
#include "lowlat.h"

#include "finish_file_lock.h"
#include <relift/finish.h>
#include <relift/frame.h>
#include <relift/mutex.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/warmup.h>

#include "core.h"
#include "gpu_floor.h"
#include "post_data.h"
#include "postgpu.h"
#include "vkdev.h"
#if RL_HAVE_SCREENFX
#include <rlsfx.h>
#endif

#ifdef __ANDROID__
#include <android/choreographer.h>
#include <android/looper.h>
#include <android/native_window.h>
#include <relift/android_surface.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include "vkacct_native.h"
static void layer_drop(rl_present *p);
#include <dlfcn.h>
#endif
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <relift/thread_name.h>
#include <stdatomic.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir((p), 0755)
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_IMAGES 8
/** @brief Slot images: the frame shown, the one before (kept for frame generation), and two the guest may fill. */
#define SLOTS 4
#define IDLE_WAIT_MS 250
/** @brief How often an overlay is asked for changes while no frame comes (the pause sheet over a paused game). */
#define OVERLAY_POLL_MS 16
/**
 * @brief The shortest time between two draws for an overlay change alone: one refresh of a 60 Hz display. The
 * presenter does not know the panel's rate, and in mailbox mode nothing else holds it back, so an animating overlay
 * would redraw as fast as the GPU allows. New frames, resizes and captures are drawn at once.
 */
#define OVERLAY_MIN_NS 16666667ull
#define SLOT_WAIT_MS 1000
#define STATS_EVERY_NS 10000000000ull
#define QUARTER_TURNS (RLVK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | RLVK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)
#define ROTATIONS                                                                                                    \
    (RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | QUARTER_TURNS | RLVK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR)

typedef struct image {
    rlvk_handle image, memory;
    uint32_t w, h;
    int32_t format;
} image;

enum { SLOT_FREE, SLOT_FILLING, SLOT_READY, SLOT_SHOWN, SLOT_PENDING };

typedef struct slot {
    image im;
#if defined(__ANDROID__)
    rl_afme_image shared;
#endif
    int state;
    /** @brief A timeline semaphore and value the slot's copy signals (rl_present_slot_end_after); 0 when finished. */
    rlvk_handle wait_sem;
    uint64_t wait_value;
    /** @brief The value comes from the host: the presenter waits for it on the CPU before its submit. */
    bool wait_cpu;
    /** @brief The newest frame generation motion field when the slot was handed over (rl_fg_latest). */
    uint64_t fg_field;
    bool fg_hud_refused;
    uint64_t fg_hud_field;
} slot;

struct rl_present {
    rl_window *win;
    const rlvk_dev *d;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t cond;

    slot slots[SLOTS];
    int next_slot, cur_slot;
    bool fit;
    rl_present_rect shown_at;
    uint32_t shown_fw, shown_fh;
    uint32_t release_mask;
    bool gpu_frames;
    rl_post_gpu *post;
    bool post_failed;
    image pic;

    uint8_t *next;
    size_t next_cap;
    uint32_t next_w, next_h, next_sw, next_sh;
    bool next_fit, fresh, quit;
    bool surface_ok, holds, retry, thread_started;
    uint64_t wsi_retry_at;
    uint32_t wsi_backoff_ms;
    unsigned opaque_surface_failures;
    bool wsi_reported;
    struct rl_present *window_next;
#ifdef __ANDROID__
    bool drop_pending, acquiring, close_handed_off, pinned_surface;
    rlvk_handle present_fences[MAX_IMAGES];
    uint32_t present_next, present_pending, legacy_pending, acquire_index;
#endif
    rl_present_stats stats;
    bool capture_want;
    uint8_t *captured;
    uint32_t cap_w, cap_h;
    /** @brief Frames handed over (rl_present_frame, rl_present_slot_end) and swapchain images drawn, from 1. */
    uint64_t received, work_number, draws;
    /** @brief present.capture: its folder (empty: off), every how many draws, and the draw window [from, to). */
    char pc_dir[1024];
    uint64_t pc_every, pc_from, pc_to;
    /** @brief present.flash (flashwatch.h): every new frame read back and checked for a one-frame flash. */
    rl_flashwatch flash;
    /** @brief What the draw being captured did, for its log line (record fills it). */
    struct {
        const char *source;
        int slot;
        int32_t src_format;
        uint32_t fw, fh, cw, ch, sampling;
        rl_present_rect at;
        bool post, over, fresh;
    } drew;

    uint8_t *still_next, *still;
    size_t still_next_cap, still_cap;
    uint32_t still_next_w, still_next_h, still_w, still_h;
    bool still_on, still_fresh, still_shown, warmup;

    uint8_t *work;
    size_t work_cap;
    uint32_t work_w, work_h, work_sw, work_sh;
    bool work_fit, have_frame, create_failed, stale;
    uint64_t gen_seen;
    /** @brief The video.present_mode change count the swapchain was made for. */
    uint32_t mode_seen;
    /** @brief When the last frame was handed over (the frame limit's clock). */
    uint64_t limit_last_ns;
    /** @brief The frames' average interval, for frame pacing (video.frame_pacing). */
    uint64_t pace_avg_ns;

    rlvk_handle surface, swapchain;
    rlvk_handle images[MAX_IMAGES], done[MAX_IMAGES];
    uint32_t nimages, sc_w, sc_h;
    uint32_t sc_transform, made_extent_w, made_extent_h, made_current;
    /** Quarter turns on the direct output only; the scene and readbacks remain logical. */
    uint32_t output_turn;
    bool turn_failed;
    int32_t sc_format, mode;
    float hdr_peak, hdr_paper;
    bool sc_readable;
    rlvk_handle pool, cmd, fence, acquired;
    rlvk_buf stage, readback;
    image src, pre;
#if RL_HAVE_SCREENFX
    struct {
        rlsfx *chain;
        image input, output;
        char preset[2048];
        uint64_t frame;
        bool refused;
    } screenfx;
#endif
    /** @brief The picture's sides (rl_post_sides): the blur's halvings, and a black pixel. */
    image blur[4], black;
    uint64_t last_present_ns, last_log_ns;
    /** @brief When the newest frame was handed over, and when the one being drawn was (rl_clock_ns). */
    uint64_t next_ready_ns, work_ready_ns;
    uint64_t present_ids;

    /** @brief The window's overlay (rl_present_set_overlay) and what its last pixels call gave. */
    rl_present_overlay ov;
    bool ov_on, ov_due, ov_upload_all;
    /** @brief When the presenter last drew (rl_clock_ns), for OVERLAY_MIN_NS. */
    uint64_t last_draw_ns;
    const uint8_t *ov_px;
    uint32_t ov_w, ov_h;
    /** @brief The rows changed since the last upload, first and one past the last. */
    uint32_t ov_y0, ov_y1;
    /** @brief The blend pass: the frame image and buffer, the overlay buffer, the pipeline and its set. */
    image frame;
    rlvk_buf ov_buf, fr_buf;
    rlvk_handle ov_set_layout, ov_layout, ov_pipe, ov_dpool, ov_set, ov_bound_fr, ov_bound_ov;
    bool ov_failed;
    /** @brief A present came back suboptimal with the surface unchanged (logged once). */
    bool suboptimal_seen;
    /**
     * @brief Frame generation (framegen.h): the game frame before the one shown (its slot, kept while frames are
     * made), when the last game frame came, the smoothed game frame time and the field it had.
     */
    int prev_slot;
    int64_t fg_last_ready, fg_frame, fg_field_ns;
    /** @brief Completion history and minimum present spacing of the current FSR 3 pair. */
    rl_fg_pacer fg_pacer;
    int64_t fg_spacing;
    bool fg_announced;
    /** @brief Host display time only. No generated samples are sent to the guest clock. */
#ifdef __ANDROID__
    struct android_layer *layer;
    struct layer_image *pending_image;
    rlvk_handle layer_image;
    bool layer_failed, retry_wsi;
    _Atomic uint32_t source_hz;
    uint32_t hinted_hz, timing_id;
    int64_t source_last, source_tick, source_actual, observed_tick;
    rlvk_result(RLVK_CALL *past_timing)(rlvk_handle, rlvk_handle, uint32_t *, void *);
    uint32_t source_hint;
#endif
    int64_t grid_next, grid_period, grid_delay, grid_refresh, candidate;
    uint64_t grid_epoch;
    _Atomic uint64_t fifo_slow_epoch;
    uint64_t measured_epoch;
    rl_fg_fifo fifo;
    bool sc_adaptive, fifo_slow, measured_fifo;
    unsigned stable, probing;
    bool variable, phased;
    float phase[RL_FG_MADE_MAX];
    /** @brief The completion thread publishes feedback; drop_swapchain drains outstanding jobs. */
    unsigned watching;
    _Atomic int64_t flip_ns;
    _Atomic bool tracks_ready;
    int64_t measured_refresh, measured_queued, measured_shown;
    unsigned samples, tracking;
    int64_t intervals[240];
    uint64_t fg_last_field;
    /** @brief The made frame the next draw shows (-1: the game's), and the make its record does first. */
    int fg_show;
#if defined(__ANDROID__)
    rl_afme_gl *afme_gl;
    rl_afme_image prediction;
    bool predicting;
    _Atomic bool afme_failed;
    uint64_t afme_cost, afme_total, afme_count;
#endif
    bool fg_make_due, fg_make_failed;
    uint64_t fg_field;
    uint32_t fg_made_n;
    uint64_t fg_made[RL_FG_MADE_MAX];
    /** @brief When the last present was queued (rl_clock_ns). */
    int64_t last_queued_ns;
};

/** @brief The blend pass's push constants (overlay.comp). */
typedef struct ov_params {
    uint32_t width, height, view_w, view_h, over_w, over_h, turn, swap_rb;
    float peak, paper;
    uint32_t fx_x, fx_y, fx_w, fx_h;
    float fx_strength;
} ov_params;

static bool fail(const char *what, rlvk_result r)
{
    rl_vkdev_result(r);
    rl_log(RL_LOG_WARN, "present", "%s failed (VkResult %d)", what, (int)r);
    return false;
}

void rl_present_turn(const rl_present_rect *in, uint32_t lw, uint32_t lh, uint32_t transform, rl_present_rect *out)
{
    if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR)
        *out = (rl_present_rect){ lh - in->y - in->h, in->x, in->h, in->w };
    else if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)
        *out = (rl_present_rect){ in->y, lw - in->x - in->w, in->h, in->w };
    else if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR)
        *out = (rl_present_rect){ lw - in->x - in->w, lh - in->y - in->h, in->w, in->h };
    else
        *out = *in;
}

static void image_free(rl_present *p, image *im)
{
    if (im->image)
        p->d->vkDestroyImage(p->d->device, im->image, NULL);
    if (im->memory)
        p->d->vkFreeMemory(p->d->device, im->memory, NULL);
    memset(im, 0, sizeof *im);
}

static bool image_make_for(rl_present *p, image *im, uint32_t w, uint32_t h, int32_t format, uint32_t extra_usage)
{
    if (im->image && im->w == w && im->h == h && im->format == format)
        return true;
    image_free(p, im);
    const rlvk_dev *d = p->d;
    rlvk_image_create_info ci = {
        .sType = RLVK_ST_IMAGE_CREATE_INFO,
        .imageType = RLVK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = RLVK_SAMPLE_COUNT_1_BIT,
        .tiling = RLVK_IMAGE_TILING_OPTIMAL,
        /* Sampled: frame generation reads the slots' pictures (framegen.c). */
        .usage = RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT | RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | RLVK_IMAGE_USAGE_SAMPLED_BIT |
                 extra_usage,
        .initialLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
    };
    rlvk_result r = d->vkCreateImage(d->device, &ci, NULL, &im->image);
    if (r != RLVK_SUCCESS)
        return fail("vkCreateImage", r);
    rlvk_memory_requirements req;
    d->vkGetImageMemoryRequirements(d->device, im->image, &req);
    int type = rl_vkdev_memory_type(d, req.memoryTypeBits, 0, RLVK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0)
        return fail("finding image memory", 0);
    rlvk_memory_allocate_info ai = {
        .sType = RLVK_ST_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = (uint32_t)type,
    };
    r = d->vkAllocateMemory(d->device, &ai, NULL, &im->memory);
    if (r == RLVK_SUCCESS)
        r = d->vkBindImageMemory(d->device, im->image, im->memory, 0);
    if (r != RLVK_SUCCESS)
        return fail("allocating image memory", r);
    im->w = w;
    im->h = h;
    im->format = format;
    return true;
}

static bool image_make(rl_present *p, image *im, uint32_t w, uint32_t h, int32_t format)
{
    return image_make_for(p, im, w, h, format, 0);
}

static void slot_free(rl_present *p, slot *s)
{
#if defined(__ANDROID__)
    if (s->shared.buffer) {
        rl_afme_image_free(p->d, &s->shared);
        memset(&s->im, 0, sizeof s->im);
        return;
    }
#endif
    image_free(p, &s->im);
}

static bool slot_image(rl_present *p, slot *s, uint32_t w, uint32_t h, int32_t format)
{
#if defined(__ANDROID__)
    if (format == RLVK_FORMAT_R8G8B8A8_UNORM && !atomic_load(&p->afme_failed) &&
        rl_setting_enum("video.frame_generation") != RL_FG_OFF &&
        rl_setting_enum("video.frame_generation_method") == RL_FG_METHOD_ADRENO) {
        if (!s->shared.buffer)
            image_free(p, &s->im);
        if (p->d->hardware_buffers && rl_adreno_fg_available(NULL, 0) && rl_afme_image_make(p->d, &s->shared, w, h, format)) {
            s->im = (image){ s->shared.image, s->shared.memory, w, h, format };
            return true;
        }
        rl_afme_image_free(p->d, &s->shared);
        memset(&s->im, 0, sizeof s->im);
        atomic_store(&p->afme_failed, true);
        rl_log(RL_LOG_WARN, "present", "Snapdragon extrapolation unavailable (GLES or Vulkan buffer import); using real frames");
    }
    if (s->shared.buffer)
        slot_free(p, s);
#endif
    return image_make(p, &s->im, w, h, format);
}

static bool start_objects(rl_present *p)
{
    const rlvk_dev *d = p->d;
    rlvk_command_pool_create_info cpi = {
        .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO,
        .flags = RLVK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = d->family,
    };
    rlvk_result r = d->vkCreateCommandPool(d->device, &cpi, NULL, &p->pool);
    if (r != RLVK_SUCCESS)
        return fail("vkCreateCommandPool", r);
    rlvk_command_buffer_allocate_info ca = {
        .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = p->pool,
        .level = RLVK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    r = d->vkAllocateCommandBuffers(d->device, &ca, &p->cmd);
    if (r != RLVK_SUCCESS)
        return fail("vkAllocateCommandBuffers", r);
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO, .flags = RLVK_FENCE_CREATE_SIGNALED_BIT };
    r = d->vkCreateFence(d->device, &fi, NULL, &p->fence);
    if (r != RLVK_SUCCESS)
        return fail("vkCreateFence", r);
#ifdef __ANDROID__
    fi.flags = 0;
    r = d->vkCreateFence(d->device, &fi, NULL, &p->acquired);
    return r == RLVK_SUCCESS || fail("vkCreateFence", r);
#else
    rlvk_semaphore_create_info si = { .sType = RLVK_ST_SEMAPHORE_CREATE_INFO };
    r = d->vkCreateSemaphore(d->device, &si, NULL, &p->acquired);
    return r == RLVK_SUCCESS || fail("vkCreateSemaphore", r);
#endif
}

#ifndef __ANDROID__
/** @brief Waits until the device is done with everything, so a swapchain or surface can go. */
static void idle(rl_present *p)
{
    rl_vkdev_wait_idle(p->d);
}
#endif

#ifdef __ANDROID__
#define WAIT_SLICE_NS 10000000ull

static bool surface_live(rl_present *p)
{
    pthread_mutex_lock(&p->lock);
    bool live = p->surface_ok && !p->quit && !__atomic_load_n(&p->win->background, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&p->lock);
    return live;
}

static rlvk_result wait_fence(rl_present *p, rlvk_handle fence, bool cancel)
{
    const rlvk_dev *d = p->d;
    for (;;) {
        if (cancel && !surface_live(p))
            return RLVK_TIMEOUT;
        rlvk_result r = rl_vkdev_result(d->checked_WaitForFences(d->device, 1, &fence, 1, WAIT_SLICE_NS));
        if (r != RLVK_TIMEOUT)
            return r;
    }
}

static bool finish_fence(rl_present *p, rlvk_handle fence)
{
    if (!fence)
        return true;
    rlvk_result r = wait_fence(p, fence, false);
    return r == RLVK_SUCCESS || r == RLVK_ERROR_DEVICE_LOST;
}

static bool prepare_present(rl_present *p)
{
    const rlvk_dev *d = p->d;
    rlvk_handle *f = &p->present_fences[p->present_next];
    if (!*f) {
        rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
        rlvk_handle created;
        if (rl_vkdev_result(d->vkCreateFence(d->device, &fi, NULL, &created)) != RLVK_SUCCESS)
            return false;
        *f = created;
        return true;
    }
    uint32_t bit = 1u << p->present_next;
    if ((p->present_pending & bit) && wait_fence(p, *f, true) != RLVK_SUCCESS)
        return false;
    p->present_pending &= ~bit;
    return rl_vkdev_result(d->vkResetFences(d->device, 1, f)) == RLVK_SUCCESS;
}

typedef struct legacy_retired {
    struct legacy_retired *next;
    rlvk_handle device, surface, swapchain, images[MAX_IMAGES], done[MAX_IMAGES];
} legacy_retired;

static bool retain_legacy(rl_present *p)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static legacy_retired *retired;
    legacy_retired *old = calloc(1, sizeof *old);
    if (!old)
        return false;
    old->device = p->d->device;
    old->surface = p->surface;
    old->swapchain = p->swapchain;
    memcpy(old->images, p->images, sizeof old->images);
    for (unsigned i = 0; i < p->nimages; ++i)
        if (p->legacy_pending & (1u << i)) {
            old->done[i] = p->done[i];
            p->done[i] = 0;
        }
    pthread_mutex_lock(&lock);
    old->next = retired;
    retired = old;
    pthread_mutex_unlock(&lock);
    p->pinned_surface = true;
    p->swapchain = 0;
    p->legacy_pending = 0;
    return true;
}
#endif

static void trace_drain(rl_present *p);

static void drop_swapchain(rl_present *p, bool keep_handle)
{
    trace_drain(p);
#ifdef __ANDROID__
    layer_drop(p);
    p->layer_failed = p->retry_wsi = false;
    p->layer_image = 0;
#endif
    const rlvk_dev *d = p->d;
    for (uint32_t i = 0; i < p->nimages; i++)
        if (p->done[i])
            d->vkDestroySemaphore(d->device, p->done[i], NULL);
    memset(p->done, 0, sizeof p->done);
    memset(p->images, 0, sizeof p->images);
    p->nimages = 0;
    if (!keep_handle && p->swapchain) {
        d->vkDestroySwapchainKHR(d->device, p->swapchain, NULL);
        p->swapchain = 0;
    }
}

static pthread_mutex_t g_window_lock = PTHREAD_MUTEX_INITIALIZER;

static void publish_window_size(rl_present *p, uint32_t width, uint32_t height);

static void drop_surface(rl_present *p)
{
    publish_window_size(p, 0, 0);
    if (!p->surface && !p->swapchain)
        return;
#ifdef __ANDROID__
    while ((!p->pending_image && !finish_fence(p, p->fence)) || (p->acquiring && !finish_fence(p, p->acquired)))
        rl_sleep_ns(WAIT_SLICE_NS);
    if (p->acquiring)
        p->legacy_pending &= ~(1u << p->acquire_index);
    p->acquiring = false;
    trace_drain(p);
    for (unsigned i = 0; i < MAX_IMAGES; ++i)
        if (p->present_pending & (1u << i))
            while (!finish_fence(p, p->present_fences[i]))
                rl_sleep_ns(WAIT_SLICE_NS);
    for (unsigned i = 0; i < MAX_IMAGES; ++i)
        if (p->present_fences[i])
            p->d->vkDestroyFence(p->d->device, p->present_fences[i], NULL);
    memset(p->present_fences, 0, sizeof p->present_fences);
    p->present_next = p->present_pending = 0;
    while (p->legacy_pending && !retain_legacy(p))
        rl_sleep_ns(WAIT_SLICE_NS);
    if (p->pinned_surface) {
        p->surface = 0;
        p->pinned_surface = false;
    }
#else
    idle(p);
#endif
    drop_swapchain(p, false);
    if (p->surface)
        p->d->vkDestroySurfaceKHR(p->d->instance, p->surface, NULL);
    p->surface = 0;
    p->stats.mode = -1;
    p->stats.width = p->stats.height = 0;
}

static void request_surface_drop(rl_present *p)
{
#ifdef __ANDROID__
    p->drop_pending = true;
#else
    drop_surface(p);
#endif
}

static bool wsi_defer_for(rl_present *p, const char *what, rlvk_result r, uint32_t ms)
{
    if (what && !p->wsi_reported) {
        rl_log(RL_LOG_INFO, "present", "%s unavailable (VkResult %d); retrying", what, (int)r);
        p->wsi_reported = true;
    }
    p->wsi_retry_at = rl_clock_ns() + (uint64_t)ms * 1000000u;
    p->stale = true;
    return false;
}

static bool wsi_defer(rl_present *p, const char *what, rlvk_result r)
{
    uint32_t ms = p->wsi_backoff_ms;
    p->wsi_backoff_ms = ms >= 500 ? 1000 : ms ? ms * 2 : 100;
    return wsi_defer_for(p, what, r, p->wsi_backoff_ms);
}

static bool wsi_error(rl_present *p, const char *what, rlvk_result r)
{
    if (r == RLVK_ERROR_SURFACE_LOST_KHR) {
        request_surface_drop(p);
        return wsi_defer(p, what, r);
    }
    if (r == RLVK_ERROR_INITIALIZATION_FAILED || r == RLVK_ERROR_OUT_OF_DATE_KHR)
        return wsi_defer(p, what, r);
    if (r == RLVK_NOT_READY)
        return wsi_defer(p, NULL, r);
    return fail(what, rl_vkdev_result(r));
}

static void wsi_recovered(rl_present *p)
{
    if (p->wsi_reported)
        rl_log(RL_LOG_INFO, "present", "Vulkan presentation recovered");
    p->wsi_reported = false;
    p->wsi_backoff_ms = 0;
    p->opaque_surface_failures = 0;
}

static bool make_surface(rl_present *p)
{
    const rl_window_backend *b = p->win->b;
    uint64_t s = 0;
    if (!b || !b->vulkan_surface)
        return false;
    rlvk_result r = b->vulkan_surface(p->win, (void *)(uintptr_t)p->d->instance, &s);
    if (r == RLVK_ERROR_UNKNOWN) {
        unsigned n = p->opaque_surface_failures;
        if (n < 3)
            p->opaque_surface_failures++;
        return wsi_defer_for(p, "window surface", r, n < 3 ? 100u << n : 2000u);
    }
    if (r != RLVK_SUCCESS || !s)
        return wsi_error(p, "window surface", r == RLVK_SUCCESS ? RLVK_ERROR_INITIALIZATION_FAILED : r);
    uint32_t ok = 0;
    r = p->d->vkGetPhysicalDeviceSurfaceSupportKHR(p->d->phys, p->d->family, s, &ok);
    if (r != RLVK_SUCCESS || !ok) {
        p->d->vkDestroySurfaceKHR(p->d->instance, s, NULL);
        if (r != RLVK_SUCCESS)
            return wsi_error(p, "vkGetPhysicalDeviceSurfaceSupportKHR", r);
        rl_log(RL_LOG_ERROR, "present", "the core device's queue cannot present to the %s window", b->name);
        return false;
    }
    p->surface = s;
    p->stale = true;
    return true;
}

const char *rl_present_mode_name(int32_t mode)
{
    switch (mode) {
    case RLVK_PRESENT_MODE_IMMEDIATE_KHR:
        return "immediate";
    case RLVK_PRESENT_MODE_MAILBOX_KHR:
        return "mailbox";
    case RLVK_PRESENT_MODE_FIFO_RELAXED_KHR:
        return "fifo relaxed";
    case RLVK_PRESENT_MODE_FIFO_LATEST_READY_KHR:
        return "fifo latest ready";
    default:
        return "fifo";
    }
}

static bool offered(const int32_t *avail, uint32_t n, int32_t mode)
{
    for (uint32_t i = 0; i < n; i++)
        if (avail[i] == mode)
            return true;
    return false;
}

int32_t rl_present_mode_choose(uint32_t choice, int32_t base, const int32_t *avail, uint32_t n)
{
    static const int32_t named[] = {
        RLVK_PRESENT_MODE_FIFO_KHR,       RLVK_PRESENT_MODE_FIFO_KHR,      RLVK_PRESENT_MODE_FIFO_RELAXED_KHR,
        RLVK_PRESENT_MODE_FIFO_LATEST_READY_KHR, RLVK_PRESENT_MODE_MAILBOX_KHR, RLVK_PRESENT_MODE_IMMEDIATE_KHR,
    };
    if (choice != RL_PRESENT_MODE_AUTO && choice < sizeof named / sizeof *named && offered(avail, n, named[choice]))
        return named[choice];
    return offered(avail, n, base) ? base : RLVK_PRESENT_MODE_FIFO_KHR;
}

int32_t rl_present_grid_mode(uint32_t choice, bool grid, bool variable, const int32_t *modes, uint32_t n)
{
    int32_t base = grid && !variable ? RLVK_PRESENT_MODE_FIFO_KHR : RLVK_PRESENT_MODE_MAILBOX_KHR;
    if (variable && offered(modes, n, RLVK_PRESENT_MODE_FIFO_RELAXED_KHR))
        base = RLVK_PRESENT_MODE_FIFO_RELAXED_KHR;
    return rl_present_mode_choose(choice, base, modes, n);
}

static int32_t pick_mode(rl_present *p)
{
    int32_t modes[16];
    uint32_t n = 16;
    if (p->d->vkGetPhysicalDeviceSurfacePresentModesKHR(p->d->phys, p->surface, &n, modes) < RLVK_SUCCESS)
        n = 0;
    uint32_t choice = rl_setting_enum("video.present_mode");
    p->sc_adaptive = choice == RL_PRESENT_MODE_AUTO && p->d->present_wait && offered(modes, n, RLVK_PRESENT_MODE_MAILBOX_KHR);
    bool fifo_grid = p->grid_period && !(p->sc_adaptive && p->fifo_slow);
    return rl_present_grid_mode(choice, fifo_grid, p->variable, modes, n);
}

static bool ov_ready(rl_present *p, uint32_t w, uint32_t h, int32_t format, bool over, rlvk_size effect_bytes);

static bool extension_enabled(const char *const *exts, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; i++)
        if (!strcmp(exts[i], name))
            return true;
    return false;
}

static void hdr_metadata(rl_present *p)
{
    const rlvk_dev *d = p->d;
    struct metadata {
        int32_t sType;
        const void *pNext;
        float red[2], green[2], blue[2], white[2];
        float max_luminance, min_luminance, max_cll, max_fall;
    } m = { RLVK_ST_HDR_METADATA_EXT, NULL, { 0.708f, 0.292f }, { 0.170f, 0.797f }, { 0.131f, 0.046f },
            { 0.3127f, 0.3290f }, p->hdr_peak, 0, p->hdr_peak, p->hdr_peak };
    typedef void(RLVK_CALL *set_fn)(rlvk_handle, uint32_t, const rlvk_handle *, const struct metadata *);
    set_fn set = NULL;
    if (p->win->b != rl_offscreen_backend() && extension_enabled(d->device_exts, d->ndevice_exts, "VK_EXT_hdr_metadata"))
        set = (set_fn)d->vkGetDeviceProcAddr(d->device, "vkSetHdrMetadataEXT");
    if (set)
        set(d->device, 1, &p->swapchain, &m);
    rl_log(RL_LOG_INFO, "present", "HDR10 ST.2084 BT.2020/D65: peak %.0f and paper white %.0f nits; metadata %s",
           p->hdr_peak, p->hdr_paper, set ? "submitted" : "unavailable");
}

static rlvk_result pick_format(rl_present *p, bool hdr, int32_t *format, int32_t *space)
{
    const rlvk_dev *d = p->d;
    if (hdr && p->win->b != rl_offscreen_backend() &&
        !extension_enabled(d->instance_exts, d->ninstance_exts, "VK_EXT_swapchain_colorspace"))
        return RLVK_ERROR_FORMAT_NOT_SUPPORTED;
    uint32_t n = 0;
    rlvk_result r = d->vkGetPhysicalDeviceSurfaceFormatsKHR(d->phys, p->surface, &n, NULL);
    if (r != RLVK_SUCCESS || !n)
        return r != RLVK_SUCCESS ? r : RLVK_ERROR_FORMAT_NOT_SUPPORTED;
    rlvk_surface_format *f = calloc(n, sizeof *f);
    if (!f)
        return RLVK_ERROR_OUT_OF_HOST_MEMORY;
    r = d->vkGetPhysicalDeviceSurfaceFormatsKHR(d->phys, p->surface, &n, f);
    static const int32_t sdr_formats[] = { RLVK_FORMAT_R8G8B8A8_UNORM, RLVK_FORMAT_B8G8R8A8_UNORM,
                                           RLVK_FORMAT_R8G8B8A8_SRGB, RLVK_FORMAT_B8G8R8A8_SRGB };
    static const int32_t hdr_formats[] = { RLVK_FORMAT_A2B10G10R10_UNORM_PACK32, RLVK_FORMAT_A2R10G10B10_UNORM_PACK32 };
    const int32_t *pref = hdr ? hdr_formats : sdr_formats;
    size_t count = hdr ? sizeof hdr_formats / sizeof hdr_formats[0] : sizeof sdr_formats / sizeof sdr_formats[0];
    int32_t wanted_space = hdr ? RLVK_COLOR_SPACE_HDR10_ST2084_EXT : RLVK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    bool found = false;
    for (size_t k = 0; r >= RLVK_SUCCESS && k < count && !found; k++)
        for (uint32_t i = 0; i < n; i++)
            if (f[i].format == pref[k] && f[i].colorSpace == wanted_space) {
                *format = f[i].format;
                *space = f[i].colorSpace;
                found = true;
                break;
            }
    free(f);
    return found ? RLVK_SUCCESS : r < RLVK_SUCCESS ? r : RLVK_ERROR_FORMAT_NOT_SUPPORTED;
}

static bool make_swapchain(rl_present *p)
{
#ifdef __ANDROID__
    if (p->swapchain && !p->legacy_pending) {
        request_surface_drop(p);
        return false;
    }
#endif
    const rlvk_dev *d = p->d;
    rlvk_surface_capabilities caps;
    rlvk_result r = d->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(d->phys, p->surface, &caps);
    if (r != RLVK_SUCCESS)
        return wsi_error(p, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", r);
    uint32_t w = caps.currentExtent.width, h = caps.currentExtent.height;
    uint32_t transform = caps.currentTransform;
    if (p->gpu_frames && (caps.supportedTransforms & RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR))
        transform = RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    if (!(transform & ROTATIONS) || !(caps.supportedTransforms & transform))
        transform = (caps.supportedTransforms & RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                        ? RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                        : caps.supportedTransforms & (~caps.supportedTransforms + 1);
    p->made_extent_w = w;
    p->made_extent_h = h;
    p->made_current = caps.currentTransform;
    bool unknown = false;
    if (w == ~0u || h == ~0u) {
        rl_window_size(p->win, &w, &h);
        unknown = !w || !h;
        w = w < caps.minImageExtent.width ? caps.minImageExtent.width : w > caps.maxImageExtent.width ? caps.maxImageExtent.width : w;
        h = h < caps.minImageExtent.height ? caps.minImageExtent.height : h > caps.maxImageExtent.height ? caps.maxImageExtent.height : h;
    } else if ((caps.currentTransform & QUARTER_TURNS) && (transform & QUARTER_TURNS)) {
        uint32_t t = w;
        w = h;
        h = t;
    }
    bool quarter = (transform & QUARTER_TURNS) != 0;
    publish_window_size(p, quarter ? h : w, unknown ? 0 : (quarter ? w : h));
    if (!w || !h || unknown)
        return wsi_defer(p, NULL, RLVK_NOT_READY);
    uint32_t count = caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount)
        count = caps.maxImageCount;
    uint32_t alpha = (caps.supportedCompositeAlpha & RLVK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? RLVK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                     : (caps.supportedCompositeAlpha & RLVK_COMPOSITE_ALPHA_INHERIT_BIT_KHR)
                         ? RLVK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
                         : caps.supportedCompositeAlpha & (~caps.supportedCompositeAlpha + 1);
    if (!(caps.supportedUsageFlags & RLVK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return fail("a swapchain the presenter can copy into", 0);
    p->sc_readable = (caps.supportedUsageFlags & RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    int32_t mode = pick_mode(p);
#ifndef __ANDROID__
    idle(p);
#endif
    rlvk_handle old = p->swapchain;
#ifdef __ANDROID__
    if (p->legacy_pending && (wait_fence(p, p->fence, true) != RLVK_SUCCESS || !retain_legacy(p))) {
        request_surface_drop(p);
        return false;
    }
#endif
    int32_t format, space;
    bool hdr = rl_setting_enum("picture.hdr") != 0;
    if (hdr) {
        r = pick_format(p, true, &format, &space);
        if (r != RLVK_SUCCESS && r != RLVK_ERROR_FORMAT_NOT_SUPPORTED)
            return wsi_error(p, "finding an HDR10 surface format", r);
        if (r == RLVK_ERROR_FORMAT_NOT_SUPPORTED || !ov_ready(p, w, h, RLVK_FORMAT_R8G8B8A8_UNORM, false, 0)) {
            if (!p->wsi_backoff_ms)
                rl_log(RL_LOG_WARN, "present", "HDR10 surface or conversion unavailable; using SDR");
            hdr = false;
        }
    }
    if (!hdr && (r = pick_format(p, false, &format, &space)) != RLVK_SUCCESS)
        return wsi_error(p, "finding an RGBA8 surface format", r);
    bool destroy_old = p->swapchain != 0;
    drop_swapchain(p, true);
    rlvk_swapchain_create_info ci = {
        .sType = RLVK_ST_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = p->surface,
        .minImageCount = count,
        .imageFormat = format,
        .imageColorSpace = space,
        .imageExtent = { w, h },
        .imageArrayLayers = 1,
        .imageUsage = RLVK_IMAGE_USAGE_TRANSFER_DST_BIT | (p->sc_readable ? RLVK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0),
        .preTransform = transform,
        .compositeAlpha = alpha,
        .presentMode = mode,
        .clipped = 1,
        .oldSwapchain = old,
        .pNext = rl_lowlat_swapchain_chain(),
    };
    r = d->vkCreateSwapchainKHR(d->device, &ci, NULL, &p->swapchain);
    if (destroy_old)
        d->vkDestroySwapchainKHR(d->device, old, NULL);
    if (hdr && r != RLVK_SUCCESS && r != RLVK_ERROR_SURFACE_LOST_KHR && r != RLVK_ERROR_DEVICE_LOST &&
        pick_format(p, false, &format, &space) == RLVK_SUCCESS) {
        if (!p->wsi_backoff_ms)
            rl_log(RL_LOG_WARN, "present", "HDR10 swapchain rejected (%d); retrying in SDR", (int)r);
        hdr = false;
        ci.oldSwapchain = 0;
        ci.imageFormat = format;
        ci.imageColorSpace = space;
        r = d->vkCreateSwapchainKHR(d->device, &ci, NULL, &p->swapchain);
    }
    if (r != RLVK_SUCCESS) {
        p->swapchain = 0;
        return wsi_error(p, "vkCreateSwapchainKHR", r);
    }
    p->hdr_peak = hdr ? (float)rl_setting_int("picture.hdr_peak") : 0;
    p->hdr_paper = hdr ? (float)rl_setting_int("picture.hdr_paper_white") : 0;
    if (hdr)
        hdr_metadata(p);
    atomic_store(&p->flip_ns, 0);
#ifdef __ANDROID__
    p->source_last = p->source_tick = 0;
    p->hinted_hz = UINT32_MAX;
    uint64_t duration = 0;
    if (d->refresh_duration && d->refresh_duration(d->device, p->swapchain, &duration) == RLVK_SUCCESS)
        p->source_tick = duration < RL_FG_HITCH_NS ? (int64_t)duration : 0;
    p->source_actual = p->observed_tick = 0;
    p->past_timing = p->source_tick ? (rlvk_result(RLVK_CALL *)(rlvk_handle, rlvk_handle, uint32_t *, void *))
        d->vkGetDeviceProcAddr(d->device, "vkGetPastPresentationTimingGOOGLE") : NULL;
    rl_log(RL_LOG_INFO, "present", "Android cadence: %s, refresh %lld ns",
           p->source_tick ? "GOOGLE_display_timing" : "Choreographer", (long long)p->source_tick);
#endif
    rl_lowlat_swapchain_made(d, p->swapchain);
    uint32_t n = MAX_IMAGES;
    r = d->vkGetSwapchainImagesKHR(d->device, p->swapchain, &n, p->images);
    if (r < RLVK_SUCCESS)
        return fail("vkGetSwapchainImagesKHR", r);
    p->nimages = n;
    rlvk_semaphore_create_info si = { .sType = RLVK_ST_SEMAPHORE_CREATE_INFO };
    for (uint32_t i = 0; i < n; i++)
        if ((r = d->vkCreateSemaphore(d->device, &si, NULL, &p->done[i])) != RLVK_SUCCESS)
            return fail("vkCreateSemaphore", r);
    p->sc_w = w;
    p->sc_h = h;
    p->sc_transform = transform;
    p->sc_format = format;
    p->mode = mode;
    p->stale = false;
    pthread_mutex_lock(&p->lock);
    p->stats.swapchains++;
    p->stats.mode = mode;
    p->stats.width = w;
    p->stats.height = h;
    pthread_mutex_unlock(&p->lock);
    rl_log(RL_LOG_INFO, "present", "%s window: swapchain %ux%u, %u images, format %d, %s, transform %#x of %#x",
           p->win->b ? p->win->b->name : "a", w, h, n, (int)format,
           rl_present_mode_name(mode), transform, caps.currentTransform);
    return true;
}

static void layout(rl_present *p, rlvk_handle img, int32_t from, int32_t to, uint32_t src_access, uint32_t dst_access,
                   uint32_t src_stage, uint32_t dst_stage)
{
    rlvk_image_memory_barrier b = {
        .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
        .image = img,
        .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
#ifdef __ANDROID__
    if (img == p->layer_image && img) {
        if (from == RLVK_IMAGE_LAYOUT_UNDEFINED) {
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
            b.dstQueueFamilyIndex = p->d->family;
        } else if (to == RLVK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
            b.srcQueueFamilyIndex = p->d->family;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
    }
#endif
    p->d->vkCmdPipelineBarrier(p->cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

static void blit(rl_present *p, rlvk_handle from, uint32_t fw, uint32_t fh, rlvk_handle to, uint32_t x, uint32_t y,
                 uint32_t w, uint32_t h, int32_t filter)
{
    rlvk_image_blit r = {
        .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .srcOffsets = { { 0, 0, 0 }, { (int32_t)fw, (int32_t)fh, 1 } },
        .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstOffsets = { { (int32_t)x, (int32_t)y, 0 }, { (int32_t)(x + w), (int32_t)(y + h), 1 } },
    };
    p->d->vkCmdBlitImage(p->cmd, from, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &r, filter);
}

/** @brief Blits the rectangle sx0..sx1 by sy0..sy1 of from into the rectangle at x, y, w by h of to. */
static void blit_rect(rl_present *p, rlvk_handle from, int32_t sx0, int32_t sy0, int32_t sx1, int32_t sy1, rlvk_handle to,
                      uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t filter)
{
    rlvk_image_blit r = {
        .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .srcOffsets = { { sx0, sy0, 0 }, { sx1, sy1, 1 } },
        .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstOffsets = { { (int32_t)x, (int32_t)y, 0 }, { (int32_t)(x + w), (int32_t)(y + h), 1 } },
    };
    p->d->vkCmdBlitImage(p->cmd, from, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         1, &r, filter);
}

/** @brief Makes the images the sides of a cw by ch picture need in style (rl_post_sides). */
static bool sides_images(rl_present *p, int style, uint32_t cw, uint32_t ch, int32_t format)
{
    if (style == RL_SIDES_BLACK)
        return image_make(p, &p->black, 1, 1, format);
    for (int i = 0; i < 4; i++) {
        uint32_t w = cw >> (i + 1), h = ch >> (i + 1);
        if (!image_make(p, &p->blur[i], w ? w : 1, h ? h : 1, format))
            return false;
    }
    return true;
}

/**
 * @brief Records the sides over the picture just drawn at `at` in dst (TRANSFER_DST): sw window pixels each side,
 * black, or the picture img (cw by ch, TRANSFER_SRC) out of focus: halved four times by linear blits, doubled twice
 * back to a quarter, and that quarter's sides stretched over them (rl_post_sides_apply makes the same on the CPU).
 */
static void sides_record(rl_present *p, rlvk_handle img, uint32_t cw, uint32_t ch, rlvk_handle dst,
                         const rl_present_rect *at, int style, float x0, uint32_t sw)
{
    const uint32_t xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t wr = RLVK_ACCESS_TRANSFER_WRITE_BIT, rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    const int32_t dl = RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, sl = RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    rlvk_handle from;
    int32_t fw, fh, q;
    if (style == RL_SIDES_BLUR) {
        rlvk_handle prev = img;
        uint32_t pw = cw, ph = ch;
        for (int i = 0; i < 4; i++) {
            image *b = &p->blur[i];
            layout(p, b->image, RLVK_IMAGE_LAYOUT_UNDEFINED, dl, 0, wr, xfer, xfer);
            blit(p, prev, pw, ph, b->image, 0, 0, b->w, b->h, RLVK_FILTER_LINEAR);
            layout(p, b->image, dl, sl, wr, rd, xfer, xfer);
            prev = b->image;
            pw = b->w;
            ph = b->h;
        }
        for (int i = 2; i >= 1; i--) {
            image *b = &p->blur[i], *s = &p->blur[i + 1];
            layout(p, b->image, sl, dl, rd, wr, xfer, xfer);
            blit(p, s->image, s->w, s->h, b->image, 0, 0, b->w, b->h, RLVK_FILTER_LINEAR);
            layout(p, b->image, dl, sl, wr, rd, xfer, xfer);
        }
        from = p->blur[1].image;
        fw = (int32_t)p->blur[1].w;
        fh = (int32_t)p->blur[1].h;
        q = (int32_t)rl_post_sides_width(x0, (uint32_t)fw);
        q = q ? q : 1;
    } else {
        layout(p, p->black.image, RLVK_IMAGE_LAYOUT_UNDEFINED, dl, 0, wr, xfer, xfer);
        rlvk_clear_color black = { .float32 = { 0, 0, 0, 1 } };
        rlvk_image_subresource_range all = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        p->d->vkCmdClearColorImage(p->cmd, p->black.image, dl, &black, 1, &all);
        layout(p, p->black.image, dl, sl, wr, rd, xfer, xfer);
        from = p->black.image;
        fw = fh = q = 1;
    }
    layout(p, dst, dl, dl, wr, wr, xfer, xfer);
    blit_rect(p, from, 0, 0, q, fh, dst, at->x, at->y, sw, at->h, RLVK_FILTER_LINEAR);
    blit_rect(p, from, fw - q, 0, fw, fh, dst, at->x + at->w - sw, at->y, sw, at->h, RLVK_FILTER_LINEAR);
}

static bool is_srgb(int32_t f) { return f == RLVK_FORMAT_R8G8B8A8_SRGB || f == RLVK_FORMAT_B8G8R8A8_SRGB; }

/** @brief Packs a w by h RGB888 frame into RGBA8 words, turned the way transform turns the swapchain's content. */
static void pack_turned(uint32_t *dst, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t transform)
{
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++, rgb += 3) {
            uint32_t word = (uint32_t)rgb[0] | (uint32_t)rgb[1] << 8 | (uint32_t)rgb[2] << 16 | 0xff000000u;
            size_t at;
            if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR)
                at = (size_t)x * h + (h - 1 - y);
            else if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)
                at = (size_t)(w - 1 - x) * h + y;
            else if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR)
                at = (size_t)(h - 1 - y) * w + (w - 1 - x);
            else
                at = (size_t)y * w + x;
            dst[at] = word;
        }
}

static void copy_whole(rl_present *p, rlvk_handle from, rlvk_handle to, uint32_t w, uint32_t h)
{
    rlvk_image_copy c = {
        .srcSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .extent = { w, h, 1 },
    };
    p->d->vkCmdCopyImage(p->cmd, from, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to,
                         RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
}

#if RL_HAVE_SCREENFX
static void screenfx_reset(rl_present *p)
{
    rlsfx_free(p->screenfx.chain);
    p->screenfx.chain = NULL;
    image_free(p, &p->screenfx.input);
    image_free(p, &p->screenfx.output);
    p->screenfx.frame = 0;
}

static bool screenfx_refuse(rl_present *p, const char *why)
{
    rl_log(RL_LOG_WARN, "screenfx", "screen shader %s refused: %s; using normal scaling", p->screenfx.preset, why);
    p->screenfx.refused = true;
    return false;
}

static bool screenfx_path(const char *preset, char *path, size_t cap)
{
    bool absolute = preset[0] == '/';
#ifdef _WIN32
    absolute = absolute || (preset[0] == '\\' && preset[1] == '\\') ||
               (preset[0] && preset[1] == ':' && (preset[2] == '\\' || preset[2] == '/'));
#endif
    if (absolute) {
        int n = snprintf(path, cap, "%s", preset);
        return n >= 0 && (size_t)n < cap;
    }
    char user[2048];
    if (!rl_settings_user_dir(user, sizeof user, "relift"))
        return false;
    if (!strncmp(preset, "relift:", 7)) {
        char dir[2048];
        int n = snprintf(dir, sizeof dir, "%s/cache/screen-looks", user);
        if (n < 0 || (size_t)n >= sizeof dir)
            return false;
        return rlsfx_look_write(dir, preset + 7, path, cap) != 0;
    }
    int n = snprintf(path, cap, "%s/screen-shaders/%s", user, preset);
    return n >= 0 && (size_t)n < cap;
}

static bool screenfx_device_ready(const rlvk_dev *d)
{
    if (rlsfx_abi() != RLSFX_ABI)
        return false;
    rlvk_queue_family_properties families[16];
    uint32_t count = sizeof families / sizeof families[0];
    d->vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &count, families);
    const uint32_t needed = RLVK_QUEUE_GRAPHICS_BIT | RLVK_QUEUE_COMPUTE_BIT;
    return d->family < count && (families[d->family].queueFlags & needed) == needed;
}

static bool screenfx_matches(const image *im, uint32_t w, uint32_t h, int32_t format)
{
    return im->image && im->w == w && im->h == h && im->format == format;
}

/** @brief Called after the present fence retires, before recording. Release chain-owned views before their images. */
static bool screenfx_prepare(rl_present *p, uint32_t w, uint32_t h, const rl_present_rect *at, int32_t format,
                             unsigned strength)
{
    char preset[sizeof p->screenfx.preset] = "";
    rl_setting_text("picture.screen_shader", RL_SOURCE_ENV, preset, sizeof preset);
    if (strcmp(p->screenfx.preset, preset)) {
        screenfx_reset(p);
        strcpy(p->screenfx.preset, preset);
        p->screenfx.refused = false;
    }
    if (p->screenfx.refused) {
        if (p->screenfx.chain)
            screenfx_reset(p);
        return false;
    }
    if (!*preset || !strength)
        return false;
    if (p->screenfx.chain) {
        if (screenfx_matches(&p->screenfx.input, w, h, format) &&
            screenfx_matches(&p->screenfx.output, at->w, at->h, format))
            return true;
        screenfx_reset(p);
    }
    if (strlen(preset) == sizeof preset - 1)
        return screenfx_refuse(p, "preset name is too long");
    const rlvk_dev *d = p->d;
    if (!screenfx_device_ready(d))
        return screenfx_refuse(p, "incompatible ScreenFX ABI or Vulkan presenter queue");
    char path[4096] = "";
    if (!screenfx_path(preset, path, sizeof path))
        return screenfx_refuse(p, *path ? path : "cannot resolve preset path");
    if (!image_make(p, &p->screenfx.input, w, h, format) ||
        !image_make_for(p, &p->screenfx.output, at->w, at->h, format, RLVK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        screenfx_reset(p);
        return screenfx_refuse(p, "cannot allocate filter images");
    }
    rlsfx_vulkan vk = { .instance = (uint64_t)d->instance,
                        .physical_device = (uint64_t)d->phys,
                        .device = (uint64_t)d->device,
                        .queue = (uint64_t)d->queue };
    _Static_assert(sizeof vk.get_instance_proc_addr == sizeof d->gipa, "ScreenFX Vulkan dispatch ABI");
    memcpy(&vk.get_instance_proc_addr, &d->gipa, sizeof vk.get_instance_proc_addr);
    char why[1024] = "";
    rl_vkdev_queue_lock();
    p->screenfx.chain = rlsfx_new(&vk, path, why, sizeof why);
    rl_vkdev_queue_unlock();
    if (!p->screenfx.chain) {
        screenfx_reset(p);
        return screenfx_refuse(p, why);
    }
    return true;
}

static bool screenfx_record(rl_present *p, rlvk_handle source, rlvk_handle dst, const rl_present_rect *at)
{
    const uint32_t xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT, all = RLVK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const uint32_t wr = RLVK_ACCESS_TRANSFER_WRITE_BIT, rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    const uint32_t color = RLVK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const image *in = &p->screenfx.input, *out = &p->screenfx.output;
    layout(p, in->image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, wr, xfer, xfer);
    copy_whole(p, source, in->image, in->w, in->h);
    layout(p, in->image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, wr,
           RLVK_ACCESS_SHADER_READ_BIT | rd, xfer, all);
    layout(p, out->image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, color, xfer,
           all);
    rlsfx_image input = { (uint64_t)in->image, (uint32_t)in->format, in->w, in->h };
    rlsfx_image output = { (uint64_t)out->image, (uint32_t)out->format, out->w, out->h };
    char why[1024] = "";
    if (!rlsfx_frame(p->screenfx.chain, (uint64_t)p->cmd, &input, &output, p->screenfx.frame, why, sizeof why))
        return screenfx_refuse(p, why);
    p->screenfx.frame++;
    layout(p, out->image, RLVK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
           color, rd, all, xfer);
    if (dst)
        blit(p, out->image, out->w, out->h, dst, at->x, at->y, at->w, at->h, RLVK_FILTER_NEAREST);
    return true;
}
#endif

int32_t rl_present_slot_format(int32_t swapchain_format)
{
    return is_srgb(swapchain_format) ? RLVK_FORMAT_R8G8B8A8_SRGB : RLVK_FORMAT_R8G8B8A8_UNORM;
}

static int32_t source_format(const rl_present *p)
{
    return rl_present_slot_format(__atomic_load_n(&p->sc_format, __ATOMIC_RELAXED));
}

/** @brief Makes the blend pass's pipeline (overlay.comp) and its descriptor set, once; false (logged) when it cannot. */
static bool ov_pipeline(rl_present *p)
{
    if (p->ov_pipe)
        return true;
    const rlvk_dev *d = p->d;
    rlvk_descriptor_set_layout_binding bind[2];
    for (uint32_t i = 0; i < 2; i++)
        bind[i] = (rlvk_descriptor_set_layout_binding){
            .binding = i,
            .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT,
        };
    rlvk_descriptor_set_layout_create_info sl = {
        .sType = RLVK_ST_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = bind,
    };
    rlvk_result r = d->vkCreateDescriptorSetLayout(d->device, &sl, NULL, &p->ov_set_layout);
    if (r != RLVK_SUCCESS)
        return fail("overlay vkCreateDescriptorSetLayout", r);
    rlvk_push_constant_range pcr = { .stageFlags = RLVK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(ov_params) };
    rlvk_pipeline_layout_create_info pl = {
        .sType = RLVK_ST_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &p->ov_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &pcr,
    };
    if ((r = d->vkCreatePipelineLayout(d->device, &pl, NULL, &p->ov_layout)) != RLVK_SUCCESS)
        return fail("overlay vkCreatePipelineLayout", r);
    rlvk_shader_module_create_info sm = {
        .sType = RLVK_ST_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof rl_post_spv_overlay,
        .pCode = rl_post_spv_overlay,
    };
    rlvk_handle module = 0;
    if ((r = d->vkCreateShaderModule(d->device, &sm, NULL, &module)) != RLVK_SUCCESS)
        return fail("overlay vkCreateShaderModule", r);
    rlvk_compute_pipeline_create_info cp = {
        .sType = RLVK_ST_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = RLVK_ST_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = RLVK_SHADER_STAGE_COMPUTE_BIT,
            .module = module,
            .pName = "main",
        },
        .layout = p->ov_layout,
        .basePipelineIndex = -1,
    };
    r = d->vkCreateComputePipelines(d->device, 0, 1, &cp, NULL, &p->ov_pipe);
    d->vkDestroyShaderModule(d->device, module, NULL);
    if (r != RLVK_SUCCESS) {
        p->ov_pipe = 0;
        return fail("overlay vkCreateComputePipelines", r);
    }
    rlvk_descriptor_pool_size ps = { .type = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 2 };
    rlvk_descriptor_pool_create_info dp = {
        .sType = RLVK_ST_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &ps,
    };
    if ((r = d->vkCreateDescriptorPool(d->device, &dp, NULL, &p->ov_dpool)) != RLVK_SUCCESS)
        return fail("overlay vkCreateDescriptorPool", r);
    rlvk_descriptor_set_allocate_info da = {
        .sType = RLVK_ST_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = p->ov_dpool,
        .descriptorSetCount = 1,
        .pSetLayouts = &p->ov_set_layout,
    };
    if ((r = d->vkAllocateDescriptorSets(d->device, &da, &p->ov_set)) != RLVK_SUCCESS)
        return fail("overlay vkAllocateDescriptorSets", r);
    return true;
}

/**
 * @brief Readies the blend pass for a w by h swapchain image (after the frame fence): the pipeline, the frame image
 * and buffer, and the overlay buffer with the rows that changed copied in. False when the pass cannot run, which
 * leaves the frame without its overlay (logged once).
 */
static bool ov_ready(rl_present *p, uint32_t w, uint32_t h, int32_t format, bool over, rlvk_size effect_bytes)
{
    const rlvk_dev *d = p->d;
    if (p->ov_failed)
        return false;
    rlvk_size fbytes = (rlvk_size)w * h * (p->output_turn ? 8 : 4) + effect_bytes;
    rlvk_size obytes = over ? (rlvk_size)p->ov_w * p->ov_h * 4 : 4;
#ifndef __ANDROID__
    /* the last frame's commands may still use the image and buffers that change now */
    if ((p->frame.image && (p->frame.w != w || p->frame.h != h || p->frame.format != format)) ||
        (p->fr_buf.buffer && p->fr_buf.size < fbytes) || (p->ov_buf.buffer && p->ov_buf.size < obytes))
        idle(p);
#endif
    bool ok = ov_pipeline(p) && image_make(p, &p->frame, w, h, format);
    if (ok && p->fr_buf.size < fbytes) {
        rlvk_buf next = {0};
        if (!rl_vkdev_buf_make(d, &next, fbytes,
                              RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT | RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                  RLVK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              false, false)) {
            rl_vkdev_buf_free(d, &next);
            return false;
        }
        rl_vkdev_buf_free(d, &p->fr_buf);
        p->fr_buf = next;
        p->ov_bound_fr = 0;
    }
    if (ok && p->ov_buf.size < obytes) {
        rlvk_buf next = { 0 };
        if (!rl_vkdev_buf_make(d, &next, obytes, RLVK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, false)) {
            rl_vkdev_buf_free(d, &next);
            return false;
        }
        rl_vkdev_buf_free(d, &p->ov_buf);
        p->ov_buf = next;
        p->ov_bound_ov = 0;
        p->ov_upload_all = true;
    }
    if (!ok) {
        p->ov_failed = true;
        rl_log(RL_LOG_WARN, "present", "the overlay pass is off: frames show without the on-screen controller");
        return false;
    }
    uint32_t y0 = p->ov_upload_all ? 0 : p->ov_y0, y1 = p->ov_upload_all ? p->ov_h : p->ov_y1;
    if (y1 > p->ov_h)
        y1 = p->ov_h;
    if (over) {
        if (y0 < y1) {
            size_t row = (size_t)p->ov_w * 4;
            memcpy((uint8_t *)p->ov_buf.map + y0 * row, p->ov_px + y0 * row, (y1 - y0) * row);
            rl_vkdev_buf_flush(d, &p->ov_buf);
        }
        p->ov_upload_all = false;
        p->ov_y0 = p->ov_y1 = 0;
    }
    /* A buffer made again can get the handle of the one it replaced, so a remake clears ov_bound_fr. */
    if (p->ov_bound_fr != p->fr_buf.buffer || p->ov_bound_ov != p->ov_buf.buffer) {
        rlvk_descriptor_buffer_info info[2] = {
            { .buffer = p->fr_buf.buffer, .range = p->fr_buf.size },
            { .buffer = p->ov_buf.buffer, .range = p->ov_buf.size },
        };
        rlvk_write_descriptor_set wr[2];
        for (uint32_t i = 0; i < 2; i++)
            wr[i] = (rlvk_write_descriptor_set){
                .sType = RLVK_ST_WRITE_DESCRIPTOR_SET,
                .dstSet = p->ov_set,
                .dstBinding = i,
                .descriptorCount = 1,
                .descriptorType = RLVK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &info[i],
            };
        d->vkUpdateDescriptorSets(d->device, 2, wr, 0, NULL);
        p->ov_bound_fr = p->fr_buf.buffer;
        p->ov_bound_ov = p->ov_buf.buffer;
    }
    return true;
}

/** @brief The quarter turns of transform, as overlay.comp counts them. */
static uint32_t ov_turn(uint32_t transform)
{
    if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR)
        return 1;
    if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR)
        return 2;
    if (transform & RLVK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)
        return 3;
    return 0;
}

/**
 * @brief Records the blend pass: the frame image (the picture as it would go to the swapchain, TRANSFER_DST) through
 * the frame buffer and overlay.comp into swapchain image sc, left in TRANSFER_DST.
 */
static void ov_record(rl_present *p, rlvk_handle sc, uint32_t transform, uint32_t lw, uint32_t lh, bool over,
                      bool capture, rlvk_handle effect, const rl_present_rect *at, unsigned strength)
{
    const rlvk_dev *d = p->d;
    const uint32_t xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT, cs = RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    const uint32_t wr = RLVK_ACCESS_TRANSFER_WRITE_BIT, rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    uint32_t w = p->frame.w, h = p->frame.h;
    layout(p, p->frame.image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, wr, rd,
           xfer, xfer);
    rlvk_buffer_image_copy whole = {
        .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageExtent = { w, h, 1 },
    };
    d->vkCmdCopyImageToBuffer(p->cmd, p->frame.image, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->fr_buf.buffer, 1,
                              &whole);
    if (effect) {
        rlvk_buffer_image_copy filtered = whole;
        filtered.bufferOffset = (rlvk_size)w * h * (p->output_turn ? 8 : 4);
        filtered.imageExtent = (rlvk_extent3d){at->w, at->h, 1};
        d->vkCmdCopyImageToBuffer(p->cmd, effect, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->fr_buf.buffer, 1,
                                  &filtered);
    }
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = wr | RLVK_ACCESS_HOST_WRITE_BIT,
                               .dstAccessMask = RLVK_ACCESS_SHADER_READ_BIT | RLVK_ACCESS_SHADER_WRITE_BIT };
    d->vkCmdPipelineBarrier(p->cmd, xfer | RLVK_PIPELINE_STAGE_HOST_BIT, cs, 0, 1, &mb, 0, NULL, 0, NULL);
    int32_t f = p->sc_format;
    ov_params pc = {
        .width = w,
        .height = h,
        .view_w = lw,
        .view_h = lh,
        .over_w = over ? p->ov_w : 0,
        .over_h = over ? p->ov_h : 0,
        .turn = ov_turn(transform),
        .swap_rb = f == RLVK_FORMAT_B8G8R8A8_UNORM || f == RLVK_FORMAT_B8G8R8A8_SRGB ||
                   f == RLVK_FORMAT_A2R10G10B10_UNORM_PACK32,
        .peak = p->hdr_peak,
        .paper = p->hdr_paper,
        .fx_x = at->x, .fx_y = at->y, .fx_w = at->w, .fx_h = at->h,
        .fx_strength = effect ? strength / 100.0f : 0.0f,
    };
    if (p->output_turn) {
        pc.swap_rb |= (p->output_turn << 1) | (capture ? 8u : 0u);
        whole.bufferOffset = (rlvk_size)w * h * 4;
        whole.imageExtent.width = h;
        whole.imageExtent.height = w;
    }
    d->vkCmdBindPipeline(p->cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->ov_pipe);
    d->vkCmdBindDescriptorSets(p->cmd, RLVK_PIPELINE_BIND_POINT_COMPUTE, p->ov_layout, 0, 1, &p->ov_set, 0, NULL);
    d->vkCmdPushConstants(p->cmd, p->ov_layout, RLVK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    d->vkCmdDispatch(p->cmd, (w + 15) / 16, (h + 15) / 16, 1);
    mb.srcAccessMask = RLVK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = rd;
    d->vkCmdPipelineBarrier(p->cmd, cs, xfer, 0, 1, &mb, 0, NULL, 0, NULL);
    layout(p, sc, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, wr, xfer, xfer);
    d->vkCmdCopyBufferToImage(p->cmd, p->fr_buf.buffer, sc, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole);
}

void rl_present_set_overlay(rl_present *p, const rl_present_overlay *ov)
{
    if (!p)
        return;
    pthread_mutex_lock(&p->lock);
    p->ov_on = ov && ov->pixels;
    if (p->ov_on)
        p->ov = *ov;
    else
        memset(&p->ov, 0, sizeof p->ov);
    p->ov_px = NULL;
    p->ov_due = true;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
}

/**
 * @brief The presenter's timestamps for gpu.profile: two per present, read when its fence is next waited for, and two
 * around frame generation's make in it.
 */
static struct {
    bool tried, pending, make_pending;
    /** @brief The draw being recorded writes the timestamps (its queries 0 to 3 are reset). */
    bool timing;
    rlvk_handle pool;
    void(RLVK_CALL *write)(rlvk_handle, uint32_t, rlvk_handle, uint32_t);
    void(RLVK_CALL *reset)(rlvk_handle, rlvk_handle, uint32_t, uint32_t);
    int32_t(RLVK_CALL *get)(rlvk_handle, rlvk_handle, uint32_t, uint32_t, size_t, void *, uint64_t, uint32_t);
    uint64_t ticks, presents, make_ticks, makes;
} g_pt;

static bool gpu_timed(const rlvk_dev *d)
{
    if (!g_pt.tried) {
        g_pt.tried = true;
        if (!rl_setting_bool("gpu.profile"))
            return false;
        int32_t(RLVK_CALL * create)(rlvk_handle, const void *, const void *, rlvk_handle *);
        rlvk_proc f = d->vkGetDeviceProcAddr(d->device, "vkCreateQueryPool");
        memcpy(&create, &f, sizeof f);
        f = d->vkGetDeviceProcAddr(d->device, "vkCmdWriteTimestamp");
        memcpy(&g_pt.write, &f, sizeof f);
        f = d->vkGetDeviceProcAddr(d->device, "vkCmdResetQueryPool");
        memcpy(&g_pt.reset, &f, sizeof f);
        f = d->vkGetDeviceProcAddr(d->device, "vkGetQueryPoolResults");
        memcpy(&g_pt.get, &f, sizeof f);
        /* VkQueryPoolCreateInfo: sType 11, query type 2 (timestamp), 2 queries. */
        struct {
            int32_t sType;
            const void *pNext;
            uint32_t flags;
            int32_t queryType;
            uint32_t queryCount;
            uint32_t stats;
        } qi = { 11, NULL, 0, 2, 4, 0 };
        if (!create || !g_pt.write || !g_pt.reset || !g_pt.get || create(d->device, &qi, NULL, &g_pt.pool) != 0)
            g_pt.pool = 0;
    }
    return g_pt.pool != 0;
}

void rl_present_gpu_stats(uint64_t *ticks, uint64_t *presents)
{
    *ticks = __atomic_load_n(&g_pt.ticks, __ATOMIC_RELAXED);
    *presents = __atomic_load_n(&g_pt.presents, __ATOMIC_RELAXED);
}

void rl_present_make_stats(uint64_t *ticks, uint64_t *makes)
{
    *ticks = __atomic_load_n(&g_pt.make_ticks, __ATOMIC_RELAXED);
    *makes = __atomic_load_n(&g_pt.makes, __ATOMIC_RELAXED);
}

/** @brief Adds the last present's GPU time once its fence was waited for. */
static void gpu_time_read(const rlvk_dev *d)
{
    uint64_t ts[2];
    if (!g_pt.pending)
        return;
    g_pt.pending = false;
    /* VK_QUERY_RESULT_64_BIT */
    if (g_pt.get(d->device, g_pt.pool, 0, 2, sizeof ts, ts, sizeof ts[0], 1) == 0 && ts[1] >= ts[0]) {
        __atomic_add_fetch(&g_pt.ticks, ts[1] - ts[0], __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_pt.presents, 1, __ATOMIC_RELAXED);
    }
    if (g_pt.make_pending && g_pt.get(d->device, g_pt.pool, 2, 2, sizeof ts, ts, sizeof ts[0], 1) == 0 &&
        ts[1] >= ts[0]) {
        __atomic_add_fetch(&g_pt.make_ticks, ts[1] - ts[0], __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_pt.makes, 1, __ATOMIC_RELAXED);
    }
    g_pt.make_pending = false;
}

/** @brief Records the frame into swapchain image index: upload, post passes, clear, scale. A still replaces it. */
/**
 * @brief Frame generation in a draw's recording: the set's make first (on the first made frame of a set), then the
 * made frame this draw shows in place of the slot's picture (*img). A failed make shows the game's frame.
 */
static void made_source(rl_present *p, rlvk_handle *img)
{
#if defined(__ANDROID__)
    if (p->predicting) {
        *img = p->prediction.image;
        p->drew.source = "extrapolated";
        return;
    }
#endif
    const rlvk_dev *d = p->d;
    if (p->fg_make_due) {
        p->fg_make_due = false;
        const slot *sp = &p->slots[p->prev_slot], *sc = &p->slots[p->cur_slot];
        const image *a = &sp->im, *b = &sc->im;
        rl_fg_frame fp = { (uint64_t)a->image, a->format, a->w, a->h, sp->fg_hud_field },
                    fc = { (uint64_t)b->image, b->format, b->w, b->h, sc->fg_hud_field };
        rl_post_device dev = { .instance = (uint64_t)d->instance,
                               .physical_device = (uint64_t)d->phys,
                               .device = (uint64_t)d->device,
                               .queue = (uint64_t)d->queue,
                               .queue_family = d->family };
        rlvk_gipa_fn gdpa = (rlvk_gipa_fn)d->gipa(d->instance, "vkGetDeviceProcAddr");
        memcpy(&dev.get_device_proc_addr, &gdpa, sizeof gdpa);
        bool timed = g_pt.pool && g_pt.timing;
        if (timed)
            g_pt.write(p->cmd, RLVK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_pt.pool, 2);
        p->fg_make_failed = !rl_fg_make(&dev, (uint64_t)p->cmd, p->fg_field, &fp, &fc, p->fg_made_n,
                                        p->phased ? p->phase : NULL, p->fg_made);
        if (timed) {
            g_pt.write(p->cmd, RLVK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pt.pool, 3);
            g_pt.make_pending = !p->fg_make_failed;
        }
    }
    if (p->fg_show < 0 || p->fg_make_failed)
        return;
    rlvk_memory_barrier mb = { .sType = RLVK_ST_MEMORY_BARRIER,
                               .srcAccessMask = RLVK_ACCESS_SHADER_WRITE_BIT | RLVK_ACCESS_TRANSFER_WRITE_BIT,
                               .dstAccessMask = RLVK_ACCESS_TRANSFER_READ_BIT };
    d->vkCmdPipelineBarrier(p->cmd, RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | RLVK_PIPELINE_STAGE_TRANSFER_BIT,
                            RLVK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    *img = (rlvk_handle)p->fg_made[p->fg_show];
    p->drew.source = "made";
}

static bool record(rl_present *p, uint32_t index, bool capture)
{
    const rlvk_dev *d = p->d;
    const uint32_t xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t wr = RLVK_ACCESS_TRANSFER_WRITE_BIT, rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    bool still = p->still_shown;
    const uint8_t *cpu_px = still ? p->still : p->work;
    uint32_t pw = still ? p->still_w : p->work_w, ph = still ? p->still_h : p->work_h;
    uint32_t psw = still ? p->still_w : p->work_sw, psh = still ? p->still_h : p->work_sh;
    bool pfit = still ? false : p->work_fit;
    bool gpu = !still && p->cur_slot >= 0;
    uint32_t t = gpu ? RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : p->sc_transform;
    bool quarter = (t & QUARTER_TURNS) != 0;
    uint32_t lw = quarter ? p->sc_h : p->sc_w, lh = quarter ? p->sc_w : p->sc_h;
    uint32_t fw = quarter ? ph : pw, fh = quarter ? pw : ph;
    /* A still taken away before the first frame arrives leaves nothing to show: skip the pass. */
    if (!fw || !fh)
        return false;
    int32_t src_format = source_format(p);
    rlvk_handle img = 0;
    uint32_t cw = fw, ch = fh;
    rl_present_rect logical, at;
    int32_t ov_at[4];
    if (!still && p->ov_on && p->ov.place && p->ov.place(p->ov.user, ov_at) && ov_at[2] > 0 && ov_at[3] > 0 &&
        ov_at[0] >= 0 && ov_at[1] >= 0 && (uint32_t)(ov_at[0] + ov_at[2]) <= lw && (uint32_t)(ov_at[1] + ov_at[3]) <= lh)
        logical = (rl_present_rect){ (uint32_t)ov_at[0], (uint32_t)ov_at[1], (uint32_t)ov_at[2], (uint32_t)ov_at[3] };
    else
        rl_present_place(psw, psh, lw, lh, rl_post_integer(pfit), &logical);
    if (!still)
        rl_post_gpu_target(quarter ? logical.h : logical.w, quarter ? logical.w : logical.h);
    bool post = false;
    if (!still && !p->post_failed && rl_post_gpu_wanted()) {
        if (!p->post && !(p->post = rl_post_gpu_new()))
            p->post_failed = true;
        post = p->post && rl_post_gpu_plan(p->post, fw, fh, &cw, &ch);
    }
    if (!post) {
        cw = fw;
        ch = fh;
    }
    rl_present_turn(&logical, lw, lh, t, &at);
    bool hdr = p->hdr_peak > 0;
    unsigned strength = 0;
    rlvk_handle effect = 0;
#if RL_HAVE_SCREENFX
    if (!still && at.w && at.h) {
        strength = (unsigned)rl_setting_int("picture.screen_shader_strength");
        if (!screenfx_prepare(p, cw, ch, &at, src_format, strength))
            strength = 0;
    }
#endif
    bool mix = strength && strength < 100;
    rlvk_size effect_bytes = mix ? (rlvk_size)at.w * at.h * 4 : 0;
    bool want_overlay = !still && p->ov_on && p->ov_px && p->ov_w && p->ov_h;
    bool required = hdr || p->output_turn;
    bool over = want_overlay && ov_ready(p, p->sc_w, p->sc_h, src_format, true, effect_bytes);
    bool compose = over || required || mix;
    if (compose && !over && !ov_ready(p, p->sc_w, p->sc_h, src_format, false, effect_bytes)) {
        if (!mix)
            return false;
        strength = 0;
        over = want_overlay && ov_ready(p, p->sc_w, p->sc_h, src_format, true, 0);
        compose = over || required;
        if (required && !over && !ov_ready(p, p->sc_w, p->sc_h, src_format, false, 0))
            return false;
    }
    float sides_x0 = 0.0f;
    int sides = still || quarter ? RL_SIDES_OFF : rl_post_sides_now(&sides_x0);
    uint32_t sides_w = sides && at.h ? rl_post_sides_width(sides_x0, at.w) : 0;
    if (sides_w && !sides_images(p, sides, cw, ch, src_format))
        sides_w = 0;
    if (!still) {
        pthread_mutex_lock(&p->lock);
        p->shown_at = logical;
        p->shown_fw = p->work_w;
        p->shown_fh = p->work_h;
        pthread_mutex_unlock(&p->lock);
    }
    int sampling = rl_post_sampling(cw, ch, at.w, at.h);
    bool sharp = sampling == RL_POST_SAMPLE_SHARP;
    p->drew.source = still ? "still" : gpu ? "slot" : "host pixels";
    p->drew.slot = gpu ? p->cur_slot : -1;
    p->drew.src_format = gpu ? p->slots[p->cur_slot].im.format : src_format;
    p->drew.fw = fw;
    p->drew.fh = fh;
    p->drew.cw = cw;
    p->drew.ch = ch;
    p->drew.sampling = (uint32_t)sampling;
    p->drew.at = at;
    p->drew.post = post;
    p->drew.over = over;
    uint32_t kx = at.w / cw, ky = at.h / ch;
    kx = kx ? kx : 1;
    ky = ky ? ky : 1;
    image *slot_im = gpu ? &p->slots[p->cur_slot].im : NULL;
    bool copy_slot = gpu && slot_im->format != src_format;
    if ((!gpu || copy_slot) && !image_make(p, &p->src, fw, fh, src_format))
        return false;
    if ((sharp && !image_make(p, &p->pre, cw * kx, ch * ky, src_format)) ||
        (post && !image_make(p, &p->pic, cw, ch, src_format)))
        return false;
    if (!gpu) {
        rlvk_size bytes = (rlvk_size)fw * fh * 4;
        if (p->stage.size < bytes &&
            !rl_vkdev_buf_make(d, &p->stage, bytes, RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, false))
            return false;
        pack_turned(p->stage.map, cpu_px, pw, ph, t);
        rl_vkdev_buf_flush(d, &p->stage);
    }
    rlvk_size cap_bytes = (rlvk_size)p->sc_w * p->sc_h * 4;
    if (capture && p->readback.size < cap_bytes &&
        !rl_vkdev_buf_make(d, &p->readback, cap_bytes, RLVK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
        return false;

    rlvk_command_buffer_begin_info bi = {
        .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
        .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    rlvk_result r = d->vkBeginCommandBuffer(p->cmd, &bi);
    bool timed = r == RLVK_SUCCESS && gpu_timed(d);
    g_pt.timing = timed;
    if (timed) {
        g_pt.reset(p->cmd, g_pt.pool, 0, 4);
        g_pt.write(p->cmd, RLVK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pt.pool, 0);
    }
    if (r != RLVK_SUCCESS)
        return fail("vkBeginCommandBuffer", r);
    rlvk_handle sc = p->images[index];
#ifdef __ANDROID__
    if (p->layer_image)
        sc = p->layer_image;
#endif
    rlvk_handle dst = compose ? p->frame.image : sc;
    if (!gpu) {
        layout(p, p->src.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, wr,
               RLVK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, xfer);
        rlvk_buffer_image_copy copy = {
            .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageExtent = { fw, fh, 1 },
        };
        d->vkCmdCopyBufferToImage(p->cmd, p->stage.buffer, p->src.image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                  &copy);
        layout(p, p->src.image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, wr, rd,
               xfer, xfer);
        img = p->src.image;
    } else if (copy_slot) {
        layout(p, p->src.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, wr,
               RLVK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, xfer);
        copy_whole(p, slot_im->image, p->src.image, fw, fh);
        layout(p, p->src.image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, wr, rd,
               xfer, xfer);
        img = p->src.image;
    } else {
        img = slot_im->image;
        made_source(p, &img);
    }
    if (post) {
        layout(p, p->pic.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, wr,
               RLVK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, xfer);
        if (!rl_post_gpu_record(p->post, (uint64_t)p->cmd, (uint64_t)img, fw, fh, (uint64_t)p->pic.image, cw, ch)) {
            d->vkEndCommandBuffer(p->cmd);
            return false;
        }
        layout(p, p->pic.image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, wr, rd,
               xfer, xfer);
        img = p->pic.image;
    }
    layout(p, dst, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, wr, xfer, xfer);
    rlvk_clear_color black = { .float32 = { 0, 0, 0, 1 } };
    rlvk_image_subresource_range all = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    d->vkCmdClearColorImage(p->cmd, dst, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    layout(p, dst, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, wr, wr, xfer, xfer);
    if (at.w && at.h) {
        bool filtered = false;
#if RL_HAVE_SCREENFX
        if (strength && screenfx_record(p, img, strength == 100 ? dst : 0, &at)) {
            filtered = strength == 100;
            if (!filtered)
                effect = p->screenfx.output.image;
        }
#endif
        if (!filtered && sharp) {
            layout(p, p->pre.image, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, wr, xfer,
                   xfer);
            blit(p, img, cw, ch, p->pre.image, 0, 0, p->pre.w, p->pre.h, RLVK_FILTER_NEAREST);
            layout(p, p->pre.image, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, wr,
                   rd, xfer, xfer);
            blit(p, p->pre.image, p->pre.w, p->pre.h, dst, at.x, at.y, at.w, at.h, RLVK_FILTER_LINEAR);
        } else if (!filtered) {
            blit(p, img, cw, ch, dst, at.x, at.y, at.w, at.h,
                 sampling == RL_POST_SAMPLE_LINEAR ? RLVK_FILTER_LINEAR : RLVK_FILTER_NEAREST);
        }
        if (sides_w)
            sides_record(p, img, cw, ch, dst, &at, sides, sides_x0, sides_w);
    }
    if (compose) {
        layout(p, dst, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, wr, wr, xfer,
               xfer);
        ov_record(p, sc, t, lw, lh, over, capture, effect, &at, strength);
    }
    if (capture && p->output_turn) {

        rlvk_buffer_copy back = { .size = (rlvk_size)p->sc_w * p->sc_h * 4 };
        d->vkCmdCopyBuffer(p->cmd, p->fr_buf.buffer, p->readback.buffer, 1, &back);
    } else if (capture) {
        layout(p, sc, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, wr, rd, xfer, xfer);
        rlvk_buffer_image_copy back = {
            .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageExtent = { p->sc_w, p->sc_h, 1 },
        };
        d->vkCmdCopyImageToBuffer(p->cmd, sc, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->readback.buffer, 1, &back);
        layout(p, sc, RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, RLVK_IMAGE_LAYOUT_PRESENT_SRC_KHR, rd, 0, xfer,
               RLVK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }
    if (capture) {
        rlvk_memory_barrier host = { .sType = RLVK_ST_MEMORY_BARRIER, .srcAccessMask = wr, .dstAccessMask = RLVK_ACCESS_HOST_READ_BIT };
        d->vkCmdPipelineBarrier(p->cmd, xfer, RLVK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    }
    if (!capture || p->output_turn) {
        layout(p, sc, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_PRESENT_SRC_KHR, wr, 0, xfer,
               RLVK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }
    if (timed) {
        g_pt.write(p->cmd, RLVK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pt.pool, 1);
        g_pt.pending = true;
    }
    r = d->vkEndCommandBuffer(p->cmd);
    return r == RLVK_SUCCESS || fail("vkEndCommandBuffer", r);
}

/** @brief Decodes packed HDR10 readback to an sRGB preview with the selected peak mapped to white. */
static void hdr_preview(const rl_present *p, uint8_t *pixels, size_t count)
{
    if (!p->hdr_peak)
        return;
    float light[1024];
    for (unsigned i = 0; i < 1024; i++) {
        double v = pow(i / 1023.0, 32.0 / 2523.0);
        double y = fmax(v - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - v * (2392.0 / 128.0));
        light[i] = (float)(pow(y, 16384.0 / 2610.0) * 10000.0 / p->hdr_peak);
    }
    uint8_t srgb[4096];
    for (unsigned i = 0; i < 4096; i++) {
        double v = i / 4095.0;
        srgb[i] = (uint8_t)(0.5 + 255.0 * (v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1.0 / 2.4) - 0.055));
    }
    unsigned red = p->sc_format == RLVK_FORMAT_A2R10G10B10_UNORM_PACK32 ? 20 : 0;
    for (size_t i = 0; i < count; i++) {
        uint8_t *rgba = pixels + i * 4;
        uint32_t u;
        memcpy(&u, rgba, sizeof u);
        float r = light[(u >> red) & 1023], g = light[(u >> 10) & 1023], b = light[(u >> (20 - red)) & 1023];
        float rgb[3] = { 1.660491f * r - 0.587641f * g - 0.072850f * b,
                         -0.124550f * r + 1.132900f * g - 0.008350f * b,
                         -0.018151f * r - 0.100579f * g + 1.118730f * b };
        for (unsigned c = 0; c < 3; c++)
            rgba[c] = srgb[rgb[c] <= 0 ? 0 : rgb[c] >= 1 ? 4095 : (unsigned)(rgb[c] * 4095 + 0.5f)];
        rgba[3] = 255;
    }
}

/** @brief Keeps the captured image of a frame, swapping B and R for a BGRA swapchain. */
static void keep_capture(rl_present *p)
{
    size_t n = (size_t)p->sc_w * p->sc_h;
    uint8_t *out = malloc(n * 4);
    if (!out)
        return;
    if (rl_vkdev_read_begin(p->d, &p->readback) != RLVK_SUCCESS) {
        free(out);
        return;
    }
    memcpy(out, p->readback.map, n * 4);
    rl_vkdev_read_end();
    hdr_preview(p, out, n);
    if (p->sc_format == RLVK_FORMAT_B8G8R8A8_UNORM || p->sc_format == RLVK_FORMAT_B8G8R8A8_SRGB)
        for (size_t i = 0; i < n; i++) {
            uint8_t t = out[i * 4];
            out[i * 4] = out[i * 4 + 2];
            out[i * 4 + 2] = t;
        }
    pthread_mutex_lock(&p->lock);
    free(p->captured);
    p->captured = out;
    p->cap_w = p->sc_w;
    p->cap_h = p->sc_h;
    p->capture_want = false;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
}

static void count_present(rl_present *p, uint64_t took_ns)
{
    uint64_t now = rl_clock_ns();
    pthread_mutex_lock(&p->lock);
    rl_present_stats *s = &p->stats;
    s->presented++;
    if (p->last_present_ns) {
        uint64_t gap = now - p->last_present_ns;
        s->sum_gap_ns += gap;
        s->max_gap_ns = gap > s->max_gap_ns ? gap : s->max_gap_ns;
    }
    s->sum_work_ns += took_ns;
    s->max_work_ns = took_ns > s->max_work_ns ? took_ns : s->max_work_ns;
    rl_present_stats copy = *s;
    pthread_mutex_unlock(&p->lock);
    rl_vkacct_present();
    rl_perf_present();
    p->last_present_ns = now;
    if (!p->last_log_ns)
        p->last_log_ns = now;
    if (now - p->last_log_ns >= STATS_EVERY_NS && copy.presented > 1) {
        p->last_log_ns = now;
        rl_log(RL_LOG_DEBUG, "present", "%llu presented, %llu replaced, gap avg %.2f ms max %.2f ms, work avg %.2f ms max %.2f ms",
               (unsigned long long)copy.presented, (unsigned long long)copy.replaced,
               (double)copy.sum_gap_ns / (double)(copy.presented - 1) / 1e6, (double)copy.max_gap_ns / 1e6,
               (double)copy.sum_work_ns / (double)copy.presented / 1e6, (double)copy.max_work_ns / 1e6);
    }
}

/**
 * @brief Whether the surface's size or turn differs from the swapchain's. A swapchain the surface calls suboptimal for
 * another reason (a turn it cannot take) is kept rather than made again each frame.
 */
static bool caps_moved(rl_present *p)
{
    rlvk_surface_capabilities caps;
    if (p->d->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(p->d->phys, p->surface, &caps) != RLVK_SUCCESS)
        return true;
    return caps.currentExtent.width != p->made_extent_w || caps.currentExtent.height != p->made_extent_h ||
           caps.currentTransform != p->made_current;
}

static rlvk_result wait_source(const rlvk_dev *d, const slot *s, uint64_t timeout)
{
    struct {
        int32_t sType;
        const void *pNext;
        rlvk_flags flags;
        uint32_t semaphoreCount;
        const rlvk_handle *pSemaphores;
        const uint64_t *pValues;
    } wi = { 1000207004, NULL, 0, 1, &s->wait_sem, &s->wait_value };
    return d->checked_WaitSemaphores ? rl_vkdev_result(d->checked_WaitSemaphores(d->device, &wi, timeout)) : -1;
}

#ifdef __ANDROID__
static bool source_finished(const rlvk_dev *d, const slot *s)
{
    if (!s->wait_sem)
        return true;
    rlvk_result r = wait_source(d, s, 0);
    return r == RLVK_SUCCESS || r == RLVK_ERROR_DEVICE_LOST;
}
#endif

static void release_slot(slot *s)
{
#ifdef __ANDROID__
    s->state = s->wait_sem ? SLOT_PENDING : SLOT_FREE;
#else
    s->state = SLOT_FREE;
#endif
}

static bool wait_draw(rl_present *p)
{
#ifdef __ANDROID__
    return wait_fence(p, p->fence, true) == RLVK_SUCCESS && surface_live(p);
#else
    const rlvk_dev *d = p->d;
    return rl_vkdev_result(d->checked_WaitForFences(d->device, 1, &p->fence, 1, UINT64_MAX)) == RLVK_SUCCESS;
#endif
}

/** @brief Wait for the last draw before returning its obsolete source slots to the producer. */
static bool retire_draw(rl_present *p)
{
    if (!wait_draw(p))
        return false;
    gpu_time_read(p->d);
    pthread_mutex_lock(&p->lock);
    for (uint32_t i = 0; i < SLOTS; i++)
        if (p->release_mask & (1u << i))
            release_slot(&p->slots[i]);
    p->release_mask = 0;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
    return true;
}

/** @brief A present the trace thread waits to be shown. */
typedef struct trace_job {
    rlvk_handle swapchain;
    uint64_t id, ready_ns, queued_ns;
    /** @brief The present showed a new frame (not a repaint of the last one for the overlay). */
    bool frame;
    rl_present *owner;
    int64_t refresh, period;
    uint64_t epoch;
    bool host_grid, flips;
} trace_job;

#define TRACE_QUEUE 32u
#define TRACE_WAIT_NS 200000000ull

static pthread_mutex_t g_trace_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_trace_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_trace_cond = PTHREAD_COND_INITIALIZER;
static trace_job g_trace_q[TRACE_QUEUE];
static uint32_t g_trace_head, g_trace_count;
static bool g_trace_started;
static bool g_trace_active;
static FILE *g_trace_file;

static void present_trace_finish(void)
{
    if (!rl_finish_file_lock(&g_trace_lock)) {
        fputs("relift: present trace may be incomplete (file busy)\n", stderr);
        return;
    }
    FILE *file = g_trace_file;
    g_trace_file = NULL;
    __atomic_store_n(&g_trace_active, false, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_trace_lock);
    if (file && fclose(file))
        rl_log(RL_LOG_WARN, "present", "present trace: could not finish writing");
}

static void trace_drain(rl_present *p)
{
    pthread_mutex_lock(&g_trace_queue_lock);
    while (p->watching)
        pthread_cond_wait(&g_trace_cond, &g_trace_queue_lock);
    pthread_mutex_unlock(&g_trace_queue_lock);
}

static int interval_cmp(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

/** @brief KHR completion timestamps are observations, not hardware scanout timestamps. Only infer VRR
 * from consistent non-integral intervals tracking ready times, never from the list of WSI modes. */
static void display_feedback(trace_job j, int64_t at)
{
    rl_present *p = j.owner;
    if (j.epoch != p->measured_epoch) {
        p->measured_epoch = j.epoch;
        p->fifo = (rl_fg_fifo){ 0 };
    }
    bool slow = rl_fg_fifo_update(&p->fifo, j.flips, at, j.period);
    atomic_store(&p->fifo_slow_epoch, slow ? j.epoch : 0);
    if (j.refresh != p->measured_refresh || j.flips != p->measured_fifo) {
        p->measured_refresh = j.refresh;
        p->measured_fifo = j.flips;
        p->samples = p->tracking = 0;
        p->measured_shown = 0;
    }
    if (p->measured_shown) {
        int64_t dt = at - p->measured_shown;
        if (!j.host_grid && rl_fg_tracks_ready((int64_t)j.queued_ns - p->measured_queued, dt, j.refresh))
            p->tracking++;
        p->intervals[p->samples++] = dt;
        if (p->samples == 32 && p->tracking >= 24)
            atomic_store(&p->tracks_ready, true);
        if (p->samples == 240) {
            qsort(p->intervals, p->samples, sizeof p->intervals[0], interval_cmp);
            rl_log(RL_LOG_INFO, "present", "display interval (KHR wait, %s) p50 %.2f p90 %.2f p99 %.2f ms, min %.2f max %.2f",
                   j.flips ? "fifo flips" : "non-fifo completions",
                   p->intervals[120] / 1e6, p->intervals[216] / 1e6, p->intervals[237] / 1e6,
                   p->intervals[0] / 1e6, p->intervals[239] / 1e6);
            p->samples = p->tracking = 0;
        }
    }
    p->measured_shown = at;
    p->measured_queued = (int64_t)j.queued_ns;
    if (j.flips)
        atomic_store(&p->flip_ns, at);
}

/** @brief Called with the time each present was shown (rl_present_set_shown_hook). */
static void (*g_shown_fn)(int64_t shown_ns);
static bool g_watch_started;

/**
 * @brief Waits for each watched present to be shown, writes "ready queued shown" in nanoseconds to the trace file
 * when one is open and hands the time to the shown hook when one is set.
 */
static void *trace_main(void *arg)
{
    rl_thread_name("relift-trace");
    (void)arg;
    uint32_t lines = 0;
    pthread_mutex_lock(&g_trace_queue_lock);
    for (;;) {
        while (!g_trace_count)
            pthread_cond_wait(&g_trace_cond, &g_trace_queue_lock);
        trace_job j = g_trace_q[g_trace_head];
        g_trace_head = (g_trace_head + 1) % TRACE_QUEUE;
        g_trace_count--;
        pthread_mutex_unlock(&g_trace_queue_lock);
        const rlvk_dev *d = j.owner->d;
        rlvk_result r = rl_vkdev_result(d->checked_WaitForPresentKHR(d->device, j.swapchain, j.id, TRACE_WAIT_NS));
        uint64_t shown = rl_clock_ns();
        pthread_mutex_lock(&g_trace_lock);
        if (r == RLVK_SUCCESS && g_trace_file) {
            fprintf(g_trace_file, "%llu %llu %llu\n", (unsigned long long)j.ready_ns, (unsigned long long)j.queued_ns,
                    (unsigned long long)shown);
            if (++lines % 64 == 0)
                fflush(g_trace_file);
        }
        pthread_mutex_unlock(&g_trace_lock);
        void (*fn)(int64_t) = __atomic_load_n(&g_shown_fn, __ATOMIC_ACQUIRE);
        if (r == RLVK_SUCCESS && j.frame) {
            display_feedback(j, (int64_t)shown);
            if (fn && !j.host_grid)
                fn((int64_t)shown);
        }
        pthread_mutex_lock(&g_trace_queue_lock);
        if (!--j.owner->watching)
            pthread_cond_broadcast(&g_trace_cond);
    }
    return NULL;
}

void rl_present_set_shown_hook(void (*fn)(int64_t shown_ns)) { __atomic_store_n(&g_shown_fn, fn, __ATOMIC_RELEASE); }

/**
 * @brief Whether presents are watched until shown: the device can wait for presents, and the video.present_trace
 * setting names a file or a shown hook is set. Starts the watcher thread the first time.
 */
static bool trace_on(const rlvk_dev *d, bool measure)
{
    if (!d->present_wait)
        return false;
    pthread_mutex_lock(&g_trace_queue_lock);
    if (!g_trace_started) {
        g_trace_started = true;
        const char *path = rl_setting_str("video.present_trace");
        if (path && path[0]) {
            pthread_mutex_lock(&g_trace_lock);
            g_trace_file = fopen(path, "w");
            if (g_trace_file && !rl_at_runtime_finish(present_trace_finish)) {
                fclose(g_trace_file);
                g_trace_file = NULL;
            }
            __atomic_store_n(&g_trace_active, g_trace_file != NULL, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&g_trace_lock);
        }
    }
    bool want = measure || __atomic_load_n(&g_trace_active, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&g_shown_fn, __ATOMIC_ACQUIRE);
    if (want && !g_watch_started) {
        pthread_t t;
        g_watch_started = pthread_create(&t, NULL, trace_main, NULL) == 0;
        if (g_watch_started)
            pthread_detach(t);
    }
    bool on = want && g_watch_started;
    pthread_mutex_unlock(&g_trace_queue_lock);
    return on;
}

static void trace_queue(rl_present *p, uint64_t id, uint64_t ready_ns, uint64_t queued_ns, bool frame)
{
    pthread_mutex_lock(&g_trace_queue_lock);
    if (g_trace_count < TRACE_QUEUE) {
        p->watching++;
        g_trace_q[(g_trace_head + g_trace_count) % TRACE_QUEUE] =
            (trace_job){ p->swapchain, id, ready_ns, queued_ns, frame, p, p->grid_refresh,
                         p->sc_adaptive ? p->grid_period : 0, p->grid_epoch,
                         p->grid_period != 0 || (p->fg_show >= 0 && !p->fg_make_failed),
                         p->mode == RLVK_PRESENT_MODE_FIFO_KHR };
        g_trace_count++;
        pthread_cond_signal(&g_trace_cond);
    }
    pthread_mutex_unlock(&g_trace_queue_lock);
}

/**
 * @brief Draws one frame of the picture, the still or the overlay. Nothing to draw (a still taken away before the first
 * frame arrived) is not a failure of the surface: marking it one would stop every later draw, and the frames that follow
 * would never reach the window.
 */
/**
 * @brief Reads present.capture, `<folder>[:<every>][:<from>-<to>]` (from and to: frame numbers), into p (presenter
 * thread). An unusable folder
 * turns it off with a warning.
 */
static void pc_read(rl_present *p)
{
    const char *spec = rl_setting_str("present.capture");
    p->pc_dir[0] = 0;
    p->pc_every = 1;
    p->pc_from = p->pc_to = 0;
    if (!spec || !*spec)
        return;
    size_t spec_len = strlen(spec);
    char *buf = malloc(spec_len + 1);
    if (!buf) {
        rl_log(RL_LOG_WARN, "present", "present.capture: out of memory; no captures");
        return;
    }
    memcpy(buf, spec, spec_len + 1);
    char *range = strrchr(buf, ':');
    char *dash = range ? strchr(range + 1, '-') : NULL;
    if (range && range != buf && !strchr(range + 1, '/') && !strchr(range + 1, '\\') && dash &&
        range[1] >= '0' && range[1] <= '9') {
        uint64_t a, b;
        char error[160];
        *dash = 0;
        if (!rl_number_u64("present.capture from", range + 1, 10, 0, UINT64_MAX, &a, error, sizeof error) ||
            !rl_number_u64("present.capture to", dash + 1, 10, 0, UINT64_MAX, &b, error, sizeof error)) {
            rl_log(RL_LOG_WARN, "present", "%s; no captures", error);
            free(buf);
            return;
        }
        if (b <= a) {
            rl_log(RL_LOG_WARN, "present", "invalid present.capture range (expected from < to, 0..%llu); no captures",
                   (unsigned long long)UINT64_MAX);
            free(buf);
            return;
        }
        p->pc_from = a;
        p->pc_to = b;
        *range = 0;
    }
    char *every = strrchr(buf, ':');
    if (every && every != buf && !strchr(every + 1, '/') && !strchr(every + 1, '\\') &&
        (!every[1] || (every[1] >= '0' && every[1] <= '9') || every[1] == '-' || every[1] == '+' ||
         every[1] == ' ' || every[1] == '\t' || every[1] == '\n' || every[1] == '\r')) {
        uint64_t e;
        char error[160];
        if (!rl_number_u64("present.capture every", every + 1, 10, 1, UINT64_MAX, &e, error, sizeof error)) {
            rl_log(RL_LOG_WARN, "present", "%s; no captures", error);
            free(buf);
            return;
        }
        p->pc_every = e;
        *every = 0;
    }
    if (strlen(buf) >= sizeof p->pc_dir) {
        rl_log(RL_LOG_WARN, "present", "present.capture: folder exceeds %zu bytes; no captures", sizeof p->pc_dir - 1);
        free(buf);
        return;
    }
    for (char *s = buf + 1; *s; s++)
        if (*s == '/' || *s == '\\') {
            char sep = *s;
            *s = 0;
            MKDIR(buf);
            *s = sep;
        }
    if (MKDIR(buf) != 0 && errno != EEXIST) {
        rl_log(RL_LOG_WARN, "present", "present.capture: cannot make the folder %s (%s); no captures", buf,
               strerror(errno));
        free(buf);
        return;
    }
    memcpy(p->pc_dir, buf, strlen(buf) + 1);
    free(buf);
    rl_log(RL_LOG_INFO, "present", "present.capture: every %llu window pictures into %s",
           (unsigned long long)p->pc_every, p->pc_dir);
}

bool rl_present_capture_due(uint64_t draw, uint64_t frame, uint64_t every, uint64_t from, uint64_t to)
{
    if (to && (frame < from || frame >= to))
        return false;
    return (draw - 1) % (every ? every : 1) == 0;
}

/**
 * @brief Writes the swapchain image of draw number n, read back after relift's scaling and overlay pass, as
 * present-<frame>-d<draw>.png (frame: the number of the frame handed over that it shows), and logs what was drawn.
 */
static void pc_write(rl_present *p, uint64_t n)
{
    size_t bytes = (size_t)p->sc_w * p->sc_h * 4;
    uint8_t *pixels = malloc(bytes);
    if (!pixels || rl_vkdev_read_begin(p->d, &p->readback) != RLVK_SUCCESS) {
        free(pixels);
        return;
    }
    memcpy(pixels, p->readback.map, bytes);
    rl_vkdev_read_end();
    char path[sizeof p->pc_dir + 64];
    if (p->hdr_peak) {
        snprintf(path, sizeof path, "%s/present-%06llu-d%06llu.hdr10", p->pc_dir,
                 (unsigned long long)p->work_number, (unsigned long long)n);
        rl_file_save save;
        FILE *file = rl_file_save_begin(&save, path, NULL);
        bool ok = file && fwrite(pixels, 1, bytes, file) == bytes;
        if (rl_file_save_end_visible(&save, ok) != RL_FILE_SAVE_COMMITTED)
            rl_log(RL_LOG_ERROR, "present", "present.capture: cannot write %s", path);
        hdr_preview(p, pixels, bytes / 4);
    }
    snprintf(path, sizeof path, "%s/present-%06llu-d%06llu.png", p->pc_dir, (unsigned long long)p->work_number,
             (unsigned long long)n);
    bool bgra = p->sc_format == RLVK_FORMAT_B8G8R8A8_UNORM || p->sc_format == RLVK_FORMAT_B8G8R8A8_SRGB;
    bool written = rl_png_write_rgb_visible(path, p->sc_w, p->sc_h, pixels, (size_t)p->sc_w * 4, bgra);
    free(pixels);
    if (!written) {
        rl_log(RL_LOG_ERROR, "present", "present.capture: cannot write %s", path);
        return;
    }
    rl_log(RL_LOG_INFO, "present",
           "present.capture %s: draw %llu, frame %llu (%s), swapchain %ux%u format %d; source %s %d, %ux%u format %d, "
           "picture %ux%u%s, shown at %u,%u %ux%u (%s), overlay %s",
           path, (unsigned long long)n, (unsigned long long)p->work_number, p->drew.fresh ? "new" : "drawn again",
           p->sc_w, p->sc_h, p->sc_format, p->drew.source, p->drew.slot, p->drew.fw,
           p->drew.fh, p->drew.src_format, p->drew.cw, p->drew.ch, p->drew.post ? " after the picture passes" : "",
           p->drew.at.x, p->drew.at.y, p->drew.at.w, p->drew.at.h,
           p->drew.sampling == RL_POST_SAMPLE_SHARP    ? "sharp bilinear"
           : p->drew.sampling == RL_POST_SAMPLE_LINEAR ? "bilinear"
                                                       : "nearest",
           p->drew.over ? "on" : "off");
}

static rl_mutex pc_lock = RL_MUTEX_INIT;
static rl_cond pc_changed = RL_COND_INIT;
static _Atomic unsigned pc_writers;
static bool pc_draining;

void rl_present_finish_capture(void)
{
    if (!atomic_load(&pc_writers))
        return;
    const uint64_t limit = 1000000000;
    const uint64_t start = rl_clock_ns();
    rl_mutex_lock(&pc_lock);
    pc_draining = true;
    while (pc_writers) {
        uint64_t elapsed = rl_clock_ns() - start;
        if (elapsed >= limit || !rl_cond_wait(&pc_changed, &pc_lock, (int64_t)(limit - elapsed)))
            break;
    }
    pc_draining = false;
    rl_mutex_unlock(&pc_lock);
}

static void pc_capture(rl_present *p, uint64_t n)
{
    rl_mutex_lock(&pc_lock);
    if (pc_draining) {
        rl_mutex_unlock(&pc_lock);
        return;
    }
    ++pc_writers;
    rl_mutex_unlock(&pc_lock);
    pc_write(p, n);
    rl_mutex_lock(&pc_lock);
    --pc_writers;
    if (!pc_writers && pc_draining)
        rl_cond_broadcast(&pc_changed);
    rl_mutex_unlock(&pc_lock);
}

/** @brief Counts video.present_mode changes, so presenters make their swapchain again with the new mode. */
static uint32_t g_mode_changes;

static void setting_changed(void *user, const char *key)
{
    (void)user;
    if (!strcmp(key, "video.present_mode"))
        __atomic_add_fetch(&g_mode_changes, 1, __ATOMIC_RELEASE);
}

static void watch_once(void) { rl_settings_watch(setting_changed, NULL); }

uint64_t rl_present_limit_wait_ns(uint64_t last_ns, uint64_t now_ns, uint32_t limit)
{
    if (!limit || !last_ns)
        return 0;
    uint64_t period = 1000000000ull / limit;
    /* A little slack so a game paced by its own 60 Hz clock never waits on a 60 fps limit. */
    period -= period / 50;
    return now_ns - last_ns < period ? period - (now_ns - last_ns) : 0;
}

uint64_t rl_present_pace_wait_ns(uint64_t last_ns, uint64_t now_ns, uint64_t *avg_ns)
{
    if (!last_ns || now_ns <= last_ns)
        return 0;
    uint64_t dt = now_ns - last_ns;
    if (dt < 2000000ull || dt > 100000000ull)
        return 0;
    *avg_ns = *avg_ns ? *avg_ns - *avg_ns / 8 + dt / 8 : dt;
    uint64_t period = *avg_ns - *avg_ns / 50;
    return dt < period ? period - dt : 0;
}

/**
 * @brief Waits out the frame limit (video.frame_limit) on the game's thread before it hands a frame over, and with
 * frame pacing on (video.frame_pacing) holds a frame that came early to the frames' average interval.
 */
static void frame_limit(rl_present *p)
{
    static const uint32_t limits[] = { 0, 30, 60, 120 };
    static rl_setting_cache limit_cell, pacing_cell;
    uint32_t c = (uint32_t)rl_setting_cached("video.frame_limit", RL_SETTING_ENUM, &limit_cell);
    uint32_t limit = c < 4 ? limits[c] : 0;
    uint64_t now = rl_clock_ns();
    uint64_t wait = rl_present_limit_wait_ns(p->limit_last_ns, now, limit);
    if (rl_setting_cached("video.frame_pacing", RL_SETTING_BOOL, &pacing_cell)) {
        uint64_t even = rl_present_pace_wait_ns(p->limit_last_ns, now, &p->pace_avg_ns);
        wait = even > wait ? even : wait;
    }
    if (wait) {
        rl_sleep_ns(wait);
        now += wait;
    }
    p->limit_last_ns = now;
}

static bool sleep_frame(rl_present *p, uint64_t delay)
{
#ifdef __ANDROID__
    uint64_t last = rl_clock_ns();
    while (delay > WAIT_SLICE_NS) {
        if (!surface_live(p))
            return false;
        rl_sleep_ns(WAIT_SLICE_NS);
        uint64_t now = rl_clock_ns(), elapsed = now - last;
        delay = elapsed < delay ? delay - elapsed : 0;
        last = now;
    }
    if (!surface_live(p))
        return false;
#else
    (void)p;
#endif
    if (delay)
        rl_sleep_ns(delay);
#ifdef __ANDROID__
    return surface_live(p);
#else
    return true;
#endif
}

/** @brief Like the FidelityFX Vulkan swapchain, time a pair from the completion of interpolation,
 * then space each present from the actual preceding present. Composition shares the interpolation
 * submission here. Never hold the shared Vulkan queue lock during a fence wait or a sleep. */
static int64_t pace_pair(rl_present *p)
{
    if (p->fg_show >= 0) {
        if (!wait_draw(p))
            return 0;
        p->fg_spacing = rl_fg_interval(&p->fg_pacer, (int64_t)rl_clock_ns());
        if (p->fg_spacing && !p->fg_announced) {
            rl_log(RL_LOG_INFO, "present", "FSR 3 Frame Generation: 2x, pacing from interpolation completions");
            p->fg_announced = true;
        }
    }
    int64_t now = (int64_t)rl_clock_ns();
    int64_t due = p->last_queued_ns + p->fg_spacing;
    if (due <= now)
        return now;
    return sleep_frame(p, (uint64_t)(due - now)) ? due : 0;
}

#ifdef __ANDROID__
void rl_present_source_rate(rl_present *p, uint32_t hz) { atomic_store(&p->source_hz, hz); }

static _Thread_local int64_t source_vsync;
static _Thread_local bool vsync_pending;

static _Thread_local struct {
    bool initialized, pending;
    void (*post)(AChoreographer *, AChoreographer_vsyncCallback, void *);
    size_t (*preferred)(const AChoreographerFrameCallbackData *);
    int64_t (*display)(const AChoreographerFrameCallbackData *, size_t);
    int64_t (*deadline)(const AChoreographerFrameCallbackData *, size_t);
    size_t (*length)(const AChoreographerFrameCallbackData *);
    int64_t (*vsync)(const AChoreographerFrameCallbackData *, size_t);
    void (*target)(ASurfaceTransaction *, int64_t);

    rl_fg_target slots[64];
    size_t count;
    int64_t expected, latch, tick;
} timeline;

static void note_timeline(const AChoreographerFrameCallbackData *data, void *arg)
{
    (void)arg;
    size_t i = timeline.preferred(data);
    timeline.expected = timeline.display(data, i);
    timeline.latch = timeline.deadline(data, i);
    timeline.pending = false;
    timeline.count = 0;
    if (!timeline.target || !timeline.length || !timeline.vsync)
        return;
    size_t n = timeline.length(data);
    if (n < 2 || n > sizeof timeline.slots / sizeof timeline.slots[0])
        return;
    for (size_t j = 0; j < n; j++)
        timeline.slots[j] = (rl_fg_target){ timeline.vsync(data, j), timeline.display(data, j), timeline.deadline(data, j) };
    timeline.count = n;
    timeline.tick = timeline.slots[1].expected - timeline.slots[0].expected;
}

static void sample_timeline(void)
{
    if (!timeline.initialized) {
        timeline.initialized = true;
        timeline.target = dlsym(RTLD_DEFAULT, "ASurfaceTransaction_setFrameTimeline");
        timeline.length = dlsym(RTLD_DEFAULT, "AChoreographerFrameCallbackData_getFrameTimelinesLength");
        timeline.vsync = dlsym(RTLD_DEFAULT, "AChoreographerFrameCallbackData_getFrameTimelineVsyncId");
        timeline.post = dlsym(RTLD_DEFAULT, "AChoreographer_postVsyncCallback");
        timeline.preferred = dlsym(RTLD_DEFAULT, "AChoreographerFrameCallbackData_getPreferredFrameTimelineIndex");
        timeline.display = dlsym(RTLD_DEFAULT, "AChoreographerFrameCallbackData_getFrameTimelineExpectedPresentationTimeNanos");
        timeline.deadline = dlsym(RTLD_DEFAULT, "AChoreographerFrameCallbackData_getFrameTimelineDeadlineNanos");
    }
    if (!timeline.post || !timeline.preferred || !timeline.display || !timeline.deadline)
        return;
    if (!ALooper_forThread() && !ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS))
        return;
    AChoreographer *c = AChoreographer_getInstance();
    if (!c)
        return;
    ALooper_pollOnce(0, NULL, NULL, NULL);
    if (!timeline.pending) {
        timeline.pending = true;
        timeline.post(c, note_timeline, NULL);
    }
}

static _Atomic unsigned g_companions;

void rl_present_companion(bool visible)
{
    if (visible)
        atomic_fetch_add(&g_companions, 1);
    else {
        unsigned n = atomic_load(&g_companions);
        while (n && !atomic_compare_exchange_weak(&g_companions, &n, n - 1))
            ;
    }
}

#include "present_android.h"

static void note_vsync(int64_t when, void *data)
{
    (void)data;
    source_vsync = when;
    vsync_pending = false;
}

static int64_t source_slot(rl_present *p, uint32_t hz)
{
    int64_t tick = p->source_tick ? p->source_tick : p->grid_refresh;
    if (!tick)
        return 0;
    if (!p->source_tick) {
        if (!ALooper_forThread() && !ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS))
            return 0;
        AChoreographer *c = AChoreographer_getInstance();
        if (!c)
            return 0;
        ALooper_pollOnce(0, NULL, NULL, NULL);
        if (!vsync_pending) {
            vsync_pending = true;
            AChoreographer_postFrameCallback64(c, note_vsync, NULL);
        }
        if (!source_vsync)
            return 0;
    }
    if (p->source_tick && hz && rl_fg_near_divisor(1000000000 / hz, tick, 1) && 1000000000 / hz > 3 * tick) {
        sample_timeline();
        if (p->past_timing) {
            struct { uint32_t id; uint64_t desired, actual, earliest, margin; } history[16];
            uint32_t n = 16;
            if (p->past_timing(p->d->device, p->swapchain, &n, history) >= 0) {
                for (uint32_t i = 0; i < n; i++) {
                    int64_t actual = (int64_t)history[i].actual;
                    if (actual <= p->source_actual || actual > (int64_t)rl_clock_ns())
                        continue;
                    p->observed_tick = rl_fg_observed_tick(p->source_tick, p->source_actual, actual);
                    p->source_actual = actual;
                    void (*shown)(int64_t) = __atomic_load_n(&g_shown_fn, __ATOMIC_ACQUIRE);
                    if (shown)
                        shown(actual);
                }
            }
        }
    }
    int64_t now = (int64_t)rl_clock_ns();
    if (p->source_tick) {
        int64_t display = timeline.expected, composition = display - timeline.latch;
        if (p->observed_tick && now - p->source_actual < 5 * RL_FG_HITCH_NS) {
            tick = p->observed_tick;
            display = p->source_actual + (now - p->source_actual) / tick * tick;
        }
        int64_t slot = rl_fg_timeline_slot(p->source_last, now, tick, hz, display, display - composition);
        if (slot) {
            if (p->timing_id % 300 == 0)
                rl_log(RL_LOG_INFO, "present", "timeline lead %lld ns, composition %lld ns, observed tick %lld ns",
                       (long long)(slot - now), (long long)composition, (long long)p->observed_tick);
            p->source_last = slot;

            return slot - tick / 2;
        }
    }
    int64_t due = p->source_tick ? rl_fg_display_time(p->source_last, now, tick, hz)
                                 : rl_fg_source_slot(p->source_last, now, tick, hz);
    if (due && !p->source_tick && source_vsync <= now && now - source_vsync < RL_FG_HITCH_NS) {

        int64_t delta = due - source_vsync;
        due = source_vsync + ((delta + tick / 2) / tick) * tick;
    }
    p->source_last = due;
    return due;
}
#endif

static bool draw(rl_present *p, bool capture, bool frame, int64_t *pair_due)
{
    const rlvk_dev *d = p->d;
    uint64_t t0 = rl_clock_ns();
    if (t0 < p->wsi_retry_at)
        return false;
#ifdef __ANDROID__
    if (!surface_live(p))
        return false;
    if (p->surface && __atomic_load_n(&p->win->generation, __ATOMIC_ACQUIRE) != p->gen_seen)
        drop_surface(p);
#endif
    uint64_t gen = __atomic_load_n(&p->win->generation, __ATOMIC_ACQUIRE);
    if (gen != p->gen_seen)
        p->stale = true;
    p->gen_seen = gen;
    p->wsi_retry_at = 0;
    if (!p->surface && !make_surface(p)) {
        p->create_failed = !p->wsi_retry_at;
        return false;
    }
    uint32_t modes = __atomic_load_n(&g_mode_changes, __ATOMIC_ACQUIRE);
    if (modes != p->mode_seen && p->swapchain) {
        p->stale = true;
        p->grid_epoch++;
        rl_log(RL_LOG_INFO, "present", "vertical sync changed: making the swapchain again");
    }
    p->mode_seen = modes;
    bool slow = p->grid_period && p->sc_adaptive && atomic_load(&p->fifo_slow_epoch) == p->grid_epoch;
    if (slow != p->fifo_slow) {
        p->fifo_slow = slow;
        if (p->grid_period && p->sc_adaptive)
            p->stale = true;
    }
    if ((p->stale || !p->swapchain) && !make_swapchain(p)) {
#ifdef __ANDROID__
        p->create_failed = !p->wsi_retry_at && p->surface != 0 && !p->drop_pending;
#else
        p->create_failed = !p->wsi_retry_at && p->surface != 0;
#endif
        return false;
    }
    if (p->still_shown ? !p->still_w || !p->still_h : !p->work_w || !p->work_h)
        return false;
    if (capture && !p->sc_readable) {
        pthread_mutex_lock(&p->lock);
        p->capture_want = false;
        pthread_cond_broadcast(&p->cond);
        pthread_mutex_unlock(&p->lock);
        capture = false;
    }
    if (!retire_draw(p))
        return false;
    slot *src = !p->still_shown && p->cur_slot >= 0 ? &p->slots[p->cur_slot] : NULL;
    uint32_t index = 0;
#ifdef __ANDROID__
    bool direct = false;
    if (src && src->wait_sem && src->wait_cpu) {
        for (;;) {
            if (!surface_live(p))
                return false;
            rlvk_result copy = wait_source(d, src, WAIT_SLICE_NS);
            if (copy == RLVK_SUCCESS) {
                src->wait_sem = 0;
                break;
            }
            if (copy != RLVK_TIMEOUT)
                return fail("waiting for the frame's copy", copy);
        }
    }
    layer_image *buffer = NULL;
    if (p->layer && !layer_advance(p))
        return false;
    if (p->source_hint && d->hardware_buffers && !p->layer_failed && p->win->b && p->win->b->create_layer &&
        p->sc_format == RLVK_FORMAT_R8G8B8A8_UNORM && p->sc_transform == RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        sample_timeline();
        if (timeline.count && timeline.tick > 0 && llabs(timeline.expected - (int64_t)rl_clock_ns()) < RL_FG_HITCH_NS) {
            void (*panel)(int64_t, int64_t) = __atomic_load_n(&panel_hook, __ATOMIC_ACQUIRE);
            if (panel)
                panel(timeline.expected, timeline.tick);
            int64_t period = 1000000000 / p->source_hint;
            if (period > 3 * timeline.tick && rl_fg_near_divisor(period, timeline.tick, 1)) {
                if (p->layer || layer_open(p)) {
                    if (!p->output_turn || ov_ready(p, p->sc_w, p->sc_h, source_format(p),
                                                     p->ov_on && p->ov_px && p->ov_w && p->ov_h, 0))
                        buffer = layer_acquire(p);
                    if (!buffer && p->output_turn && !p->layer->pool_busy) {

                        p->turn_failed = true;
                        layer_drop(p);
                        if (layer_open(p))
                            buffer = layer_acquire(p);
                    }
                }
                if (!buffer && p->layer && p->layer->pool_busy)
                    return false;
                if (!buffer)
                    p->layer_failed = true;
            }
        }
    }
    if (!buffer && p->layer)
        layer_drop(p);
    direct = buffer != NULL;
    p->layer_image = buffer ? (rlvk_handle)buffer->image : 0;
    rlvk_result r = RLVK_SUCCESS;
    if (!direct) {
        if (d->present_fences && !prepare_present(p))
            return false;
        r = rl_vkdev_result(d->vkResetFences(d->device, 1, &p->acquired));
        if (r != RLVK_SUCCESS)
            return fail("resetting the acquire fence", r);
        do {
            if (!surface_live(p))
                return false;
            r = rl_vkdev_result(d->vkAcquireNextImageKHR(d->device, p->swapchain, WAIT_SLICE_NS, 0, p->acquired, &index));
        } while (r == RLVK_TIMEOUT || r == RLVK_NOT_READY);
    }
#else
    rlvk_result r = rl_vkdev_result(d->vkAcquireNextImageKHR(d->device, p->swapchain, UINT64_MAX, p->acquired, 0, &index));
#endif
    if (r == RLVK_ERROR_OUT_OF_DATE_KHR || r == RLVK_ERROR_SURFACE_LOST_KHR)
        return wsi_error(p, "vkAcquireNextImageKHR", r);
    if (r != RLVK_SUCCESS && r != RLVK_SUBOPTIMAL_KHR)
        return fail("vkAcquireNextImageKHR", r);
#ifdef __ANDROID__
    if (!direct) {
        p->acquiring = true;
        p->acquire_index = index;
        rlvk_result ready = wait_fence(p, p->acquired, true);
        if (ready != RLVK_SUCCESS || !surface_live(p)) {
            request_surface_drop(p);
            return false;
        }
        p->acquiring = false;
        p->legacy_pending &= ~(1u << index);
    }
#endif
    if (r == RLVK_SUBOPTIMAL_KHR && caps_moved(p))
        p->stale = true;
    d->vkResetCommandBuffer(p->cmd, 0);
    uint64_t n = ++p->draws;
    bool keep = p->pc_dir[0] && p->sc_readable && rl_present_capture_due(n, p->work_number, p->pc_every, p->pc_from, p->pc_to);
    bool watch = frame && p->fg_show < 0 && p->sc_readable && rl_flashwatch_on(&p->flash);
    if (!record(p, index, capture || keep || watch)) {
        request_surface_drop(p);
        p->create_failed = true;
        return false;
    }
    uint32_t wait_stage[2] = { RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_PIPELINE_STAGE_TRANSFER_BIT };
    /* A slot whose copy was handed over unfinished: this submit waits on the GPU for it, not the guest's thread. */
    rlvk_handle waits[2] = { p->acquired, src ? src->wait_sem : 0 };
    uint64_t values[2] = { 0, src ? src->wait_value : 0 };
    struct {
        int32_t sType;
        const void *pNext;
        uint32_t waitSemaphoreValueCount;
        const uint64_t *pWaitSemaphoreValues;
        uint32_t signalSemaphoreValueCount;
        const uint64_t *pSignalSemaphoreValues;
    } tsi = { 1000207003, NULL, 2, values, 0, NULL };
    bool after = src && src->wait_sem;
#ifndef __ANDROID__
    if (after && src->wait_cpu) {
        /* The host signals the value once the copy's batch ended; nothing on the queue waits for that signal. */
        rlvk_result wr = wait_source(d, src, UINT64_MAX);
        if (wr != RLVK_SUCCESS)
            rl_log(RL_LOG_ERROR, "present", "waiting for the frame's copy failed (%d)", (int)wr);
        after = false;
    }
#endif
    rlvk_submit_info sub = {
        .sType = RLVK_ST_SUBMIT_INFO,
        .pNext = after ? &tsi : NULL,
        .waitSemaphoreCount = after ? 2u : 1u,
        .pWaitSemaphores = waits,
        .pWaitDstStageMask = wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &p->cmd,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &p->done[index],
    };
#ifdef __ANDROID__
    sub.pWaitSemaphores = waits + 1;
    sub.pWaitDstStageMask = wait_stage + 1;
    sub.waitSemaphoreCount = after ? 1 : 0;
    tsi.waitSemaphoreValueCount = 1;
    tsi.pWaitSemaphoreValues = values + 1;
    if (!surface_live(p)) {
        request_surface_drop(p);
        return false;
    }
#endif
    struct {
        int32_t sType;
        const void *pNext;
        uint32_t swapchainCount;
        const uint64_t *pPresentIds;
    } pid = { 1000294000, NULL, 1, &(uint64_t){ 0 } };
    bool watch_present = trace_on(d, p->grid_refresh > 0);
    uint64_t id = watch_present || rl_lowlat_wants_present_id() || rl_lowlat_active() == RL_LOWLAT_ANTILAG ? ++p->present_ids : 0;
    pid.pPresentIds = &id;
    rlvk_present_info pi = {
        .sType = RLVK_ST_PRESENT_INFO_KHR,
        .pNext = id ? &pid : NULL,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &p->done[index],
        .swapchainCount = 1,
        .pSwapchains = &p->swapchain,
        .pImageIndices = &index,
    };
#ifdef __ANDROID__
    struct {
        int32_t sType;
        const void *pNext;
        uint32_t swapchainCount;
        const rlvk_handle *pFences;
    } receipt = { 1000275001, pi.pNext, 1, &p->present_fences[p->present_next] };
    if (d->present_fences)
        pi.pNext = &receipt;
    if (direct) {
        sub.signalSemaphoreCount = 0;
        watch_present = false;
    }
    uint32_t hz = p->source_hint;

    uint32_t vote = hz && p->win && !p->win->extra && atomic_load(&g_companions) ? 120 : hz;
    if (vote != p->hinted_hz) {
        if (p->win && p->win->b && p->win->b->source_rate)
            p->win->b->source_rate(p->win, vote);
        p->hinted_hz = vote;
        p->source_last = 0;
    }
    int64_t due = 0;
    if (direct && frame) {
        p->source_last = rl_fg_timeline_slot(p->source_last, (int64_t)rl_clock_ns(), timeline.tick, hz,
                                             timeline.expected, timeline.latch);
        due = p->source_last - timeline.tick / 2;
    } else if (frame && hz)
        due = source_slot(p, hz);
    struct { uint32_t id; uint64_t time; } timing = { ++p->timing_id, (uint64_t)due };
    struct { int32_t type; const void *next; uint32_t count; const void *times; } times = {
        1000092000, pi.pNext, 1, &timing
    };
    if (due && p->source_tick)
        pi.pNext = &times;
    else if (due && !direct) {
        int64_t now = (int64_t)rl_clock_ns();
        if (due > now)
            rl_sleep_ns((uint64_t)(due - now));
    }
#endif
    r = rl_vkdev_result(d->vkResetFences(d->device, 1, &p->fence));
    if (r != RLVK_SUCCESS) {
        request_surface_drop(p);
        return false;
    }
    uint64_t queued_ns = rl_clock_ns();
    rl_vkdev_queue_lock();
    r = rl_vkdev_result(d->checked_QueueSubmit(d->queue, 1, &sub, p->fence));
#ifdef __ANDROID__
    if (r == RLVK_SUCCESS && after)
        src->wait_sem = 0;
#endif
    if (pair_due && r == RLVK_SUCCESS && !p->fg_make_failed) {
        rl_vkdev_queue_unlock();
        *pair_due = pace_pair(p);
#ifdef __ANDROID__
        if (!*pair_due || !surface_live(p)) {
            request_surface_drop(p);
            return false;
        }
#endif
        rl_vkdev_queue_lock();
        queued_ns = rl_clock_ns();
    }
    rl_lowlat_present_begin(d, p->swapchain, id);
    rlvk_result pr = r;
#ifdef __ANDROID__
    if (!direct)
#endif
        pr = r == RLVK_SUCCESS ? rl_vkdev_result(d->vkQueuePresentKHR(d->queue, &pi)) : r;
    rl_vkdev_queue_unlock();
    rl_lowlat_present_end(d, p->swapchain, id);
#ifdef __ANDROID__
    if (buffer && r == RLVK_SUCCESS && layer_submit(p, buffer, due) == LAYER_FAILED) {
        if (p->pending_image) {
            drop_surface(p);
            return false;
        }
        layer_drop(p);
        p->layer_failed = true;
        p->retry_wsi = true;
        return false;
    }
#endif
    if (r != RLVK_SUCCESS) {
        rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO, .flags = RLVK_FENCE_CREATE_SIGNALED_BIT };
        d->vkDestroyFence(d->device, p->fence, NULL);
        p->fence = 0;
        if (d->vkCreateFence(d->device, &fi, NULL, &p->fence) != RLVK_SUCCESS)
            p->create_failed = true;
#ifdef __ANDROID__
        request_surface_drop(p);
#endif
        return fail("vkQueueSubmit", r);
    }
#ifdef __ANDROID__
    if (!direct) {
        if (pr == RLVK_ERROR_OUT_OF_HOST_MEMORY || pr == RLVK_ERROR_OUT_OF_DEVICE_MEMORY)
            p->stale = true;
        else if (!d->present_fences)
            p->legacy_pending |= 1u << index;
        else {
            p->present_pending |= 1u << p->present_next;
            p->present_next = (p->present_next + 1) % MAX_IMAGES;
        }
    }
#endif
    if (pr == RLVK_ERROR_OUT_OF_DATE_KHR) {
        wsi_error(p, "vkQueuePresentKHR", pr);
    } else if (pr == RLVK_SUBOPTIMAL_KHR && caps_moved(p)) {
        p->stale = true;
    } else if (pr == RLVK_SUBOPTIMAL_KHR) {
        /* Shown. On Android it means a swapchain transform other than the display's: GPU frames keep identity, as a
         * blit cannot turn, and the compositor turns them. On the AYN Thor it composes every layer on the GPU even
         * unturned, so turning them here would only add work. */
        if (!p->suboptimal_seen)
            rl_log(RL_LOG_DEBUG, "present", "presents are suboptimal: swapchain transform %#x, display transform %#x",
                   p->sc_transform, p->made_current);
        p->suboptimal_seen = true;
    } else if (pr == RLVK_ERROR_SURFACE_LOST_KHR) {
        wsi_error(p, "vkQueuePresentKHR", pr);
    } else if (pr != RLVK_SUCCESS) {
        fail("vkQueuePresentKHR", pr);
    }
    if (pr == RLVK_SUCCESS || pr == RLVK_SUBOPTIMAL_KHR)
        wsi_recovered(p);
    p->last_queued_ns = (int64_t)queued_ns;
    if (watch_present && pr == RLVK_SUCCESS)
        trace_queue(p, id, p->work_ready_ns, queued_ns, frame);
    count_present(p, rl_clock_ns() - t0);
    if ((capture || keep || watch) && !wait_draw(p)) {
        if (capture) {
            pthread_mutex_lock(&p->lock);
            p->capture_want = false;
            pthread_cond_broadcast(&p->cond);
            pthread_mutex_unlock(&p->lock);
        }
        return false;
    }
    if (keep)
        pc_capture(p, n);
    if (watch) {
        size_t stride = (size_t)p->sc_w * 4;
        uint8_t *pixels = stride && p->sc_h <= SIZE_MAX / stride ? malloc(stride * p->sc_h) : NULL;
        if (pixels && rl_vkdev_read_begin(p->d, &p->readback) == RLVK_SUCCESS) {
            memcpy(pixels, p->readback.map, stride * p->sc_h);
            rl_vkdev_read_end();
            hdr_preview(p, pixels, (size_t)p->sc_w * p->sc_h);
            bool bgra = p->sc_format == RLVK_FORMAT_B8G8R8A8_UNORM || p->sc_format == RLVK_FORMAT_B8G8R8A8_SRGB;
            rl_flashwatch_push(&p->flash, p->work_number, pixels, p->sc_w, p->sc_h, stride, bgra);
        }
        free(pixels);
    }
    if (capture)
        keep_capture(p);
    return pr == RLVK_SUCCESS || pr == RLVK_SUBOPTIMAL_KHR;
}

/** @brief The clock game frames are timed by: rl_clock_ns, or a test's (rl_present_test_clock). */
static uint64_t (*g_frame_clock)(void) = rl_clock_ns;

void rl_present_test_clock(uint64_t (*clock)(void)) { g_frame_clock = clock ? clock : rl_clock_ns; }

/** @brief Sleeps the presenter's thread until due (the frame clock); a time already past returns at once. */
static bool wait_until(rl_present *p, int64_t due)
{
    int64_t now = (int64_t)g_frame_clock();
    return due <= now || sleep_frame(p, (uint64_t)(due - now));
}

/** @brief The refresh period of the window's screen in ns, 0 when the backend does not know it. */
static int64_t refresh_ns(const rl_present *p)
{
    uint32_t mhz = p->win && p->win->b && p->win->b->refresh_mhz ? p->win->b->refresh_mhz(p->win) : 0;
    return mhz ? (int64_t)(1000000000000ull / mhz) : 0;
}

/** @brief Only the host consumes this clock. Keep the sampling lattice across input boundaries; changing
 * the presenter rate never changes the clock a guest reads. Give KHR feedback an initial observation
 * window before imposing a grid, and debounce noisy estimates of the source rate. */
static int64_t display_period(rl_present *p, int64_t refresh, uint32_t shown, bool pairs)
{
    uint32_t mode = rl_setting_enum("video.present_mode");
    bool had_grid = p->grid_period != 0;
    int64_t old_period = p->grid_period;
    if (refresh != p->grid_refresh) {
        p->grid_refresh = refresh;
        p->grid_epoch++;
        p->probing = p->stable = 0;
        p->grid_period = 0;
        atomic_store(&p->tracks_ready, false);
        atomic_store(&p->flip_ns, 0);
    }
    bool variable = mode == RL_PRESENT_MODE_RELAXED || mode == RL_PRESENT_MODE_IMMEDIATE ||
                    (mode == RL_PRESENT_MODE_AUTO && atomic_load(&p->tracks_ready));
    if (p->variable != variable) {
        p->variable = variable;
        p->stale = true;
        rl_log(RL_LOG_INFO, "present", "host cadence: %s", variable ? "ready-driven (VRR or explicit mode)" : "fixed");
    }
    bool enabled = rl_setting_bool("video.frame_pacing") || rl_setting_source_of("video.frame_pacing") == RL_SOURCE_DEFAULT;
#ifdef __ANDROID__
    p->source_hint = rl_fg_source_hint(atomic_load(&p->source_hz), shown, enabled && !pairs && !variable);
    if (p->source_hint && rl_fg_near_divisor(1000000000 / p->source_hint, refresh, shown))
        enabled = false;
#endif
    if (pairs || !enabled || variable || !refresh ||
        (p->d->present_wait && mode == RL_PRESENT_MODE_AUTO && p->probing++ < 40)) {
        p->grid_period = 0;
        p->stable = 0;
        if (had_grid)
            p->grid_epoch++;
        if (had_grid && mode == RL_PRESENT_MODE_AUTO)
            p->stale = true;
        return 0;
    }
    int64_t frame = p->fg_frame;
    int64_t period = rl_fg_display_period(frame, refresh, shown, variable);
    /* An exact match needs neither resampling nor extra latency. */
    if (frame < refresh || llabs(frame - period * shown) <= frame / 100)
        period = 0;
    if (period != p->candidate) {
        p->candidate = period;
        p->stable = 0;
    }
    /* Stop sampling immediately when interpolation stops: an old grid can otherwise
     * discard ready game pictures during the eight-frame debounce. */
    if (period != p->grid_period && ((!period && shown == 1) || ++p->stable >= 8)) {
        p->grid_period = period;
        p->grid_next = 0;
        p->grid_delay = frame + refresh / 2;
        rl_log(RL_LOG_INFO, "present", "host cadence: %.3f Hz display, %.2f fps input, %lld vblanks per output "
               "(0 = source timing), %s", 1e9 / refresh, 1e9 / frame, (long long)(period / refresh),
               p->d->present_wait ? "KHR wait feedback" : "estimated phase");
    }
    if (old_period != p->grid_period)
        p->grid_epoch++;
    if (had_grid != (p->grid_period != 0) && mode == RL_PRESENT_MODE_AUTO)
        p->stale = true;
    return p->grid_period;
}

/** @brief Aim midway between refreshes, leaving half a refresh for the GPU and compositor. Correct
 * drift from the observed phase, never by adding a sleep to the preceding submit's actual time. */
static void align_grid(rl_present *p, int64_t due)
{
    int64_t flip = atomic_load(&p->flip_ns), refresh = p->grid_refresh;
    bool offscreen = p->win && p->win->b == rl_offscreen_backend();
    if (offscreen)
        flip = rl_offscreen_flip_ns();
    p->grid_delay = rl_fg_align(p->grid_delay, due, flip, refresh,
                               offscreen || p->mode == RLVK_PRESENT_MODE_FIFO_KHR);
}

/**
 * @brief Shows the samples spanning the last two inputs (lock not held). Host-grid samples can all be
 * interpolations; on the source timeline the last picture is always the unmodified current input.
 */
#if defined(__ANDROID__)
/** @brief Present the real picture without waiting for another input. Only then predict one half-step ahead from
 * the last two colors. AFME has no depth or motion-vector parameter. A fresh real frame supersedes a prediction.
 */
static bool extrapolate(rl_present *p, bool capture, int64_t gap, uint32_t shown)
{
    if (!draw(p, capture, true, NULL))
        return false;
    int64_t queued = p->last_queued_ns;
    rl_fg_note_present(false, queued, queued);
    float scale = rl_afme_scale(gap, p->fg_frame, shown);
    if (!scale || p->prev_slot < 0 || p->cur_slot < 0 || p->still_shown || atomic_load(&p->afme_failed))
        return true;
    const rl_afme_image *a = &p->slots[p->prev_slot].shared, *b = &p->slots[p->cur_slot].shared;
    if (!a->buffer || !b->buffer || a->width != b->width || a->height != b->height || a->format != b->format)
        return true;
    if (!p->afme_gl)
        p->afme_gl = rl_afme_gl_open();
    const rlvk_dev *d = p->d;
    if (!p->afme_gl || !rl_afme_image_make(d, &p->prediction, b->width, b->height, b->format))
        goto unavailable;
    uint64_t start = rl_clock_ns();
    if (!rl_afme_handoff(d, p->cmd, p->fence, a, b, &p->prediction, true))
        goto unavailable;
    uint64_t before = rl_clock_ns();
    bool made = rl_afme_gl_predict(p->afme_gl, a->buffer, b->buffer, p->prediction.buffer, scale);
    uint64_t after = rl_clock_ns();
    if (!rl_afme_handoff(d, p->cmd, p->fence, a, b, &p->prediction, false) || !made)
        goto unavailable;
    p->afme_cost += after - before;
    p->afme_total += rl_clock_ns() - start;
    if (++p->afme_count == 60) {
        rl_log(RL_LOG_INFO, "present", "Snapdragon frame extrapolation: %ux%u, 60 predictions, GLES %.3f ms, including waits and ownership %.3f ms",
               b->width, b->height, (double)p->afme_cost / 60000000.0, (double)p->afme_total / 60000000.0);
        p->afme_cost = p->afme_total = p->afme_count = 0;
    }
    int64_t due = queued + p->fg_frame / 2;
    if (!wait_until(p, due))
        return true;
    pthread_mutex_lock(&p->lock);
    bool superseded = p->fresh || p->quit || !p->surface_ok;
    pthread_mutex_unlock(&p->lock);
    if (superseded) {
        rl_fg_note_skip(RL_FG_SOURCE);
        return true;
    }
    p->predicting = true;
    p->fg_show = 0;
    bool ok = draw(p, false, true, NULL);
    p->fg_show = -1;
    p->predicting = false;
    if (ok)
        rl_fg_note_present(true, due, p->last_queued_ns);
    return ok;
unavailable:
    atomic_store(&p->afme_failed, true);
    rl_log(RL_LOG_WARN, "present", "Snapdragon frame extrapolation failed; showing real frames only");
    return true;
}
#endif

static bool show_frame(rl_present *p, bool capture)
{
    int64_t ready = (int64_t)p->work_ready_ns;
    int64_t gap = p->fg_last_ready ? ready - p->fg_last_ready : 0;
    if (gap > 0 && gap < RL_FG_HITCH_NS)
        p->fg_frame = rl_fg_smooth(p->fg_frame, gap);
    p->fg_last_ready = ready;
    uint32_t choice = rl_setting_enum("video.frame_generation");
    uint64_t field = p->cur_slot >= 0 ? p->slots[p->cur_slot].fg_field : 0;
    uint32_t method = rl_setting_enum("video.frame_generation_method");
#ifdef __ANDROID__
    if (choice != RL_FG_OFF && method == RL_FG_METHOD_ADRENO) {
        p->source_hint = 0;
        return extrapolate(p, capture, gap, rl_fg_shown(choice, p->fg_frame, refresh_ns(p)));
    }
#endif
    bool scene = field && field != p->fg_last_field && rl_fg_scene_only(field);
    /* A still frame is a field (zero motion) for a generator that takes one, never a gap in the game's motion. */
    bool new_field = field && field != p->fg_last_field && (!scene || rl_fg_still_is_field(method));
    p->fg_last_field = field;
    if (new_field)
        p->fg_field_ns = ready;
    /* Optical flow for a game that gives no motion: not for the menus, movies and loads of one that does (no field in
     * the last 2 s), whose made frames would only bend its pictures. */
    bool flow = !new_field && (!p->fg_field_ns || ready - p->fg_field_ns > 2000000000ll) && rl_fg_flow_allowed();
    if (flow && !scene)
        field = RL_FG_FLOW;
    int64_t refresh = refresh_ns(p);
    uint32_t shown = rl_fg_shown(choice, p->fg_frame, refresh);
    if (choice == RL_FG_AUTO && refresh && p->fg_frame > refresh)
        shown = shown < 2 ? 2 : shown;
    if (shown > rl_fg_most())
        shown = rl_fg_most();
    rl_fg_break why = RL_FG_CONTINUE;
    if (shown > 1) {
        if (p->prev_slot < 0 || p->cur_slot < 0)
            why = RL_FG_START;
        else if (p->slots[p->prev_slot].fg_hud_refused || p->slots[p->cur_slot].fg_hud_refused)
            why = RL_FG_HUD;
        else if (gap <= 0 || gap >= RL_FG_HITCH_NS)
            why = RL_FG_HITCH;
        else if (!new_field && !flow)
            why = RL_FG_NO_FIELD;
        else if (p->slots[p->prev_slot].im.w != p->slots[p->cur_slot].im.w ||
                 p->slots[p->prev_slot].im.h != p->slots[p->cur_slot].im.h)
            why = RL_FG_SIZE;
    }
    bool note = choice != RL_FG_OFF;
    int64_t due[RL_FG_MADE_MAX + 1];
    uint32_t made = 0;
    /* A midpoint-only backend must not resample the host grid: that would present copies at high
     * refresh rates, and can lose the original altogether at non-integral ratios. */
    bool midpoint = note && (method <= RL_FG_METHOD_FSR3 || method == RL_FG_METHOD_FSR4 || method == RL_FG_METHOD_DLSSG) && rl_fg_most() == 2;
    bool pair = midpoint && !why && shown == 2 &&
                (rl_setting_bool("video.frame_pacing") || rl_setting_source_of("video.frame_pacing") == RL_SOURCE_DEFAULT);
    if (!pair)
        p->fg_pacer = (rl_fg_pacer){ 0 };
    int64_t period = display_period(p, refresh, why ? 1 : shown, midpoint);
    p->phased = false;
    if (why)
        rl_fg_note_skip(why);
    if (period && gap > 0 && gap < RL_FG_HITCH_NS && !why) {
        bool interpolate = shown > 1;
        shown = rl_fg_grid(&p->grid_next, ready, gap, period, due, p->phase);
        if (!shown && !capture) {
            /* The source advanced even without an output. Waiting for the next draw to retire
             * its predecessor can strand every slot and block the producer of that very draw. */
            return !p->release_mask || retire_draw(p);
        }
        if (!shown)
            due[shown++] = ready;
        else if (interpolate) {
            p->phased = true;
            made = shown - (p->phase[shown - 1] >= 0.9999f);
        } else {
            due[0] = due[shown - 1];
            shown = 1;
        }
        align_grid(p, due[0] + p->grid_delay);
        for (uint32_t k = 0; k < shown; k++)
            due[k] += p->grid_delay;
    } else {
        p->grid_next = 0;
        if (shown <= 1 || why) {
            shown = 1;
            due[0] = 0;
        } else {
            made = shown - 1;
            rl_fg_dues(ready - gap, ready, rl_fg_lead(p->fg_frame, shown), shown, due);
        }
    }
    p->fg_field = field;
    p->fg_made_n = made;
    p->fg_make_due = made != 0;
    p->fg_make_failed = false;
    bool ok = true;
    for (uint32_t k = 0; k < shown && ok; k++) {
        if (!pair && !wait_until(p, due[k]))
            return false;
        p->fg_show = k < made ? (int)k : -1;
        ok = draw(p, capture && k + 1 == shown, true, pair ? &due[k] : NULL);
        p->fg_show = -1;
        if (ok && note)
            rl_fg_note_present(k < made && !p->fg_make_failed, due[k], p->last_queued_ns);
        if (p->fg_make_failed) {
            rl_fg_note_skip(RL_FG_FAILED);
            break;
        }
    }
    if (!ok || p->fg_make_failed)
        p->fg_pacer = (rl_fg_pacer){ 0 };
    p->fg_make_due = false;
    return ok;
}

static void deadline(struct timespec *t, uint32_t ms)
{
    clock_gettime(CLOCK_REALTIME, t);
    t->tv_sec += ms / 1000;
    t->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t->tv_nsec >= 1000000000L) {
        t->tv_sec++;
        t->tv_nsec -= 1000000000L;
    }
}

/**
 * @brief Asks the window's overlay for its pixels (lock held; released around the call): a change marks the overlay
 * due for a draw and widens the rows to upload.
 */
static void ov_poll(rl_present *p)
{
    rl_present_overlay ov = p->ov;
    pthread_mutex_unlock(&p->lock);
    uint32_t w = 0, h = 0;
    int32_t dirty[4] = { 0 };
    const uint8_t *px = ov.pixels(ov.user, rl_clock_ns(), &w, &h, dirty);
    pthread_mutex_lock(&p->lock);
    if (!p->ov_on)
        return;
    /* An empty overlay keeps size 0, as it is stored below: comparing the size it reports would see a change at every
     * poll and redraw the picture each time (an idle on-screen controller on Android cost a GPU frame every 2 ms). */
    if (!px)
        w = h = 0;
    if (px != p->ov_px || w != p->ov_w || h != p->ov_h) {
        p->ov_upload_all = true;
        p->ov_due = true;
    }
    p->ov_px = px;
    p->ov_w = px ? w : 0;
    p->ov_h = px ? h : 0;
    if (px && dirty[2] > 0 && dirty[3] > 0) {
        uint32_t y0 = (uint32_t)(dirty[1] > 0 ? dirty[1] : 0), y1 = (uint32_t)(dirty[1] + dirty[3]);
        if (p->ov_y0 == p->ov_y1) {
            p->ov_y0 = y0;
            p->ov_y1 = y1;
        } else {
            p->ov_y0 = y0 < p->ov_y0 ? y0 : p->ov_y0;
            p->ov_y1 = y1 > p->ov_y1 ? y1 : p->ov_y1;
        }
        p->ov_due = true;
    }
}

static void destroy_presenter(rl_present *p);

#if defined(__APPLE__) || defined(RL_SDL_PREPARE_PRESENT)
/** @brief Let MoltenVK build its scaled blit while the host opens audio, without acquiring a drawable. */
static void prepare_blit(rl_present *p)
{
    const rlvk_dev *d = p->d;
    image src = { 0 }, dst = { 0 };
    rlvk_handle fence = 0;
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    rlvk_command_buffer_begin_info bi = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = RLVK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (!image_make(p, &src, 1, 1, RLVK_FORMAT_R8G8B8A8_UNORM) ||
        !image_make(p, &dst, 2, 2, RLVK_FORMAT_B8G8R8A8_UNORM) ||
        d->vkCreateFence(d->device, &fi, NULL, &fence) != RLVK_SUCCESS ||
        d->vkBeginCommandBuffer(p->cmd, &bi) != RLVK_SUCCESS)
        goto done;
    const uint32_t xfer = RLVK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t wr = RLVK_ACCESS_TRANSFER_WRITE_BIT, rd = RLVK_ACCESS_TRANSFER_READ_BIT;
    const int32_t to = RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, from = RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    rlvk_clear_color black = { .float32 = { 0, 0, 0, 1 } };
    rlvk_image_subresource_range all = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    layout(p, src.image, RLVK_IMAGE_LAYOUT_UNDEFINED, to, 0, wr, xfer, xfer);
    d->vkCmdClearColorImage(p->cmd, src.image, to, &black, 1, &all);
    layout(p, src.image, to, from, wr, rd, xfer, xfer);
    layout(p, dst.image, RLVK_IMAGE_LAYOUT_UNDEFINED, to, 0, wr, xfer, xfer);
    blit(p, src.image, 1, 1, dst.image, 0, 0, 2, 2, RLVK_FILTER_NEAREST);
    if (d->vkEndCommandBuffer(p->cmd) == RLVK_SUCCESS) {
        rlvk_submit_info sub = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &p->cmd };
        rl_vkdev_queue_lock();
        rlvk_result result = rl_vkdev_result(d->checked_QueueSubmit(d->queue, 1, &sub, fence));
        rl_vkdev_queue_unlock();
        if (result == RLVK_SUCCESS)
            rl_vkdev_result(d->checked_WaitForFences(d->device, 1, &fence, 1, UINT64_MAX));
    }
done:
    if (fence)
        d->vkDestroyFence(d->device, fence, NULL);
    image_free(p, &dst);
    image_free(p, &src);
}
#endif

static void *thread_main(void *arg)
{
    rl_thread_name("relift-present");
    rl_place_role_enter(RL_PLACE_PRESENT);
    rl_present *p = arg;
#if defined(__APPLE__) || defined(RL_SDL_PREPARE_PRESENT)
    if (p->win->prepare_rgb)
        prepare_blit(p);
#endif
    pc_read(p);
    rl_flashwatch_open(&p->flash, rl_setting_str("present.flash"));
    pthread_mutex_lock(&p->lock);
    for (;;) {
#ifdef __ANDROID__
        bool background = !p->quit && __atomic_load_n(&p->win->background, __ATOMIC_ACQUIRE);
        if (!p->surface_ok || p->quit || p->drop_pending || background) {
            if (p->layer) {
                pthread_mutex_unlock(&p->lock);
                layer_drop(p);
                pthread_mutex_lock(&p->lock);
            }
            p->holds = false;
            if (!p->surface_ok || p->quit)
                p->capture_want = false;
            pthread_cond_broadcast(&p->cond);
            if (p->quit)
                break;
            if (p->surface || p->swapchain) {
                p->drop_pending = false;
                pthread_mutex_unlock(&p->lock);
                drop_surface(p);
                pthread_mutex_lock(&p->lock);
                continue;
            }
            p->drop_pending = false;
            if (!p->surface_ok) {
                pthread_cond_wait(&p->cond, &p->lock);
                continue;
            }
        }
        if (background) {
            struct timespec t;
            deadline(&t, IDLE_WAIT_MS);
            pthread_cond_timedwait(&p->cond, &p->lock, &t);
            continue;
        }
        if (p->pending_image) {

            pthread_mutex_unlock(&p->lock);
            layer_collect_copy(p, 10000000ull);
            pthread_mutex_lock(&p->lock);
            continue;
        }
#else
        if (p->holds && (!p->surface_ok || p->quit)) {
            pthread_mutex_unlock(&p->lock);
            drop_surface(p);
            pthread_mutex_lock(&p->lock);
            p->holds = false;
            pthread_cond_broadcast(&p->cond);
            continue;
        }
        if (p->quit)
            break;
#endif
        if (p->retry) {
            p->retry = false;
            p->create_failed = false;
            p->wsi_retry_at = 0;
            p->stale = true;
        }
        bool moved = __atomic_load_n(&p->win->generation, __ATOMIC_ACQUIRE) != p->gen_seen;
        if (moved) {
            p->create_failed = false;
            p->wsi_retry_at = 0;
        }
        uint64_t now = rl_clock_ns();
        if (p->surface_ok && now < p->wsi_retry_at) {
            uint64_t remaining = (p->wsi_retry_at - now + 999999u) / 1000000u;
            struct timespec t;
            deadline(&t, remaining > IDLE_WAIT_MS ? IDLE_WAIT_MS : (uint32_t)remaining);
            pthread_cond_timedwait(&p->cond, &p->lock, &t);
            continue;
        }
        if (p->ov_on && p->surface_ok && (p->have_frame || p->fresh)) {
#ifdef __ANDROID__
            p->holds = true;
#endif
            ov_poll(p);
        }
        bool redo = (p->have_frame || p->still_shown) && (p->stale || moved || (p->ov_on && p->ov_due));
        /* The compile screen is a live surface even when a driver compile takes seconds. Present the
         * cached pixels on this thread without waiting for another completion or rerasterizing the text. */
        bool ticking = p->warmup && p->still_shown && p->surface_ok && !p->create_failed;
        bool still_due = p->still_fresh;
        redo = redo || ticking;
#ifdef __ANDROID__
        redo = redo || p->retry_wsi;
#endif
        uint64_t since = rl_clock_ns() - p->last_draw_ns;
        if (redo && !p->stale && !moved && !p->fresh && !p->capture_want && !still_due && since < OVERLAY_MIN_NS) {
            struct timespec t;
            deadline(&t, (uint32_t)((OVERLAY_MIN_NS - since) / 1000000u) + 1u);
            pthread_cond_timedwait(&p->cond, &p->lock, &t);
            continue;
        }
        if (p->surface_ok && !p->create_failed && (p->fresh || p->capture_want || redo || still_due) &&
            (p->fresh || p->have_frame || p->still_on || p->still_shown)) {
            if (still_due) {
                p->still_fresh = false;
                if (p->still_on) {
                    uint8_t *t = p->still;
                    size_t c = p->still_cap;
                    p->still = p->still_next;
                    p->still_cap = p->still_next_cap;
                    p->still_next = t;
                    p->still_next_cap = c;
                    p->still_w = p->still_next_w;
                    p->still_h = p->still_next_h;
                }
                p->still_shown = p->still_on;
            }
            bool frame = p->fresh;
            if (p->fresh) {
                /* Frame generation keeps the frame shown as the one before; otherwise both go. */
                bool keep = p->next_slot >= 0 && p->cur_slot >= 0 &&
#ifdef __ANDROID__
                            !p->slots[p->cur_slot].wait_sem &&
#endif
                            rl_setting_enum("video.frame_generation") != RL_FG_OFF;
                if (p->prev_slot >= 0)
                    p->release_mask |= 1u << p->prev_slot;
                p->prev_slot = keep ? p->cur_slot : -1;
                if (p->cur_slot >= 0 && !keep)
                    p->release_mask |= 1u << p->cur_slot;
                if (p->next_slot >= 0) {
                    p->cur_slot = p->next_slot;
                    p->slots[p->cur_slot].state = SLOT_SHOWN;
                    p->work_w = p->next_w;
                    p->work_h = p->next_h;
                } else {
                    uint8_t *t = p->work;
                    size_t c = p->work_cap;
                    p->work = p->next;
                    p->work_cap = p->next_cap;
                    p->next = t;
                    p->next_cap = c;
                    p->work_w = p->next_w;
                    p->work_h = p->next_h;
                    p->cur_slot = -1;
                }
                p->next_slot = -1;
                p->work_sw = p->next_sw;
                p->work_sh = p->next_sh;
                p->work_fit = p->next_fit;
                p->fresh = false;
                p->work_ready_ns = p->next_ready_ns;
                p->work_number = p->received;
                p->have_frame = true;
                p->drew.fresh = true;
            } else {
                p->drew.fresh = false;
            }
            bool capture = p->capture_want;
            p->ov_due = false;
#ifdef __ANDROID__
            p->retry_wsi = false;
#endif
            p->holds = true;
            p->last_draw_ns = rl_clock_ns();
            pthread_mutex_unlock(&p->lock);
            bool shown = frame ? show_frame(p, capture) : draw(p, capture, false, NULL);
            pthread_mutex_lock(&p->lock);
#ifdef __ANDROID__
            if (!p->surface_ok || p->quit || p->drop_pending)
                continue;
#else
            if (!p->surface)
                p->holds = false;
#endif
            if (!shown && !p->wsi_retry_at && !p->fresh && p->surface_ok && !p->quit) {
                struct timespec t;
                deadline(&t, IDLE_WAIT_MS);
                pthread_cond_timedwait(&p->cond, &p->lock, &t);
            }
            continue;
        }
        struct timespec t;
        deadline(&t, p->ov_on && p->have_frame ? OVERLAY_POLL_MS : IDLE_WAIT_MS);
        pthread_cond_timedwait(&p->cond, &p->lock, &t);
    }
#ifdef __ANDROID__
    rl_afme_gl_close(p->afme_gl);
    while (!p->close_handed_off)
        pthread_cond_wait(&p->cond, &p->lock);
#endif
    pthread_mutex_unlock(&p->lock);
    rl_place_role_leave();
#ifdef __ANDROID__
    destroy_presenter(p);
#endif
    return NULL;
}

/** @brief The newest open presenter, for rl_present_last_picture; cleared by rl_present_close. */
static _Atomic(rl_present *) g_last_open;
static rl_present *g_present_windows;

void rl_present_window_wake(rl_window *w)
{
    pthread_mutex_lock(&g_window_lock);
    for (rl_present *p = g_present_windows; p; p = p->window_next)
        if (p->win == w) {
            pthread_mutex_lock(&p->lock);
            pthread_cond_broadcast(&p->cond);
            pthread_mutex_unlock(&p->lock);
        }
    pthread_mutex_unlock(&g_window_lock);
}

void rl_present_window_resized(rl_window *w)
{
    __atomic_add_fetch(&w->generation, 1, __ATOMIC_RELEASE);
    rl_present_window_wake(w);
}

static void publish_window_size(rl_present *p, uint32_t width, uint32_t height)
{
    pthread_mutex_lock(&g_window_lock);
    if (atomic_load(&g_last_open) == p)
        rl_render_window_size_set(width, height);
    pthread_mutex_unlock(&g_window_lock);
}

uint8_t *rl_present_last_picture(uint32_t timeout_ms, uint32_t *width, uint32_t *height)
{
    rl_present *p = atomic_load(&g_last_open);
    *width = *height = 0;
    return p ? rl_present_snapshot(p, timeout_ms, width, height) : NULL;
}

rl_present *rl_present_open(rl_window *w)
{
    const rlvk_dev *d = rl_vkdev();
    if (!d || !d->surfaces) {
        rl_log(RL_LOG_ERROR, "present", "no Vulkan device with swapchains: the %s window cannot show frames",
               w && w->b ? w->b->name : "new");
        return NULL;
    }
    rl_present *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->win = w;
    p->fit = p->next_fit = p->work_fit = RL_PRESENT_DEFAULT_FIT;
    p->d = d;
    p->surface_ok = true;
    p->next_slot = p->cur_slot = p->prev_slot = -1;
    p->fg_show = -1;
    p->stats.mode = -1;
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->cond, NULL);
    p->gen_seen = ~(uint64_t)0;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, watch_once);
    p->mode_seen = __atomic_load_n(&g_mode_changes, __ATOMIC_ACQUIRE);
    if (!start_objects(p) || pthread_create(&p->thread, NULL, thread_main, p) != 0) {
        rl_present_close(p);
        return NULL;
    }
    p->thread_started = true;
    uint32_t width, height;
    rl_window_size(w, &width, &height);
    pthread_mutex_lock(&g_window_lock);
    p->window_next = g_present_windows;
    g_present_windows = p;
    rl_render_window_size_set(width, height);
    atomic_store(&g_last_open, p);
#if RL_HAVE_SCREENFX
    rl_post_publish_screenfx(screenfx_device_ready(d));
#endif
    pthread_mutex_unlock(&g_window_lock);
    if (rl_setting_enum("video.frame_generation") != RL_FG_OFF) {
        rl_post_device dev = { .instance = (uint64_t)d->instance,
                               .physical_device = (uint64_t)d->phys,
                               .device = (uint64_t)d->device,
                               .queue = (uint64_t)d->queue,
                               .queue_family = d->family };
        rlvk_gipa_fn gdpa = (rlvk_gipa_fn)d->gipa(d->instance, "vkGetDeviceProcAddr");
        memcpy(&dev.get_device_proc_addr, &gdpa, sizeof gdpa);
        if (rl_fg_wanted())
            rl_fg_prepare(&dev);
    }
    return p;
}

static void free_objects(rl_present *p)
{
    const rlvk_dev *d = p->d;
#ifndef __ANDROID__
    idle(p);
#endif
    image_free(p, &p->src);
    image_free(p, &p->pre);
    image_free(p, &p->pic);
    for (int i = 0; i < 4; i++)
        image_free(p, &p->blur[i]);
    image_free(p, &p->black);
    image_free(p, &p->frame);
    rl_vkdev_buf_free(d, &p->fr_buf);
    rl_vkdev_buf_free(d, &p->ov_buf);
    if (p->ov_pipe)
        d->vkDestroyPipeline(d->device, p->ov_pipe, NULL);
    if (p->ov_layout)
        d->vkDestroyPipelineLayout(d->device, p->ov_layout, NULL);
    if (p->ov_dpool)
        d->vkDestroyDescriptorPool(d->device, p->ov_dpool, NULL);
    if (p->ov_set_layout)
        d->vkDestroyDescriptorSetLayout(d->device, p->ov_set_layout, NULL);
    for (uint32_t i = 0; i < SLOTS; i++)
        slot_free(p, &p->slots[i]);
#if defined(__ANDROID__)
    rl_afme_image_free(d, &p->prediction);
#endif
    rl_post_gpu_free(p->post);
#if RL_HAVE_SCREENFX
    screenfx_reset(p);
#endif
    rl_vkdev_buf_free(d, &p->stage);
    rl_vkdev_buf_free(d, &p->readback);
    rl_flashwatch_close(&p->flash);
    if (p->acquired) {
#ifdef __ANDROID__
        d->vkDestroyFence(d->device, p->acquired, NULL);
#else
        d->vkDestroySemaphore(d->device, p->acquired, NULL);
#endif
    }
    if (p->fence)
        d->vkDestroyFence(d->device, p->fence, NULL);
    if (p->pool)
        d->vkDestroyCommandPool(d->device, p->pool, NULL);
}

static void destroy_presenter(rl_present *p)
{
#ifdef __ANDROID__
    layer_drop(p);
    while (!layer_collect_copy(p, WAIT_SLICE_NS))
        rl_sleep_ns(WAIT_SLICE_NS);
    while (!finish_fence(p, p->fence))
        rl_sleep_ns(WAIT_SLICE_NS);
    for (uint32_t i = 0; i < SLOTS; i++)
        while (!source_finished(p->d, &p->slots[i]))
            rl_sleep_ns(WAIT_SLICE_NS);
#endif
    drop_surface(p);
    free_objects(p);
    pthread_mutex_destroy(&p->lock);
    pthread_cond_destroy(&p->cond);
    free(p->next);
    free(p->work);
    free(p->still);
    free(p->still_next);
    free(p->captured);
    free(p);
}

void rl_present_close(rl_present *p)
{
    if (!p)
        return;
    pthread_mutex_lock(&g_window_lock);
    rl_present **at = &g_present_windows;
    while (*at && *at != p)
        at = &(*at)->window_next;
    if (*at)
        *at = p->window_next;
    if (atomic_load(&g_last_open) == p) {
        atomic_store(&g_last_open, NULL);
#if RL_HAVE_SCREENFX
        rl_post_publish_screenfx(false);
#endif
        rl_render_window_size_set(0, 0);
    }
    pthread_mutex_unlock(&g_window_lock);
    if (p->thread_started) {
        pthread_mutex_lock(&p->lock);
        p->quit = true;
        pthread_cond_broadcast(&p->cond);
#ifdef __ANDROID__
        pthread_detach(p->thread);
        while (p->holds)
            pthread_cond_wait(&p->cond, &p->lock);
        p->close_handed_off = true;
        pthread_cond_broadcast(&p->cond);
        pthread_mutex_unlock(&p->lock);
        return;
#else
        pthread_mutex_unlock(&p->lock);
        pthread_join(p->thread, NULL);
#endif
    }
    destroy_presenter(p);
}

void rl_present_frame(rl_present *p, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t shown_w,
                      uint32_t shown_h, bool fit, uint32_t win_w, uint32_t win_h, rl_present_rect *place)
{
    if (place) {
        rl_present_place(shown_w, shown_h, win_w, win_h, rl_post_integer(fit), place);
    }
    if (!p || !rgb || !width || !height)
        return;
    rl_frame_set_picture(width, height);
    frame_limit(p);
    size_t bytes = (size_t)width * height * 3;
    pthread_mutex_lock(&p->lock);
    if (bytes > p->next_cap) {
        uint8_t *g = realloc(p->next, bytes);
        if (!g) {
            pthread_mutex_unlock(&p->lock);
            return;
        }
        p->next = g;
        p->next_cap = bytes;
    }
    memcpy(p->next, rgb, bytes);
    if (p->fresh)
        p->stats.replaced++;
    if (p->next_slot >= 0)
        release_slot(&p->slots[p->next_slot]);
    p->next_slot = -1;
    p->next_w = width;
    p->next_h = height;
    p->next_sw = shown_w ? shown_w : width;
    p->next_sh = shown_h ? shown_h : height;
    p->next_fit = fit;
    p->fresh = true;
    p->received++;
    p->next_ready_ns = g_frame_clock();
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
    rl_gpu_floor_frame();
}

static bool slot_begin(rl_present *p, uint32_t w, uint32_t h, rl_present_slot *out, bool *busy)
{
    if (busy)
        *busy = false;
    if (!p || !w || !h)
        return false;
    pthread_mutex_lock(&p->lock);
    if (!p->gpu_frames) {
        p->gpu_frames = true;
        p->stale = true;
    }
    struct timespec t;
    if (!busy)
        deadline(&t, SLOT_WAIT_MS);
    int found = -1;
    for (;;) {
        bool pending = false;
        for (int i = 0; i < SLOTS && found < 0; i++) {
            slot *s = &p->slots[i];
#ifdef __ANDROID__
            if (s->state == SLOT_PENDING && source_finished(p->d, s)) {
                s->wait_sem = 0;
                s->state = SLOT_FREE;
            }
#endif
            pending |= s->state == SLOT_PENDING;
            if (s->state == SLOT_FREE)
                found = i;
        }
        if (found >= 0 || p->quit || busy)
            break;
        if (pending) {
            struct timespec probe;
            deadline(&probe, 10);
            if (probe.tv_sec < t.tv_sec || (probe.tv_sec == t.tv_sec && probe.tv_nsec < t.tv_nsec)) {
                pthread_cond_timedwait(&p->cond, &p->lock, &probe);
                continue;
            }
        }
        if (pthread_cond_timedwait(&p->cond, &p->lock, &t) != 0)
            break;
    }
    if (found < 0 || p->quit) {
        if (busy)
            *busy = !p->quit;
        pthread_mutex_unlock(&p->lock);
        return false;
    }
    p->slots[found].state = SLOT_FILLING;
    pthread_mutex_unlock(&p->lock);
    rl_capture_present_begin();
    int32_t format = source_format(p);
    if (!slot_image(p, &p->slots[found], w, h, format)) {
        pthread_mutex_lock(&p->lock);
        p->slots[found].state = SLOT_FREE;
        pthread_mutex_unlock(&p->lock);
        return false;
    }
    out->image = p->slots[found].im.image;
    out->format = format;
    out->index = (uint32_t)found;
    out->fg_hud_refused = false;
    out->fg_hud_field = 0;
    return true;
}

bool rl_present_slot_begin(rl_present *p, uint32_t w, uint32_t h, rl_present_slot *out)
{
    return slot_begin(p, w, h, out, NULL);
}

bool rl_present_slot_try_begin(rl_present *p, uint32_t w, uint32_t h, rl_present_slot *out, bool *busy)
{
    return slot_begin(p, w, h, out, busy);
}

void rl_present_slot_abort(rl_present *p, const rl_present_slot *s)
{
    pthread_mutex_lock(&p->lock);
    p->slots[s->index].state = SLOT_FREE;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
}

void rl_present_slot_end(rl_present *p, const rl_present_slot *s, uint32_t shown_w, uint32_t shown_h)
{
    rl_present_slot_end_after(p, s, shown_w, shown_h, 0, 0, false);
}

void rl_present_slot_end_after(rl_present *p, const rl_present_slot *s, uint32_t shown_w, uint32_t shown_h,
                               uint64_t semaphore, uint64_t value, bool host_signaled)
{
    frame_limit(p);
    pthread_mutex_lock(&p->lock);
    slot *sl = &p->slots[s->index];
    sl->wait_sem = (rlvk_handle)(uintptr_t)semaphore;
    sl->wait_value = value;
    sl->wait_cpu = host_signaled && semaphore;
    sl->fg_field = rl_fg_latest();
    sl->fg_hud_refused = s->fg_hud_refused;
    sl->fg_hud_field = s->fg_hud_field;
    if (p->fresh)
        p->stats.replaced++;
    if (p->next_slot >= 0)
        release_slot(&p->slots[p->next_slot]);
    sl->state = SLOT_READY;
    p->next_slot = (int)s->index;
    p->next_w = sl->im.w;
    p->next_h = sl->im.h;
    p->next_sw = shown_w ? shown_w : sl->im.w;
    p->next_sh = shown_h ? shown_h : sl->im.h;
    p->next_fit = p->fit;
    p->fresh = true;
    p->received++;
    p->next_ready_ns = g_frame_clock();
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
    rl_gpu_floor_frame();
    rl_capture_present_end();
}

void rl_present_set_fit(rl_present *p, bool fit)
{
    pthread_mutex_lock(&p->lock);
    p->fit = fit;
    pthread_mutex_unlock(&p->lock);
}

bool rl_present_shown(rl_present *p, rl_present_rect *at, uint32_t *frame_w, uint32_t *frame_h)
{
    pthread_mutex_lock(&p->lock);
    bool ok = p->shown_at.w && p->shown_at.h;
    *at = p->shown_at;
    *frame_w = p->shown_fw;
    *frame_h = p->shown_fh;
    pthread_mutex_unlock(&p->lock);
    return ok;
}

void rl_present_surface(rl_present *p, bool have)
{
    if (!p)
        return;
    pthread_mutex_lock(&p->lock);
    p->surface_ok = have;
    if (have)
        p->retry = true;
    pthread_cond_broadcast(&p->cond);
    uint64_t start = rl_clock_ns();
    bool warned = false;
    while (!have && p->holds) {
        struct timespec t;
        deadline(&t, 1000);
        pthread_cond_timedwait(&p->cond, &p->lock, &t);
        if (!warned && p->holds && rl_clock_ns() - start > 1000000000ull) {
            warned = true;
            rl_log(RL_LOG_WARN, "present", "still waiting for the presenter to let the surface go");
        }
    }
    pthread_mutex_unlock(&p->lock);
    if (!have)
        publish_window_size(p, 0, 0);
}

void rl_present_stats_get(rl_present *p, rl_present_stats *out)
{
    pthread_mutex_lock(&p->lock);
    *out = p->stats;
    pthread_mutex_unlock(&p->lock);
}

uint8_t *rl_present_capture(rl_present *p, uint32_t timeout_ms, uint32_t *width, uint32_t *height)
{
    pthread_mutex_lock(&p->lock);
    free(p->captured);
    p->captured = NULL;
    p->capture_want = true;
    pthread_cond_broadcast(&p->cond);
    struct timespec t;
    deadline(&t, timeout_ms);
    while (!p->captured && pthread_cond_timedwait(&p->cond, &p->lock, &t) == 0)
        ;
    uint8_t *out = p->captured;
    p->captured = NULL;
    p->capture_want = false;
    *width = out ? p->cap_w : 0;
    *height = out ? p->cap_h : 0;
    pthread_mutex_unlock(&p->lock);
    return out;
}

static void still(rl_present *p, const uint8_t *rgb, uint32_t width, uint32_t height, bool rgba)
{
    if (!p)
        return;
    size_t bytes = (size_t)width * height * 3;
    pthread_mutex_lock(&p->lock);
    if (rgb && width && height && bytes > p->still_next_cap) {
        uint8_t *g = realloc(p->still_next, bytes);
        if (!g) {
            pthread_mutex_unlock(&p->lock);
            return;
        }
        p->still_next = g;
        p->still_next_cap = bytes;
    }
    p->still_on = rgb && width && height;
    p->warmup = p->still_on && rgba;
    if (p->still_on) {
        if (rgba) {
            for (size_t i = 0; i < (size_t)width * height; i++)
                memcpy(p->still_next + i * 3, rgb + i * 4, 3);
        } else {
            memcpy(p->still_next, rgb, bytes);
        }
        p->still_next_w = width;
        p->still_next_h = height;
    }
    p->still_fresh = true;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
}

void rl_present_still(rl_present *p, const uint8_t *rgb, uint32_t width, uint32_t height)
{
    still(p, rgb, width, height, false);
}

void rl_present_warmup(rl_present *p, uint32_t width, uint32_t height)
{
    if (!width || !height)
        return;
    rl_warmup_view(width, height);
    uint32_t w, h;
    int32_t dirty[4];
    const uint8_t *px = rl_warmup_pixels(rl_clock_ns(), &w, &h, dirty);
    if (px && w == width && h == height && dirty[2] > 0 && dirty[3] > 0)
        still(p, px, w, h, true);
}

uint8_t *rl_present_snapshot(rl_present *p, uint32_t timeout_ms, uint32_t *width, uint32_t *height)
{
    uint32_t cw = 0, ch = 0;
    uint8_t *img = rl_present_capture(p, timeout_ms, &cw, &ch);
    *width = *height = 0;
    if (!img)
        return NULL;
    pthread_mutex_lock(&p->lock);
    uint32_t t = p->cur_slot >= 0 && !p->still_shown ? RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : p->sc_transform;
    pthread_mutex_unlock(&p->lock);
    bool quarter = (t & QUARTER_TURNS) != 0;
    uint32_t lw = quarter ? ch : cw, lh = quarter ? cw : ch;
    if (!(t & (QUARTER_TURNS | RLVK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR))) {
        *width = cw;
        *height = ch;
        return img;
    }
    uint32_t *out = malloc((size_t)lw * lh * 4);
    if (!out) {
        free(img);
        return NULL;
    }
    const uint32_t *in = (const uint32_t *)(void *)img;
    for (uint32_t y = 0; y < lh; y++)
        for (uint32_t x = 0; x < lw; x++) {
            size_t at;
            if (t & RLVK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR)
                at = (size_t)x * lh + (lh - 1 - y);
            else if (t & RLVK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)
                at = (size_t)(lw - 1 - x) * lh + y;
            else
                at = (size_t)(lh - 1 - y) * lw + (lw - 1 - x);
            out[(size_t)y * lw + x] = in[at];
        }
    free(img);
    *width = lw;
    *height = lh;
    return (uint8_t *)out;
}
