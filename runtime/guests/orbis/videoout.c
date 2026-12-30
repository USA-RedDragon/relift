#include "agc_flip.h"
#include "pm4_shadow.h"
#include "equeue.h"
#include "hle_handlers.h"
#include "orbis_int.h"
#include "videoout.h"
#include "videoout_ranges.h"

#include <relift/frame.h>
#include <relift/menu.h>
#include <relift/pacing.h>
#include <relift/ports.h>
#include <relift/touchpad.h>
#include <relift/window.h>

#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>

#define PIXEL_RGBA8 UINT64_C(0x8000000022000000)
#define PIXEL_BGRA8 UINT64_C(0x8000000000000000)
#define VBLANK_NS_NUM UINT64_C(1001000000000)
#define VBLANK_NS_DEN 60000u

enum { PRIMARY_HANDLE = 1, SYSTEM_USER = 0xff, ATTR_BYTES = 80, DESC_BYTES = 32, MAX_BUFFERS = RL_VIDEO_BUFFERS, MAX_FLIPS = RL_VIDEO_FLIPS };
enum { TILE_WIDTH = 512, TILE_HEIGHT = 128, TILE_WORDS = TILE_WIDTH * TILE_HEIGHT };
enum { VIDEO_FILTER = -13, FLIP_EVENT = 6, FLAG_CLEAR = 0x20, EVENT_BYTES = 32 };
#define FLIP_IDENT ((uint64_t)FLIP_EVENT << 48 | (uint64_t)PRIMARY_HANDLE << 40)

typedef struct video_subscription {
    uint64_t queue;
    struct video_subscription *next;
} video_subscription;

typedef struct video_buffer {
    uint64_t addr;
    size_t bytes;
    uint32_t width, height;
    uint32_t bgra_pitch;
} video_buffer;

typedef struct video_flip {
    uint64_t marker, submit_tsc;
    uint32_t index, rate;
} video_flip;

static pthread_mutex_t port_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t subscription_lock = PTHREAD_MUTEX_INITIALIZER;
static video_subscription *subscriptions;
static pthread_cond_t port_change = PTHREAD_COND_INITIALIZER;
/** @brief Last process teardown epoch, retained after clearing the port. */
static uint64_t shutdown_generation;
static struct {
    pthread_t worker;
    bool started, shutdown, open, registered;
    uint64_t generation, opened_ns, vblank, count, marker, last_flip_vblank;
    uint64_t shown_us, shown_tsc, submit_tsc;
    uint32_t current_index, flip_head, flip_count, encoded_flips, bgra_sets, flip_rate;
    video_flip flips[MAX_FLIPS];
    const char *title;
    video_buffer buffers[MAX_BUFFERS];
} port;

static uint32_t get32(const uint8_t *p)
{
    uint32_t n;
    memcpy(&n, p, sizeof n);
    return n;
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t n;
    memcpy(&n, p, sizeof n);
    return n;
}

static void set32(uint8_t *p, uint32_t n) { memcpy(p, &n, sizeof n); }
static void set64(uint8_t *p, uint64_t n) { memcpy(p, &n, sizeof n); }

static void stack_pair(const rl_orbis_call *k, uint64_t pair[2], const char *name)
{
    if (!rl_orbis_import_stack_read(k, pair, sizeof(uint64_t) * 2))
        rl_orbis_stop("orbis-videoout", "%s: unreadable stack arguments", name);
}

static bool active_handle(uint64_t handle) { return port.open && (uint32_t)handle == PRIMARY_HANDLE; }

static void remove_subscription(video_subscription **slot)
{
    video_subscription *entry = *slot;
    *slot = entry->next;
    free(entry);
}

static video_subscription **find_subscription(uint64_t queue)
{
    video_subscription **slot = &subscriptions;
    while (*slot && (*slot)->queue != queue)
        slot = &(*slot)->next;
    return slot;
}

static void clear_subscriptions(void)
{
    while (subscriptions) {
        rl_orbis_equeue_unregister(subscriptions->queue, VIDEO_FILTER, FLIP_IDENT);
        remove_subscription(&subscriptions);
    }
}

static void notify_flip(uint64_t generation, uint64_t marker)
{
    pthread_mutex_lock(&subscription_lock);
    pthread_mutex_lock(&port_lock);
    bool live = port.open && port.generation == generation;
    pthread_mutex_unlock(&port_lock);
    if (!live) {
        pthread_mutex_unlock(&subscription_lock);
        return;
    }
    uint64_t packed = (marker << 16) | UINT64_C(0x1000);
    int64_t data;
    memcpy(&data, &packed, sizeof data);
    for (video_subscription **slot = &subscriptions; *slot;) {
        if (rl_orbis_equeue_trigger((*slot)->queue, VIDEO_FILTER, FLIP_IDENT, 0, data))
            slot = &(*slot)->next;
        else
            remove_subscription(slot);
    }
    pthread_mutex_unlock(&subscription_lock);
}

