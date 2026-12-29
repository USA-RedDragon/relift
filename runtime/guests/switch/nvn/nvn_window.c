#include "nvn_memory.h"
/**
 * @file nvn_window.c
 * @brief NVN2 windows: the game's set of textures it renders into and
 * presents, handed out in turn by AcquireTexture.
 */
#include "nvn_priv.h"
#include "nvn_async.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief Most textures an NVN window holds. */
#define WINDOW_TEXTURES 4u

typedef struct nvn_window {
    nvn_obj o;
    uint64_t textures[WINDOW_TEXTURES];
    uint32_t n, active, next, interval;
    int32_t crop[4];
    uint64_t presents;
    /** @brief RELIFT_NVN_PRESENT_LOG: the index the last acquire gave. */
    int32_t acquired;
    /** @brief The builder's native window (nvnWindowBuilderSetNativeWindow). */
    uint64_t native;
    _Atomic uint32_t presenting, deferred;
} nvn_window;

#ifdef RL_CHECKS
bool nvn_window_make_for_test(uint64_t window, uint64_t texture)
{
    nvn_window *w = (nvn_window *)nvn_obj_new(window, NVN_WINDOW, sizeof *w);
    if (!w)
        return false;
    w->textures[0] = texture;
    w->n = w->active = 1;
    w->acquired = -1;
    return nvn_obj_publish((nvn_obj *)w) != NULL;
}
#endif

/**
 * @brief nvnWindowInitialize(NVNwindow *, const NVNwindowBuilder *): NVNboolean. A driver without
 * nvnWindowBuilderGetNumActiveTextures (older NVN1 SDKs) has every texture active.
 */
uint64_t nvnh_nvnWindowInitialize(rl_ctx *c, const uint8_t *mem)
{
    uint64_t win = c->x[0], builder = c->x[1], n = 0, active = 0, interval = 0, native = 0;
    int rc = nvn_driver_call(c, mem, "nvnWindowBuilderGetNumTextures", &builder, 1, &n);
    uint64_t active_fn = 0;
    if (rc == RL_OK)
        rc = nvn_driver_lookup(c, mem, "nvnWindowBuilderGetNumActiveTextures", &active_fn);
    if (rc == RL_OK && active_fn)
        rc = nvn_guest_call(c, mem, active_fn, &builder, 1, &active);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnWindowBuilderGetPresentInterval", &builder, 1, &interval);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnWindowBuilderGetNativeWindow", &builder, 1, &native);
    if (rc != RL_OK)
        return (uint64_t)rc;
    if (n == 0 || n > WINDOW_TEXTURES)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnWindowInitialize with %llu textures", (unsigned long long)n);
    uint64_t textures[WINDOW_TEXTURES];
    for (uint64_t i = 0; i < n; i++) {
        uint64_t args[2] = { builder, i };
        rc = nvn_driver_call(c, mem, "nvnWindowBuilderGetTexture", args, 2, &textures[i]);
        if (rc != RL_OK)
            return (uint64_t)rc;
    }
    nvn_window *w = (nvn_window *)nvn_obj_new(win, NVN_WINDOW, sizeof *w);
    if (w) {
        memcpy(w->textures, textures, sizeof textures);
        w->n = (uint32_t)n;
        w->active = active && active <= n ? (uint32_t)active : (uint32_t)n;
        w->interval = (uint32_t)interval;
        w->native = native;
        w->acquired = -1;
    }
    w = (nvn_window *)nvn_obj_publish((nvn_obj *)w);
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "nvnWindowInitialize(0x%llx): %llu textures, %llu active, interval %llu",
               (unsigned long long)win, (unsigned long long)n, (unsigned long long)active,
               (unsigned long long)interval);
    c->x[0] = w != NULL;
    return nvn_ret(c);
}

/** @brief nvnWindowFinalize(NVNwindow *). */
uint64_t nvnh_nvnWindowFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_obj_free(nvn_obj_get(c->x[0], NVN_WINDOW));
    return nvn_ret(c);
}

static uint64_t latest_parked_present(uint64_t texture);
static bool present_parked(uint64_t present);

typedef struct acquire_probe {
    uint32_t textures;
    uint64_t texture, present;
    bool selected, parked;
} acquire_probe;

static void acquire_wait_run(void *arg)
{
    acquire_probe *p = arg;
    if (!p->selected) {
        p->present = latest_parked_present(p->texture);
        p->selected = true;
    }
    p->parked = present_parked(p->present);
    if (!p->parked)
        nvn_pace_acquire(p->textures);
}

