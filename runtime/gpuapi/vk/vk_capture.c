/**
 * @file vk_capture.c
 * @brief Debug capture of presented guest images: with RELIFT_VK_CAPTURE set
 * to <dir>[:N], every Nth vkQueuePresentKHR writes the guest swapchain image
 * as an 8-bit RGB PNG named frame-<frame number>-<guest ms>ms.png (png.h). Off by
 * default. A writer
 * thread waits for the GPU copy and writes the file, so the present that
 * takes the capture does not wait for either.
 */
#include "vkf.h"
#include "vkdev.h"
#include "hostio_win.h"
#include "png.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <relift/thread_name.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static pthread_mutex_t g_cap_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_cap_read;
static char g_cap_dir[PATH_MAX];
static uint64_t g_cap_every = 1;
static uint64_t g_cap_frame, g_cap_origin;
static bool g_cap_origin_set;
/** @brief The presents [from, to) that RELIFT_VK_CAPTURE_WINDOW=<from>-<to> limits capturing to; to is 0 without a window. */
static uint64_t g_cap_from, g_cap_to;
/**
 * @brief Whether a guest layer reports the game's scene (vkf_capture_scene_layer), and the present the window then
 * counts from: the first present after the game's scene first drew (g_scene_set once vkf_capture_scene said so). A
 * window counted from boot puts a slower load's black screen in it (a cold start stretched one by 950 presents).
 */
static bool g_scene_layer, g_scene_set, g_scene_late_said;
static uint64_t g_scene_at;

static void set_spec(const char *spec)
{
    g_cap_dir[0] = 0;
    g_cap_every = 1;
    g_cap_frame = g_cap_origin = 0;
    g_cap_origin_set = false;
    g_cap_from = g_cap_to = 0;
    g_scene_set = g_scene_late_said = false;
    g_scene_at = 0;
    const char *win = getenv("RELIFT_VK_CAPTURE_WINDOW");
    if (win && sscanf(win, "%llu-%llu", (unsigned long long *)&g_cap_from, (unsigned long long *)&g_cap_to) != 2)
        g_cap_from = g_cap_to = 0;
    if (!spec || !*spec)
        return;
    const char *colon = strrchr(spec, ':');
    size_t n = colon ? (size_t)(colon - spec) : strlen(spec);
    if (colon) {
        char *end;
        unsigned long long every = strtoull(colon + 1, &end, 10);
        if (*end || !every) {
            rl_log(RL_LOG_ERROR, "vk", "%s=%s: the part after ':' must be a frame count above 0", RL_VK_CAPTURE_ENV,
                   spec);
            return;
        }
        g_cap_every = every;
    }
    if (!n || n >= sizeof g_cap_dir)
        return;
    memcpy(g_cap_dir, spec, n);
    g_cap_dir[n] = 0;
    if (mkdir(g_cap_dir, 0777) != 0 && errno != EEXIST) {
        rl_log(RL_LOG_ERROR, "vk", "%s: cannot create %s: %s", RL_VK_CAPTURE_ENV, g_cap_dir, strerror(errno));
        g_cap_dir[0] = 0;
        return;
    }
    rl_log(RL_LOG_INFO, "vk", "capturing every %llu presented frame%s to %s", (unsigned long long)g_cap_every,
           g_cap_every == 1 ? "" : "s", g_cap_dir);
}

#define QUEUE_MAX 4u

static pthread_mutex_t g_q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_q_work = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_q_room = PTHREAD_COND_INITIALIZER;
static vkf_capture_job g_q[QUEUE_MAX];
static uint32_t g_q_head, g_q_count, g_q_busy;
static bool g_q_started;

/* Intrusive list: failure to wait can itself be due to allocation failure.
 * Detach under the lock; never run Vulkan or staging callbacks under it. */
static vkf_capture_job *pending;
static pthread_mutex_t pending_lock = PTHREAD_MUTEX_INITIALIZER;

static void defer_job(const vkf_capture_job *job)
{
    vkf_capture_job *node = job->deferred;
    if (!node)
        return; /* Swap owns a fixed slot and checks cap_busy after flush. */
    *node = *job;
    pthread_mutex_lock(&pending_lock);
    node->deferred = pending;
    pending = node;
    pthread_mutex_unlock(&pending_lock);
}