static uint32_t tiled_word(uint32_t x, uint32_t y, uint32_t width)
{
    static const uint16_t x_bit[9] = { 1, 2, 32, 64, 2176, 512, 8448, 16384, 32768 };
    static const uint16_t y_bit[7] = { 4, 8, 16, 1088, 128, 256, 4608 };
    uint32_t in_tile = 0;
    for (unsigned i = 0; i < sizeof x_bit / sizeof x_bit[0]; ++i)
        if (x & (1u << i))
            in_tile ^= x_bit[i];
    for (unsigned i = 0; i < sizeof y_bit / sizeof y_bit[0]; ++i)
        if (y & (1u << i))
            in_tile ^= y_bit[i];
    return (y / TILE_HEIGHT) * TILE_HEIGHT * width + (x / TILE_WIDTH) * TILE_WORDS + in_tile;
}

static bool request_window_close(rl_window *win)
{
    if (!win || !__atomic_exchange_n(&win->close_requested, false, __ATOMIC_ACQ_REL))
        return false;
    rl_window_emit(win, RL_WINDOW_CLOSE);
    return true;
}

static bool video_write(uint64_t addr, const void *src, size_t bytes)
{
    rl_shadow_access(SH_VIDEO, addr, bytes, true);
    return rl_orbis_write(addr, src, bytes);
}

static bool scanout_read(uint64_t addr, void *dst, size_t bytes)
{
    rl_shadow_access(SH_SCANOUT, addr, bytes, false);
    return rl_orbis_read(addr, dst, bytes);
}

static bool video_read(uint64_t addr, void *dst, size_t bytes)
{
    rl_shadow_access(SH_VIDEO, addr, bytes, false);
    return rl_orbis_read(addr, dst, bytes);
}

static void present_buffer(const video_buffer *b, const char *title, rl_window **win)
{
    const rl_window_backend *backend = rl_window_backend_current();
    if (!backend) {
        rl_frame_presented();
        return;
    }
    uint8_t *tiled = malloc(b->bytes), *rgb = malloc((size_t)b->width * b->height * 3u);
    if (!tiled || !rgb || !b->addr || !rl_orbis_guest_accessible(b->addr, b->bytes, RL_VM_R) || !scanout_read(b->addr, tiled, b->bytes))
        rl_orbis_stop("orbis-videoout", "scanout: cannot read registered buffer");
    for (uint32_t y = 0; y < b->height; ++y) {
        for (uint32_t x = 0; x < b->width; ++x) {
            uint8_t *dst = rgb + ((size_t)y * b->width + x) * 3u;
            if (b->bgra_pitch) {
                const uint8_t *src = tiled + ((size_t)y * b->bgra_pitch + x) * 4u;
                dst[0] = src[2];
                dst[1] = src[1];
                dst[2] = src[0];
            } else {
                memcpy(dst, tiled + (size_t)tiled_word(x, y, b->width) * 4u, 3);
            }
        }
    }
    if (!*win && backend->open)
        *win = backend->open(title && *title ? title : "relift", b->width, b->height);
    if (!request_window_close(*win)) {
        bool shown = *win && rl_window_present_rgb(*win, rgb, b->width, b->height);
        if (!request_window_close(*win)) {
            if (!shown)
                rl_orbis_stop("orbis-videoout", "scanout: host presentation unavailable");
            rl_frame_presented();
        }
    }
    free(rgb);
    free(tiled);
}

static pthread_cond_t watch_change = PTHREAD_COND_INITIALIZER;

typedef struct presentation_watch {
    uint64_t serial;
    bool active, done;
} presentation_watch;

static void *watch_presentation(void *arg)
{
    presentation_watch *watch = arg;
    uint64_t serial = 0, start = 0, warned = 0;
    pthread_mutex_lock(&port_lock);
    while (!watch->done) {
        if (!watch->active || warned == watch->serial) {
            pthread_cond_wait(&watch_change, &port_lock);
            continue;
        }
        uint64_t current = watch->serial;
        pthread_mutex_unlock(&port_lock);
        uint64_t now = rl_menu_game_clock_ns();
        if (current != serial || rl_touchpad_paused()) {
            serial = current;
            start = now;
        }
        if (now - start >= UINT64_C(3000000000)) {
            pthread_mutex_lock(&port_lock);
            bool stalled = watch->active && watch->serial == serial;
            pthread_mutex_unlock(&port_lock);
            if (stalled) {
                warned = serial;
                fputs("orbis-videoout: warning: host presentation stalled for 3 seconds; waiting for the window to resume, keeping queued flips\n", stderr);
            }
        }
        rl_sleep_ns(100000000);
        pthread_mutex_lock(&port_lock);
    }
    pthread_mutex_unlock(&port_lock);
    return NULL;
}

static void require_mirror(bool ok)
{
    if (!ok) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "cannot track display buffer lifetime");
    }
}