static bool acquire_wait(uint32_t textures, uint64_t texture)
{
    acquire_probe p = { .textures = textures, .texture = texture };
    uint64_t exits = nvn_vk_replay_exit_epoch();
    if (nvn_async_enabled() && !nvn_async_on_worker()) {
        uint64_t since = 0, jobs = 0, submits = 0, signals = 0;
        bool warned = false;
        while (nvn_vk_replay_exit_epoch() == exits && !nvn_vk_lost_text() &&
               nvn_async_post_wait(p.parked ? "nvnWindowAcquireDeferred" : "nvnWindowAcquireTexture", acquire_wait_run, &p)) {
            if (!p.parked)
                return true;
            uint64_t now = rl_clock_ns(), progress = nvn_async_guest_progress();
            uint64_t vk = nvn_vk_submitted(), cpu = nvn_event_cpu_signals();
            if (!since || progress != jobs || vk != submits || cpu != signals) {
                since = now;
                jobs = progress;
                submits = vk;
                signals = cpu;
            } else if (!warned && now - since >= 5000000000ull) {
                rl_log(RL_LOG_WARN, "nvn", "nvnWindowAcquireTexture: texture 0x%llx is waiting for a deferred present",
                       (unsigned long long)texture);
                warned = true;
            }
            nvn_core_leave();
            nanosleep(&(const struct timespec){ .tv_nsec = 1000000 }, NULL);
            nvn_core_return();
        }
        if (p.parked || nvn_vk_lost_text() || nvn_vk_replay_exit_epoch() != exits)
            return false;
        nvn_async_drain();
    }
    nvn_pace_acquire(textures);
    return true;
}

typedef struct acquire_job {
    uint32_t textures;
    uint64_t texture, present;
    nvn_obj *sync;
    struct acquire_job *next;
} acquire_job;

static acquire_job *late_acquires;

static void acquire_sync_complete(acquire_job *job)
{
    if (!nvn_pace_copy(job->textures, job->texture)) {
        nvn_pace_acquire(job->textures);
        nvn_pace_settle_now();
    }
    /* The texture is available now. Do not attach unrelated outstanding batches to its signal. */
    nvn_sync_acquire_end(job->sync, true);
    free(job);
}

static void acquire_sync_run(void *arg)
{
    acquire_job *job = arg;
    job->present = latest_parked_present(job->texture);
    if (!job->present) {
        acquire_sync_complete(job);
        return;
    }
    nvn_sync_acquire_defer(job->sync);
    acquire_job **link = &late_acquires;
    while (*link)
        link = &(*link)->next;
    *link = job;
}

void nvn_window_acquire_sync(uint32_t textures, uint64_t sync, uint64_t texture)
{
    if (sync && nvn_render_thread_on() && nvn_rt_ahead_on()) {
        acquire_job *job = malloc(sizeof *job);
        if (job) {
            *job = (acquire_job){ .textures = textures, .sync = nvn_sync_acquire_begin(sync), .texture = texture };
            if (nvn_async_post_acquire(acquire_sync_run, job))
                return;
            nvn_sync_acquire_end(job->sync, false);
            free(job);
        }
    }
    if (acquire_wait(textures, texture))
        nvn_sync_signal(sync);
}

static nvn_window *win_of(rl_ctx *c, uint64_t a, const char *proc)
{
    nvn_window *w = (nvn_window *)nvn_obj_get(a, NVN_WINDOW);
    if (!w)
        rl_guest_fatal(c, "nvn", "%s on 0x%llx, not a window", proc, (unsigned long long)a);
    return w;
}

/** @brief NVNwindowAcquireTextureResult values. */
enum { ACQUIRE_SUCCESS = 0, ACQUIRE_NATIVE_ERROR = 1 };

/** @brief nvnWindowAcquireTexture(NVNwindow *, NVNsync *, int *index): NVNwindowAcquireTextureResult. */
uint64_t nvnh_nvnWindowAcquireTexture(rl_ctx *c, const uint8_t *mem)
{
    nvn_window *w = win_of(c, c->x[0], "nvnWindowAcquireTexture");
    if (!w)
        return RL_PENDING;
    nvn_evlog("AcquireTexture", c->x[1]);
    nvn_window_acquire_sync(w->active, c->x[1], w->textures[w->next]);
    nvn_evlog("AcquireTexture returned", c->x[1]);
    nvn_st32(nvn_guest(mem), c->x[2], w->next);
    w->acquired = (int32_t)w->next;
    w->next = (w->next + 1) % w->active;
    c->x[0] = ACQUIRE_SUCCESS;
    return nvn_ret(c);
}