static void retry_jobs(void)
{
    pthread_mutex_lock(&pending_lock);
    vkf_capture_job *list = pending;
    pending = NULL;
    pthread_mutex_unlock(&pending_lock);
    while (list) {
        vkf_capture_job job = *list;
        job.deferred = list;
        list = list->deferred;
        if (job.poll(job.arg))
            job.done(job.arg);
        else
            defer_job(&job);
    }
}

/* Both the worker and synchronous fallback must drop a failed copy. A
 * cropped NVN surface need not own the last row's trailing stride bytes. */
static void write_job(const vkf_capture_job *job)
{
    uint8_t *copy = NULL;
    const uint8_t *px = job->px;
    size_t stride = job->stride;
    retry_jobs();
    if (job->ready && !job->ready(job->arg)) {
        defer_job(job);
        return;
    }
    if (job->shared) {
        size_t row = (size_t)job->w * 4;
        if (!row || row > stride || job->h > SIZE_MAX / row)
            goto done;
        copy = malloc(row * job->h);
        if (!copy || rl_vkdev_read_begin(NULL, NULL) != RLVK_SUCCESS)
            goto done;
        for (uint32_t y = 0; y < job->h; y++)
            memcpy(copy + y * row, px + y * stride, row);
        rl_vkdev_read_end();
        px = copy;
        stride = row;
    }
    vkf_capture_write(job->frame, job->guest_ns, job->w, job->h, px, stride, job->bgra);
done:
    free(copy);
    if (job->done)
        job->done(job->arg);
}

static void *writer_main(void *arg)
{
    rl_thread_name("relift-capture");
    (void)arg;
    pthread_mutex_lock(&g_q_lock);
    for (;;) {
        while (!g_q_count)
            pthread_cond_wait(&g_q_work, &g_q_lock);
        vkf_capture_job j = g_q[g_q_head];
        g_q_head = (g_q_head + 1) % QUEUE_MAX;
        g_q_count--;
        g_q_busy++;
        pthread_mutex_unlock(&g_q_lock);
        write_job(&j);
        pthread_mutex_lock(&g_q_lock);
        g_q_busy--;
        pthread_cond_broadcast(&g_q_room);
    }
    return NULL;
}

void vkf_capture_queue(const vkf_capture_job *job)
{
    pthread_mutex_lock(&g_q_lock);
    if (!g_q_started) {
        pthread_t t;
        g_q_started = pthread_create(&t, NULL, writer_main, NULL) == 0;
        if (g_q_started)
            pthread_detach(t);
    }
    if (!g_q_started) {
        pthread_mutex_unlock(&g_q_lock);
        write_job(job);
        return;
    }
    while (g_q_count == QUEUE_MAX)
        pthread_cond_wait(&g_q_room, &g_q_lock);
    g_q[(g_q_head + g_q_count) % QUEUE_MAX] = *job;
    g_q_count++;
    pthread_cond_signal(&g_q_work);
    pthread_mutex_unlock(&g_q_lock);
}

void vkf_capture_flush(void)
{
    pthread_mutex_lock(&g_q_lock);
    while (g_q_count || g_q_busy)
        pthread_cond_wait(&g_q_room, &g_q_lock);
    pthread_mutex_unlock(&g_q_lock);
    retry_jobs();
}

void rl_vk_capture(const char *spec)
{
    vkf_capture_flush();
    pthread_mutex_lock(&g_cap_lock);
    set_spec(spec);
    g_scene_layer = false;
    g_cap_read = true;
    pthread_mutex_unlock(&g_cap_lock);
}