static void *video_clock(void *unused)
{
    (void)unused;
    rl_window *win = NULL;
    uint64_t input_frame = 0;
    presentation_watch watch = { 0 };
    pthread_t monitor;
    bool attempted = false, started = false;
    pthread_mutex_lock(&port_lock);
    while (!port.shutdown) {
        if (!port.open) {
            if (!win) {
                pthread_cond_wait(&port_change, &port_lock);
            } else {
                pthread_mutex_unlock(&port_lock);
                request_window_close(win);
                rl_sleep_ns(VBLANK_NS_NUM / VBLANK_NS_DEN);
                pthread_mutex_lock(&port_lock);
            }
            continue;
        }
        uint64_t when = port.opened_ns + rl_pacing_period_elapsed_ns(port.vblank + 1, VBLANK_NS_NUM, VBLANK_NS_DEN);
        uint64_t now = rl_clock_ns();
        if (now < when) {
            pthread_mutex_unlock(&port_lock);
            rl_sleep_ns(when - now);
            pthread_mutex_lock(&port_lock);
            continue;
        }
        uint64_t generation = port.generation;
        uint64_t next = rl_pacing_period_index_ns(now - port.opened_ns, VBLANK_NS_NUM, VBLANK_NS_DEN);
        input_frame += next - port.vblank;
        uint32_t slot = port.flip_head;
        video_flip flip = port.flips[slot];
        bool pending = port.flip_count != 0 && (!flip.rate || next - port.last_flip_vblank > flip.rate);
        video_buffer buffer = port.buffers[flip.index];
        const char *title = port.title;
        bool unavailable = false;
        if (pending)
            require_mirror(rl_orbis_video_begin(generation, slot, flip.index));
        if (pending && rl_window_backend_current()) {
            if (!attempted) {
                attempted = true;
                started = pthread_create(&monitor, NULL, watch_presentation, &watch) == 0;
                unavailable = !started;
            }
            watch.active = true;
            ++watch.serial;
            pthread_cond_signal(&watch_change);
        }
        pthread_mutex_unlock(&port_lock);
        if (unavailable)
            fputs("orbis-videoout: warning: cannot monitor host presentation stalls\n", stderr);
        rl_ports_script_frame(input_frame);
        if (!request_window_close(win) && pending)
            present_buffer(&buffer, title, &win);
        pthread_mutex_lock(&port_lock);
        if (pending)
            require_mirror(rl_orbis_video_end(generation, slot));
        watch.active = false;
        bool notify = false;
        if (port.open && port.generation == generation) {
            port.vblank = next;
            if (pending) {
                port.flip_head = (port.flip_head + 1) % MAX_FLIPS;
                --port.flip_count;
                port.last_flip_vblank = next;
                port.marker = flip.marker;
                port.shown_us = rl_orbis_elapsed_us();
                port.shown_tsc = h_sceKernelReadTsc(NULL);
                port.submit_tsc = flip.submit_tsc;
                port.current_index = flip.index;
                ++port.count;
                notify = true;
            }
            pthread_cond_broadcast(&port_change);
        }
        if (notify) {
            pthread_mutex_unlock(&port_lock);
            notify_flip(generation, flip.marker);
            pthread_mutex_lock(&port_lock);
        }
    }
    watch.done = true;
    pthread_cond_signal(&watch_change);
    pthread_mutex_unlock(&port_lock);
    if (started)
        pthread_join(monitor, NULL);
    rl_window_close_display(win);
    return NULL;
}

void rl_orbis_videoout_title(const char *title)
{
    pthread_mutex_lock(&port_lock);
    port.title = title;
    pthread_mutex_unlock(&port_lock);
}

void rl_orbis_videoout_reset(void)
{
    pthread_mutex_lock(&subscription_lock);
    pthread_mutex_lock(&port_lock);
    port.open = false;
    port.shutdown = true;
    shutdown_generation = port.generation;
    pthread_cond_broadcast(&port_change);
    pthread_mutex_unlock(&port_lock);
    clear_subscriptions();
    pthread_mutex_unlock(&subscription_lock);
    if (port.started)
        pthread_join(port.worker, NULL);
    pthread_mutex_lock(&port_lock);
    require_mirror(rl_orbis_video_cancel(shutdown_generation));
    memset(&port, 0, sizeof port);
    port.generation = shutdown_generation;
    pthread_mutex_unlock(&port_lock);
}

uint64_t h_sceVideoOutOpen(rl_orbis_call *k)
{
    uint32_t user = (uint32_t)k->a[0], bus = (uint32_t)k->a[1], index = (uint32_t)k->a[2];
    if (user != SYSTEM_USER || bus != 0 || index != 0 || k->a[3] != 0)
        rl_orbis_stop("orbis-videoout", "sceVideoOutOpen: unsupported user %#x, bus %#x, index %u or parameter %#" PRIx64,
                      user, bus, index, k->a[3]);
    pthread_mutex_lock(&port_lock);
    if (port.open || port.shutdown || port.generation == UINT64_MAX) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutOpen: primary bus cannot be opened");
    }
    if (!port.started && pthread_create(&port.worker, NULL, video_clock, NULL) != 0) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutOpen: cannot start vblank clock");
    }
    port.started = true;
    port.open = true;
    port.flip_head = port.flip_count = 0;
    port.registered = false;
    port.bgra_sets = 0;
    port.opened_ns = rl_clock_ns();
    port.count = port.vblank = port.last_flip_vblank = 0;
    port.flip_rate = 0;
    port.marker = UINT64_MAX;
    port.shown_us = port.shown_tsc = port.submit_tsc = 0;
    port.current_index = UINT32_MAX;
    ++port.generation;
    memset(port.buffers, 0, sizeof port.buffers);
    pthread_cond_broadcast(&port_change);
    pthread_mutex_unlock(&port_lock);
    return PRIMARY_HANDLE;
}