/**
 * @brief nvnQueueAcquireTexture(NVNqueue *, NVNwindow *, int *index):
 * NVNqueueAcquireTextureResult, the NVN1 form of nvnWindowAcquireTexture
 * whose wait for the texture goes into the queue; the texture is free at
 * once here, as for nvnWindowAcquireTexture.
 */
uint64_t nvnh_nvnQueueAcquireTexture(rl_ctx *c, const uint8_t *mem)
{
    nvn_window *w = win_of(c, c->x[1], "nvnQueueAcquireTexture");
    if (!w)
        return RL_PENDING;
    if (!acquire_wait(w->active, w->textures[w->next]))
        return (uint64_t)rl_pend_exit_thread(c);
    nvn_st32(nvn_guest(mem), c->x[2], w->next);
    w->acquired = (int32_t)w->next;
    w->next = (w->next + 1) % w->active;
    c->x[0] = ACQUIRE_SUCCESS;
    return nvn_ret(c);
}

/** @brief nvnWindowSetPresentInterval(NVNwindow *, int). */
uint64_t nvnh_nvnWindowSetPresentInterval(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_window *w = win_of(c, c->x[0], "nvnWindowSetPresentInterval");
    if (!w)
        return RL_PENDING;
    if (w->interval != (uint32_t)c->x[1])
        rl_log(RL_LOG_INFO, "nvn", "window 0x%llx present interval %u -> %u at present %llu",
               (unsigned long long)w->o.addr, w->interval, (uint32_t)c->x[1], (unsigned long long)w->presents);
    w->interval = (uint32_t)c->x[1];
    return nvn_ret(c);
}

/** @brief nvnWindowGetPresentInterval(const NVNwindow *): int. */
uint64_t nvnh_nvnWindowGetPresentInterval(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_window *w = win_of(c, c->x[0], "nvnWindowGetPresentInterval");
    if (!w)
        return RL_PENDING;
    c->x[0] = w->interval;
    return nvn_ret(c);
}

/**
 * @brief nvnWindowGetNativeWindow(const NVNwindow *): the native window of the builder the window was initialized
 * from. The driver returns the word its own nvnWindowInitialize copies from the builder (a one-load getter in every
 * NVN1 and NVN2 driver read); the layer's initialization does not write the driver's window object, so it keeps the
 * value in its record of the window.
 */
uint64_t nvnh_nvnWindowGetNativeWindow(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_window *w = win_of(c, c->x[0], "nvnWindowGetNativeWindow");
    if (!w)
        return RL_PENDING;
    c->x[0] = w->native;
    return nvn_ret(c);
}

/** @brief nvnWindowGetNumTextures(const NVNwindow *): int. */
uint64_t nvnh_nvnWindowGetNumTextures(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_window *w = win_of(c, c->x[0], "nvnWindowGetNumTextures");
    if (!w)
        return RL_PENDING;
    c->x[0] = w->n;
    return nvn_ret(c);
}

/** @brief nvnWindowGetNumActiveTextures(const NVNwindow *): int. */
uint64_t nvnh_nvnWindowGetNumActiveTextures(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_window *w = win_of(c, c->x[0], "nvnWindowGetNumActiveTextures");
    if (!w)
        return RL_PENDING;
    c->x[0] = w->active;
    return nvn_ret(c);
}

/** @brief nvnWindowSetNumActiveTextures(NVNwindow *, int). */
uint64_t nvnh_nvnWindowSetNumActiveTextures(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_window *w = win_of(c, c->x[0], "nvnWindowSetNumActiveTextures");
    if (!w)
        return RL_PENDING;
    uint32_t n = (uint32_t)c->x[1];
    w->active = n && n <= w->n ? n : w->n;
    w->next %= w->active;
    return nvn_ret(c);
}

/** @brief nvnWindowSetCrop(NVNwindow *, int x, int y, int w, int h). */
uint64_t nvnh_nvnWindowSetCrop(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_window *w = win_of(c, c->x[0], "nvnWindowSetCrop");
    if (!w)
        return RL_PENDING;
    for (unsigned i = 0; i < 4; i++)
        w->crop[i] = (int32_t)c->x[1 + i];
    return nvn_ret(c);
}