static bool capture_due(uint64_t *frame, uint64_t *elapsed)
{
    pthread_mutex_lock(&g_cap_lock);
    if (!g_cap_read) {
        set_spec(getenv(RL_VK_CAPTURE_ENV));
        g_cap_read = true;
    }
    uint64_t f = g_cap_frame++;
    bool due;
    if (!g_cap_to)
        due = g_cap_dir[0] && f % g_cap_every == 0;
    else if (!g_scene_layer)
        due = g_cap_dir[0] && f >= g_cap_from && f < g_cap_to;
    else
        due = g_cap_dir[0] && g_scene_set && f >= g_scene_at + g_cap_from && f < g_scene_at + g_cap_to;
    if (g_cap_dir[0] && g_cap_to && g_scene_layer && !g_scene_set && f == g_cap_to && !g_scene_late_said) {
        g_scene_late_said = true;
        rl_log(RL_LOG_WARN, "vk",
               "capture window %llu-%llu: the game's scene has not drawn by present %llu; the window counts from the "
               "first present after it does",
               (unsigned long long)g_cap_from, (unsigned long long)g_cap_to, (unsigned long long)f);
    }
    if (elapsed && g_cap_dir[0] && (due || !g_cap_origin_set)) {
        uint64_t now = rl_clock_ns();
        if (!g_cap_origin_set) {
            g_cap_origin = now;
            g_cap_origin_set = true;
        }
        *elapsed = now < g_cap_origin ? 0 : now - g_cap_origin;
    }
    pthread_mutex_unlock(&g_cap_lock);
    *frame = f;
    return due;
}

bool vkf_capture_due(uint64_t *frame)
{
    return capture_due(frame, NULL);
}

bool vkf_capture_due_guest(uint64_t *frame, uint64_t *elapsed)
{
    return capture_due(frame, elapsed);
}

void vkf_capture_scene_layer(void)
{
    pthread_mutex_lock(&g_cap_lock);
    g_scene_layer = true;
    pthread_mutex_unlock(&g_cap_lock);
}

void vkf_capture_scene(void)
{
    pthread_mutex_lock(&g_cap_lock);
    if (!g_cap_read) {
        set_spec(getenv(RL_VK_CAPTURE_ENV));
        g_cap_read = true;
    }
    if (g_scene_layer && !g_scene_set) {
        g_scene_set = true;
        g_scene_at = g_cap_frame;
        if (g_cap_dir[0] && g_cap_to)
            rl_log(RL_LOG_INFO, "vk",
                   "capture window %llu-%llu counts from present %llu, the first after the game's scene drew: presents "
                   "%llu to %llu",
                   (unsigned long long)g_cap_from, (unsigned long long)g_cap_to, (unsigned long long)g_scene_at,
                   (unsigned long long)(g_scene_at + g_cap_from), (unsigned long long)(g_scene_at + g_cap_to - 1));
    }
    pthread_mutex_unlock(&g_cap_lock);
}

bool vkf_capture_write_stop(uint64_t frame, uint32_t image, uint32_t w, uint32_t h, const uint8_t *px, size_t stride)
{
    char path[PATH_MAX + 80];
    pthread_mutex_lock(&g_cap_lock);
    int n = g_cap_dir[0] ? snprintf(path, sizeof path, "%s/stop-%06llu-image%02u-%ux%u.png", g_cap_dir,
                                    (unsigned long long)frame, image, w, h)
                         : 0;
    pthread_mutex_unlock(&g_cap_lock);
    if (n <= 0 || (size_t)n >= sizeof path)
        return false;
    bool ok = rl_png_write_rgb(path, w, h, px, stride, false);
    if (!ok)
        rl_log(RL_LOG_ERROR, "vk", "capture: cannot write %s", path);
    return ok;
}

bool vkf_capture_write(uint64_t frame, uint64_t guest_ns, uint32_t w, uint32_t h, const uint8_t *px, size_t stride,
                       bool bgra)
{
    char path[PATH_MAX + 64];
    pthread_mutex_lock(&g_cap_lock);
    snprintf(path, sizeof path, "%s/frame-%06llu-%08llums.png", g_cap_dir, (unsigned long long)frame,
             (unsigned long long)(guest_ns / 1000000u));
    pthread_mutex_unlock(&g_cap_lock);
    bool ok = rl_png_write_rgb(path, w, h, px, stride, bgra);
    if (!ok)
        rl_log(RL_LOG_ERROR, "vk", "capture: cannot write %s", path);
    return ok;
}