uint64_t h_sceVideoOutClose(rl_orbis_call *k)
{
    pthread_mutex_lock(&subscription_lock);
    pthread_mutex_lock(&port_lock);
    if (!active_handle(k->a[0])) {
        pthread_mutex_unlock(&port_lock);
        pthread_mutex_unlock(&subscription_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutClose: invalid handle %#x", (uint32_t)k->a[0]);
    }
    port.open = false;
    if (!rl_orbis_video_cancel(port.generation)) {
        pthread_mutex_unlock(&port_lock);
        pthread_mutex_unlock(&subscription_lock);
        rl_orbis_stop("orbis-videoout", "cannot cancel display buffer references");
    }
    pthread_cond_broadcast(&port_change);
    pthread_mutex_unlock(&port_lock);
    clear_subscriptions();
    pthread_mutex_unlock(&subscription_lock);
    return 0;
}

uint64_t h_sceVideoOutSetFlipRate(rl_orbis_call *k)
{
    uint32_t handle = (uint32_t)k->a[0], rate = (uint32_t)k->a[1];
    pthread_mutex_lock(&port_lock);
    bool fresh = active_handle(handle) && !port.registered;
    bool closed = handle == PRIMARY_HANDLE && !port.open && port.generation != 0 && !port.shutdown && !port.registered;
    pthread_mutex_unlock(&port_lock);
    if (rate == 0 && (handle == UINT32_MAX || handle == 99 || closed))
        return UINT32_C(0x8029000b);
    if (fresh && (rate == UINT32_MAX || rate == 30 || rate == 60 || rate == INT32_MAX))
        return UINT32_C(0x80290001);
    if (rate <= 3 && rl_orbis_local_control("sceVideoOutSetFlipRate")) {
        pthread_mutex_lock(&port_lock);
        bool live = active_handle(k->a[0]);
        if (live)
            port.flip_rate = rate;
        pthread_mutex_unlock(&port_lock);
        if (live)
            return 0;
    }
    rl_orbis_stop_import_args(k->a, "orbis-import-abi", "sceVideoOutSetFlipRate", "unverified flip-rate behavior");
}

uint64_t h_sceVideoOutSetFlipMaster(rl_orbis_call *k)
{
    uint32_t handle = (uint32_t)k->a[0], master = (uint32_t)k->a[1];
    pthread_mutex_lock(&port_lock);
    bool fresh = active_handle(handle) && !port.registered;
    pthread_mutex_unlock(&port_lock);
    if ((fresh && master <= 1) || (handle == UINT32_MAX && master == 0))
        return UINT32_C(0x8029000b);
    rl_orbis_stop_import_args(k->a, "orbis-import-abi", "sceVideoOutSetFlipMaster", "unverified flip-master behavior");
}

uint64_t h_sceVideoOutSubmitChangeBufferAttribute2(rl_orbis_call *k)
{
    uint32_t handle = (uint32_t)k->a[0], set = (uint32_t)k->a[1];
    pthread_mutex_lock(&port_lock);
    bool fresh = active_handle(handle) && !port.registered;
    bool closed = handle == PRIMARY_HANDLE && !port.open && port.generation != 0 && !port.shutdown && !port.registered;
    pthread_mutex_unlock(&port_lock);
    if ((fresh || closed) && k->a[2] && rl_orbis_guest_accessible(k->a[2], ATTR_BYTES, RL_VM_R)) {
        if (!k->a[3]) {
            if (closed && set == 0)
                return UINT32_C(0x8029000b);
            if (fresh && (set == 0 || set == 3 || set == 4 || set == 100 || set == UINT32_MAX))
                return UINT32_C(0x8029000a);
        } else if (fresh && set == 0) {
            uint8_t option[64], zero[64] = {0};
            if (rl_orbis_guest_accessible(k->a[3], sizeof option, RL_VM_R) &&
                video_read(k->a[3], option, sizeof option) && !memcmp(option, zero, sizeof option))
                return UINT32_C(0x8029001a);
        }
    }
    rl_orbis_stop_import_args(k->a, "orbis-import-abi", "sceVideoOutSubmitChangeBufferAttribute2", "unverified buffer-attribute change");
}

uint64_t h_sceVideoOutSetBufferAttribute(rl_orbis_call *k)
{
    uint32_t pitch;
    if (!rl_orbis_import_stack_read(k, &pitch, sizeof pitch))
        rl_orbis_stop("orbis-videoout", "sceVideoOutSetBufferAttribute: unreadable pitch");
    if ((uint32_t)k->a[1] != 0x80000000u || (uint32_t)k->a[2] != 1 || (uint32_t)k->a[3])
        rl_orbis_stop("orbis-videoout", "sceVideoOutSetBufferAttribute: unsupported format, tiling or aspect ratio");
    uint8_t a[40] = { 0 };
    for (size_t i = 0; i < 5; ++i)
        set32(a + 4 * i, (uint32_t)k->a[i + 1]);
    set32(a + 20, pitch);
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof a, RL_VM_W) || !rl_orbis_write(k->a[0], a, sizeof a))
        rl_orbis_stop("orbis-videoout", "sceVideoOutSetBufferAttribute: invalid output address");
    return 0;
}