/** @brief nvnWindowGetCrop(const NVNwindow *, NVNrectangle *). */
uint64_t nvnh_nvnWindowGetCrop(rl_ctx *c, const uint8_t *mem)
{
    nvn_window *w = win_of(c, c->x[0], "nvnWindowGetCrop");
    if (!w)
        return RL_PENDING;
    nvn_copy(nvn_guest(mem), c->x[1], w->crop, sizeof w->crop);
    return nvn_ret(c);
}

bool nvn_crop_rect(const int32_t crop[4], uint32_t width, uint32_t height, uint32_t out[4])
{
    if (crop[2] == 0 || crop[3] == 0) {
        out[0] = out[1] = 0;
        out[2] = width;
        out[3] = height;
        return width && height;
    }
    int64_t x0 = crop[0] < 0 ? 0 : crop[0], y0 = crop[1] < 0 ? 0 : crop[1];
    int64_t x1 = (int64_t)crop[0] + crop[2], y1 = (int64_t)crop[1] + crop[3];
    x1 = x1 > (int64_t)width ? (int64_t)width : x1;
    y1 = y1 > (int64_t)height ? (int64_t)height : y1;
    if (x1 <= x0 || y1 <= y0)
        return false;
    out[0] = (uint32_t)x0;
    out[1] = (uint32_t)y0;
    out[2] = (uint32_t)(x1 - x0);
    out[3] = (uint32_t)(y1 - y0);
    return true;
}

/**
 * @brief nvnQueuePresentTexture(NVNqueue *, NVNwindow *, int index): shows
 * the window's crop rectangle of the texture, as the console's display does
 * (a game may render a 1920x1080 picture into larger window textures).
 */
/** @brief A present queued for the replay worker, behind the sets submitted before it. */
typedef struct async_present {
    rl_ctx *c;
    const uint8_t *mem;
    uint64_t queue, texture, id;
    nvn_window *window;
    int32_t crop[4];
    uint32_t interval;
    struct nvn_sched_run *barrier;
    struct async_present *next;
} async_present;

static async_present *late_presents;
static uint64_t last_parked_present;

bool nvn_window_parked_present_pending(void) { return late_presents != NULL; }

static uint64_t latest_parked_present(uint64_t texture)
{
    uint64_t id = 0;
    for (const async_present *a = late_presents; a; a = a->next)
        if (a->texture == texture)
            id = a->id;
    return id;
}

static bool present_parked(uint64_t present)
{
    if (present)
        for (const async_present *a = late_presents; a; a = a->next)
            if (a->id == present)
                return true;
    return false;
}

static void async_present_finish(async_present *a, int rc)
{
    rc = nvn_vk_present_frame(a->c, a->mem, a->texture, a->crop, a->interval, a->barrier, rc);
    if (rc != RL_OK)
        rl_log(RL_LOG_ERROR, "nvn", "a present run on the worker returned %d", rc);
    bool released = false;
    acquire_job **link = &late_acquires;
    while (*link) {
        acquire_job *job = *link;
        if (job->present != a->id) {
            link = &job->next;
            continue;
        }
        *link = job->next;
        if (rc != RL_OK) {
            nvn_sync_acquire_end(job->sync, false);
            free(job);
        } else {
            acquire_sync_complete(job);
            released = true;
        }
    }
    if (released)
        nvn_vk_submit_parked(a->c, a->mem);
    bool stopped = a->c->pend.kind == RL_PEND_EXIT_PROCESS;
    uint32_t code = a->c->pend.code;
    atomic_fetch_sub(&a->window->presenting, 1);
    nvn_obj_release(&a->window->o);
    free(a->c);
    free(a);
    if (stopped)
        rl_process_exit(code);
}

void nvn_window_pump_presents(void)
{
    async_present **link = &late_presents;
    while (*link) {
        async_present *a = *link;
        bool ready = false;
        bool alive = nvn_obj_serial(a->window->o.addr, NVN_WINDOW) == a->window->o.serial;
        int rc = alive ? nvn_vk_present_ready(a->c, a->mem, a->barrier, &ready) : RL_PENDING;
        if (rc == RL_OK && !ready) {
            link = &a->next;
            continue;
        }
        *link = a->next;
        atomic_fetch_sub(&a->window->deferred, 1);
        async_present_finish(a, rc);
    }
}