uint64_t h_sceVideoOutSetBufferAttribute2(rl_orbis_call *k)
{
    uint64_t stack[2];
    stack_pair(k, stack, "sceVideoOutSetBufferAttribute2");
    uint8_t a[ATTR_BYTES] = { 0 };
    set32(a + 4, (uint32_t)k->a[2]);
    set32(a + 12, (uint32_t)k->a[3]);
    set32(a + 16, (uint32_t)k->a[4]);
    set64(a + 24, k->a[5]);
    set64(a + 32, k->a[1]);
    set64(a + 40, stack[1]);
    set32(a + 48, (uint32_t)stack[0]);
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof a, RL_VM_W) || !video_write(k->a[0], a, sizeof a))
        rl_orbis_stop("orbis-videoout", "sceVideoOutSetBufferAttribute2: invalid output address");
    return 0;
}

static void publish_set(uint32_t first, uint32_t count, const video_buffer *buffers)
{
    rl_video_range ranges[MAX_BUFFERS];
    for (uint32_t i = 0; i < count; ++i)
        ranges[i] = (rl_video_range){ buffers[i].addr, buffers[i].bytes };
    require_mirror(rl_orbis_video_register(port.generation, first, count, ranges));
    memcpy(port.buffers + first, buffers, count * sizeof buffers[0]);
    port.registered = true;
}

static uint64_t register_set(uint64_t handle, uint32_t first, uint32_t count, const video_buffer *buffers, const char *name)
{
    pthread_mutex_lock(&port_lock);
    if (!active_handle(handle) || port.registered) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "%s: closed port or already registered set", name);
    }
    publish_set(first, count, buffers);
    pthread_mutex_unlock(&port_lock);
    return 0;
}

/** @brief Read only the common 40 bytes of OpenOrbis 0a1aaf9d _types/video.h
 * and the larger PS4 host SDK VideoOut.h attribute.
 * A8R8G8B8_SRGB (0x80000000) is BGRA in little-endian memory. */
uint64_t h_sceVideoOutRegisterBuffers(rl_orbis_call *k)
{
    uint32_t first = (uint32_t)k->a[1], count = (uint32_t)k->a[3];
    if (!count || first >= MAX_BUFFERS || count > MAX_BUFFERS - first)
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers: unsupported buffer range");
    uint8_t a[40], addresses[8 * MAX_BUFFERS];
    size_t size = count * 8u;
    if (!k->a[4] || !rl_orbis_guest_accessible(k->a[4], sizeof a, RL_VM_R) || !video_read(k->a[4], a, sizeof a) ||
        !k->a[2] || !rl_orbis_guest_accessible(k->a[2], size, RL_VM_R) || !video_read(k->a[2], addresses, size))
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers: unreadable attribute or addresses");
    uint32_t width = get32(a + 12), height = get32(a + 16), pitch = get32(a + 20);
    if (get32(a) != 0x80000000u || get32(a + 4) != 1 || get32(a + 8) || get32(a + 24) ||
        memcmp(a + 28, (uint8_t[12]){ 0 }, 12) || width != 1920 || height != 1080 || pitch < width || pitch > 2048)
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers: unsupported scanout format, layout or dimensions");
    size_t bytes = ((size_t)(height - 1) * pitch + width) * 4u;
    video_buffer buffers[MAX_BUFFERS];
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t addr = get64(addresses + 8u * i);
        if (!addr || !rl_orbis_guest_accessible(addr, bytes, RL_VM_R))
            rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers: invalid buffer %u", i);
        buffers[i] = (video_buffer){ addr, bytes, width, height, pitch };
    }
    return register_set(k->a[0], first, count, buffers, "sceVideoOutRegisterBuffers");
}

static uint64_t register_bgra_set(uint64_t handle, uint32_t set, uint32_t first, uint32_t count,
                                  const uint8_t *attr, const uint8_t *descriptors)
{
    static const uint32_t widths[] = { 3840, 2560, 1920, 1280 };
    static const uint32_t heights[] = { 2160, 1440, 1080, 720 };
    static const size_t strides[] = { 32u << 20, 16u << 20, 10u << 20, 4u << 20 };
    if (set > 3 || first != set * 5 || count != 5)
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unsupported set or buffer range");
    uint8_t expected[ATTR_BYTES] = {0};
    set32(expected + 12, widths[set]);
    set32(expected + 16, heights[set]);
    set64(expected + 32, PIXEL_BGRA8);
    if (memcmp(attr, expected, sizeof expected))
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unsupported set attributes");
    size_t stride = strides[set];
    uint64_t base = get64(descriptors);
    if (!base || (base & 0x1fffff) || base > UINT64_MAX - count * stride)
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: invalid set address");
    video_buffer buffers[5];
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *p = descriptors + i * DESC_BYTES;
        uint64_t addr = base + i * stride;
        if (get64(p) != addr || get64(p + 8) || get64(p + 16) || get64(p + 24) ||
            !rl_orbis_guest_accessible(addr, stride, RL_VM_R))
            rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: invalid set descriptor %u", i);
        buffers[i] = (video_buffer){ addr, stride, widths[set], heights[set], 0 };
    }
    pthread_mutex_lock(&port_lock);
    bool valid = active_handle(handle) && !port.shutdown && port.bgra_sets == set && port.registered == (set != 0);
    for (uint32_t i = 0; valid && i < first; ++i) {
        const video_buffer *prior = &port.buffers[i];
        valid = base >= prior->addr + prior->bytes || base + count * stride <= prior->addr;
    }
    if (!valid) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unsupported set sequence or storage");
    }
    if (set == 3) {
        pthread_mutex_unlock(&port_lock);
        return 0x80290001u;
    }
    publish_set(first, count, buffers);
    ++port.bgra_sets;
    pthread_mutex_unlock(&port_lock);
    return 0;
}

uint64_t h_sceVideoOutRegisterBuffers2(rl_orbis_call *k)
{
    uint64_t stack[2];
    stack_pair(k, stack, "sceVideoOutRegisterBuffers2");
    uint32_t set = (uint32_t)k->a[1], first = (uint32_t)k->a[2], count = (uint32_t)k->a[4];
    if ((uint32_t)stack[0] || stack[1] || !count || count > MAX_BUFFERS)
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unsupported set, buffer range, category or option");
    uint8_t a[ATTR_BYTES], d[DESC_BYTES * MAX_BUFFERS];
    size_t size = (size_t)count * DESC_BYTES;
    if (!k->a[5] || !rl_orbis_guest_accessible(k->a[5], sizeof a, RL_VM_R) || !video_read(k->a[5], a, sizeof a) ||
        !k->a[3] || !rl_orbis_guest_accessible(k->a[3], size, RL_VM_R) || !video_read(k->a[3], d, size))
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unreadable attribute or descriptors");
    uint32_t tiling = get32(a + 4), width = get32(a + 12), height = get32(a + 16);
    uint64_t format = get64(a + 32);
    if (format == PIXEL_BGRA8)
        return register_bgra_set(k->a[0], set, first, count, a, d);
    if (set || first >= MAX_BUFFERS || count > MAX_BUFFERS - first)
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unsupported set or buffer range");
    if (tiling != 0 || format != PIXEL_RGBA8 || get64(a + 24) || get64(a + 40) || get32(a + 48) ||
        get32(a + 8) || get32(a + 20))
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unsupported scanout layout %#x or format %#" PRIx64,
                      tiling, format);
    if (get32(a) || memcmp(a + 52, (uint8_t[ATTR_BYTES - 52]){ 0 }, ATTR_BYTES - 52))
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unverified RGBA attribute bytes");
    if ((width != 1920 || height != 1080) && (width != 3840 || height != 2160))
        rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: unsupported scanout size %ux%u", width, height);
    size_t words = (size_t)((height - 1) / TILE_HEIGHT) * TILE_HEIGHT * width +
                   (size_t)((width - 1) / TILE_WIDTH + 1) * TILE_WORDS;
    video_buffer buffers[MAX_BUFFERS];
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *p = d + (size_t)i * DESC_BYTES;
        uint64_t addr = get64(p);
        if (get64(p + 8) || get64(p + 16) || get64(p + 24) || !addr || !rl_orbis_guest_accessible(addr, words * 4u, RL_VM_R))
            rl_orbis_stop("orbis-videoout", "sceVideoOutRegisterBuffers2: invalid buffer descriptor %u", i);
        buffers[i] = (video_buffer){ addr, words * 4u, width, height, 0 };
    }
    return register_set(k->a[0], first, count, buffers, "sceVideoOutRegisterBuffers2");
}

static uint32_t queue_flip(uint64_t handle, uint32_t index, uint64_t marker, bool command)
{
    rl_shadow_stop(SH_FLIP);
    pthread_mutex_lock(&port_lock);
    uint64_t generation = port.generation;
    if (!active_handle(handle) || index >= MAX_BUFFERS || !port.buffers[index].addr) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "%s: closed port or unregistered buffer", command ? "AGC command-buffer flip" : "sceVideoOutSubmitFlip");
    }
    if (port.bgra_sets) {
        pthread_mutex_unlock(&port_lock);
        rl_orbis_stop("orbis-videoout", "%s: tiled BGRA scanout not verified", command ? "AGC command-buffer flip" : "sceVideoOutSubmitFlip");
    }
    if (command) {
        while (port.flip_count == MAX_FLIPS && !port.shutdown && active_handle(handle) && port.generation == generation)
            pthread_cond_wait(&port_change, &port_lock);
        if (generation <= shutdown_generation) {
            pthread_mutex_unlock(&port_lock);
            return 0;
        }
        if (!active_handle(handle) || port.generation != generation) {
            pthread_mutex_unlock(&port_lock);
            rl_orbis_stop("orbis-videoout", "AGC command-buffer flip: output closed while waiting for a free slot");
        }
    }
    if (port.flip_count == MAX_FLIPS) {
        pthread_mutex_unlock(&port_lock);
        return 0x80290012u;
    }
    uint32_t tail = (port.flip_head + port.flip_count) % MAX_FLIPS;
    require_mirror(rl_orbis_video_enqueue(generation, tail, index));
    port.flips[tail] = (video_flip){ marker, h_sceKernelReadTsc(NULL), index, port.flip_rate };
    ++port.flip_count;
    pthread_mutex_unlock(&port_lock);
    return 0;
}