static void async_present_run(void *arg)
{
    async_present *a = arg;
    int rc = nvn_vk_present_barrier(a->c, a->queue, &a->barrier);
    if (rc != RL_OK || !a->barrier) {
        async_present_finish(a, rc);
        return;
    }
    async_present **link = &late_presents;
    while (*link)
        link = &(*link)->next;
    a->id = ++last_parked_present;
    a->next = NULL;
    *link = a;
    atomic_fetch_add(&a->window->deferred, 1);
}

bool nvn_window_present_item(nvn_async_fn run, void *arg, uint64_t *texture)
{
    if (run != async_present_run || !arg)
        return false;
    *texture = ((const async_present *)arg)->texture;
    return true;
}

static bool present_reserve(rl_ctx *c, nvn_window *w)
{
    uint64_t started = 0, exits = 0, jobs = 0;
    bool warned = false;
    for (;;) {
        uint32_t n = atomic_load(&w->presenting);
        bool room = n < w->n || !atomic_load(&w->deferred);
        if (room && atomic_compare_exchange_weak(&w->presenting, &n, n + 1))
            return true;
        if (room)
            continue;
        uint64_t now = rl_clock_ns(), progress = nvn_async_guest_progress();
        if (!started) {
            exits = nvn_vk_replay_exit_epoch();
            started = now;
            jobs = progress;
        }
        if (c->pend.kind || nvn_vk_replay_exit_epoch() != exits ||
            nvn_obj_serial(w->o.addr, NVN_WINDOW) != w->o.serial)
            return false;
        if (progress != jobs) {
            started = now;
            jobs = progress;
        }
        if (!warned && now - started >= 5000000000ull) {
            rl_log(RL_LOG_WARN, "nvn", "nvnQueuePresentTexture: window 0x%llx is waiting for a pending frame",
                   (unsigned long long)w->o.addr);
            warned = true;
        }
        nvn_core_leave();
        nanosleep(&(const struct timespec){ .tv_nsec = 1000000 }, NULL);
        nvn_core_return();
    }
}

static bool present_posted(rl_ctx *c, const uint8_t *mem, uint64_t queue, uint64_t texture, nvn_window *w)
{
    if (!nvn_async_enabled())
        return false;
    async_present *a = malloc(sizeof *a);
    if (!a)
        return false;
    a->c = nvn_async_snapshot(c);
    a->mem = mem;
    a->queue = queue;
    a->texture = texture;
    a->id = 0;
    a->window = w;
    memcpy(a->crop, w->crop, sizeof a->crop);
    a->interval = w->interval;
    bool reserved = a->c && present_reserve(c, w);
    if (reserved && nvn_async_post_at("nvnQueuePresentTexture", async_present_run, a))
        return true;
    if (reserved)
        atomic_fetch_sub(&w->presenting, 1);
    else if (a->c)
        rl_pend_exit_thread(c);
    free(a->c);
    free(a);
    return false;
}

uint64_t nvnh_nvnQueuePresentTexture(rl_ctx *c, const uint8_t *mem)
{
    nvn_window *w = (nvn_window *)nvn_obj_acquire(c->x[1], NVN_WINDOW);
    if (!w)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnQueuePresentTexture on 0x%llx, not a window",
                                       (unsigned long long)c->x[1]);
    uint32_t idx = (uint32_t)c->x[2];
    if (idx >= w->n) {
        uint32_t n = w->n;
        nvn_obj_release(&w->o);
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnQueuePresentTexture of texture %u of %u", idx, n);
    }
    nvn_evlog("PresentTexture", c->x[2]);
    nvn_why_present();
    nvn_vk_present_note(w->presents, idx, w->acquired, w->textures[idx]);
    nvn_obj *retained = nvn_obj_acquire(w->o.addr, NVN_WINDOW);
    bool posted = retained == &w->o && present_posted(c, mem, c->x[0], w->textures[idx], w);
    int rc = RL_OK;
    if (!posted) {
        nvn_obj_release(retained);
        if (c->pend.kind)
            rc = RL_PENDING;
        else {
            nvn_async_drain();
            rc = nvn_present(c, mem, c->x[0], w->textures[idx], w->crop, w->interval);
        }
    }
    if (rc != RL_OK) {
        nvn_obj_release(&w->o);
        return (uint64_t)rc;
    }
    if (w->presents++ == 0)
        rl_log(RL_LOG_INFO, "nvn", "first present: window 0x%llx texture %u (0x%llx), %u textures, %u active, interval %u",
               (unsigned long long)w->o.addr, idx, (unsigned long long)w->textures[idx], w->n, w->active, w->interval);
    nvn_obj_release(&w->o);
    return nvn_ret(c);
}