bool rl_orbis_videoout_primary_open(uint64_t handle)
{
    pthread_mutex_lock(&port_lock);
    bool open = handle == PRIMARY_HANDLE && port.open && !port.shutdown;
    pthread_mutex_unlock(&port_lock);
    return open;
}

static bool buffer_busy(uint32_t index)
{
    if (port.current_index == index)
        return true;
    for (uint32_t i = 0; i < port.flip_count; ++i)
        if (port.flips[(port.flip_head + i) % MAX_FLIPS].index == index)
            return true;
    return false;
}

const char *rl_orbis_videoout_wait_buffer(uint32_t index)
{
    rl_shadow_stop(SH_WAIT);
    pthread_mutex_lock(&port_lock);
    const uint64_t generation = port.generation;
    const char *failure = NULL;
    struct timespec deadline;
    if (!port.open || port.shutdown || !port.registered || index >= MAX_BUFFERS || !port.buffers[index].addr) {
        failure = "AGC wait requires a registered buffer";
    } else if (buffer_busy(index)) {
        bool timed = false;
        rl_orbis_wait_begin("gpu-label", RL_ORBIS_PRIMARY_LABEL + 8 * index);
        do {
            if (!port.flip_count && !timed) {
                if (timespec_get(&deadline, TIME_UTC) != TIME_UTC) {
                    failure = "AGC wait clock unavailable";
                    break;
                }
                deadline.tv_sec += 3;
            }
            timed = !port.flip_count;
            int rc = timed ? pthread_cond_timedwait(&port_change, &port_lock, &deadline)
                           : pthread_cond_wait(&port_change, &port_lock);
            if (port.shutdown || !port.open || generation != port.generation)
                failure = "AGC wait interrupted by port closure";
            else if (rc == ETIMEDOUT && !port.flip_count && buffer_busy(index))
                failure = "AGC wait timed out awaiting display buffer release";
            else if (rc && rc != ETIMEDOUT)
                failure = "AGC wait failed";
        } while (!failure && buffer_busy(index));
        rl_orbis_wait_end();
    }
    pthread_mutex_unlock(&port_lock);
    return failure;
}

/** @brief The encoder advances across builders, not on submission or retirement.
 * Restrict the context suffix to the first ten measured mode-one calls. */
uint32_t rl_orbis_videoout_flip_sequence(uint64_t handle, uint32_t index)
{
    static atomic_bool logged;
    pthread_mutex_lock(&port_lock);
    uint32_t sequence = 0;
    bool assumed = false;
    if (handle == PRIMARY_HANDLE && port.open && !port.shutdown && port.registered && index < MAX_BUFFERS &&
        port.buffers[index].addr) {
        if (port.encoded_flips < 10) {
            sequence = ++port.encoded_flips;
        } else if (rl_orbis_local_control("sceAgcDcbSetFlipSequence")) {
            port.encoded_flips = 10 + ((port.encoded_flips - 9) & 255u);
            sequence = port.encoded_flips;
            assumed = true;
        }
    }
    pthread_mutex_unlock(&port_lock);
    if (assumed && !atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "sceAgcDcbSetFlipSequence: LOCAL ONLY; assumed modulo-256 context after ten mode-one flips");
    return sequence;
}

bool rl_orbis_videoout_flip_active(void)
{
    pthread_mutex_lock(&port_lock);
    bool active = port.open && !port.shutdown && (port.count || port.flip_count);
    pthread_mutex_unlock(&port_lock);
    return active;
}

uint32_t rl_orbis_videoout_command_flip(uint32_t index, uint64_t marker)
{
    return queue_flip(PRIMARY_HANDLE, index, marker, true);
}

uint64_t h_sceVideoOutSubmitFlip(rl_orbis_call *k)
{
    if ((uint32_t)k->a[2] != 1)
        rl_orbis_stop("orbis-videoout", "sceVideoOutSubmitFlip: unsupported flip mode %u", (uint32_t)k->a[2]);
    return queue_flip(k->a[0], (uint32_t)k->a[1], k->a[3], false);
}

uint64_t h_sceVideoOutGetOutputStatus(rl_orbis_call *k)
{
    pthread_mutex_lock(&port_lock);
    bool open = active_handle(k->a[0]);
    bool registered = port.registered;
    pthread_mutex_unlock(&port_lock);
    if (!open)
        return 0x8029000bu;
    uint32_t status[12] = { 2, 1, 3 };
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof status, RL_VM_W))
        return 0x80290002u;
    if (registered)
        rl_orbis_stop_import_args(k->a, "orbis-videoout", "sceVideoOutGetOutputStatus",
                                  "status after buffer registration is not implemented");
    return video_write(k->a[1], status, sizeof status) ? 0 : 0x80290002u;
}

uint64_t h_sceVideoOutGetFlipStatus(rl_orbis_call *k)
{
    uint8_t status[64] = { 0 };
    pthread_mutex_lock(&port_lock);
    if (!active_handle(k->a[0])) {
        pthread_mutex_unlock(&port_lock);
        return 0x8029000bu;
    }
    set64(status, port.count);
    set64(status + 8, port.shown_us);
    set64(status + 16, port.shown_tsc);
    set64(status + 24, port.marker);
    set64(status + 32, port.submit_tsc);
    set32(status + 52, port.flip_count);
    set32(status + 56, port.current_index);
    pthread_mutex_unlock(&port_lock);
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof status, RL_VM_W) || !video_write(k->a[1], status, sizeof status))
        return 0x80290002u;
    return 0;
}

uint64_t h_sceVideoOutWaitVblank(rl_orbis_call *k)
{
    pthread_mutex_lock(&port_lock);
    uint64_t generation = port.generation, count = port.vblank;
    while (active_handle(k->a[0]) && generation == port.generation && count == port.vblank)
        pthread_cond_wait(&port_change, &port_lock);
    bool open = active_handle(k->a[0]) && generation == port.generation;
    pthread_mutex_unlock(&port_lock);
    if (!open)
        rl_orbis_stop("orbis-videoout", "sceVideoOutWaitVblank: port is closed");
    return 0;
}

uint64_t h_sceVideoOutAddFlipEvent(rl_orbis_call *k)
{
    uint64_t queue = k->a[0];
    pthread_mutex_lock(&subscription_lock);
    pthread_mutex_lock(&port_lock);
    bool live = active_handle(k->a[1]);
    pthread_mutex_unlock(&port_lock);
    if (!live) {
        pthread_mutex_unlock(&subscription_lock);
        return 0x8029000bu;
    }
    video_subscription **slot = find_subscription(queue);
    video_subscription *fresh = *slot ? NULL : calloc(1, sizeof *fresh);
    if (!*slot && !fresh) {
        pthread_mutex_unlock(&subscription_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutAddFlipEvent: cannot allocate subscription");
    }
    int error = rl_orbis_equeue_register_flags(queue, VIDEO_FILTER, FLIP_IDENT, FLAG_CLEAR, k->a[2]);
    if (error) {
        free(fresh);
        pthread_mutex_unlock(&subscription_lock);
        rl_orbis_stop("orbis-videoout", "sceVideoOutAddFlipEvent: kernel queue error %d", error);
    }
    if (fresh) {
        fresh->queue = queue;
        *slot = fresh;
    }
    pthread_mutex_unlock(&subscription_lock);
    return 0;
}

uint64_t h_sceVideoOutDeleteFlipEvent(rl_orbis_call *k)
{
    uint64_t queue = k->a[0];
    pthread_mutex_lock(&subscription_lock);
    pthread_mutex_lock(&port_lock);
    bool live = active_handle(k->a[1]);
    pthread_mutex_unlock(&port_lock);
    if (!live) {
        pthread_mutex_unlock(&subscription_lock);
        return 0x8029000bu;
    }
    int error = rl_orbis_equeue_unregister(queue, VIDEO_FILTER, FLIP_IDENT);
    video_subscription **slot = find_subscription(queue);
    if (*slot)
        remove_subscription(slot);
    pthread_mutex_unlock(&subscription_lock);
    if (error)
        rl_orbis_stop("orbis-videoout", "sceVideoOutDeleteFlipEvent: kernel queue error %d", error);
    return 0;
}

static uint16_t get16(const uint8_t *p)
{
    uint16_t value;
    memcpy(&value, p, sizeof value);
    return value;
}

static void read_event(uint64_t addr, uint8_t event[EVENT_BYTES], const char *name)
{
    if (!addr || !rl_orbis_guest_accessible(addr, EVENT_BYTES, RL_VM_R) || !video_read(addr, event, EVENT_BYTES))
        rl_orbis_stop("orbis-videoout", "%s: unreadable event record", name);
}

uint64_t h_sceVideoOutGetEventId(rl_orbis_call *k)
{
    if (!k->a[0])
        return 0x80290002u;
    uint8_t event[EVENT_BYTES];
    read_event(k->a[0], event, "sceVideoOutGetEventId");
    if (get16(event + 8) != (uint16_t)VIDEO_FILTER)
        return 0x8029000du;
    if (get64(event) >> 48 != FLIP_EVENT)
        rl_orbis_stop("orbis-videoout", "sceVideoOutGetEventId: unsupported event identifier");
    return 0;
}

uint64_t h_sceVideoOutGetEventCount(rl_orbis_call *k)
{
    uint8_t event[EVENT_BYTES];
    read_event(k->a[0], event, "sceVideoOutGetEventCount");
    return (get64(event + 16) >> 12) & 15;
}

uint64_t h_sceVideoOutGetEventData(rl_orbis_call *k)
{
    if (!k->a[0] || !k->a[1])
        return 0x80290002u;
    uint8_t event[EVENT_BYTES];
    read_event(k->a[0], event, "sceVideoOutGetEventData");
    if (get16(event + 8) != (uint16_t)VIDEO_FILTER)
        return 0x8029000du;
    uint64_t data = get64(event + 16) >> 16;
    if ((get64(event) >> 48) == FLIP_EVENT && (data & (UINT64_C(1) << 47)))
        data |= UINT64_C(0xffff000000000000);
    uint8_t out[8];
    set64(out, data);
    if (!rl_orbis_guest_accessible(k->a[1], sizeof out, RL_VM_W) || !video_write(k->a[1], out, sizeof out))
        rl_orbis_stop("orbis-videoout", "sceVideoOutGetEventData: unwritable result");
    return 0;
}
