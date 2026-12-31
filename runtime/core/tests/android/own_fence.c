#include "framegen.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include "vkacct_native.h"

typedef int ASurfaceControl, ASurfaceTransactionStats;
typedef struct AHardwareBuffer { int seq; } AHardwareBuffer;
typedef struct {
    int seq;
    int64_t token;
    void (*callback)(void *, ASurfaceTransactionStats *);
    void *ctx;
} ASurfaceTransaction;
static ASurfaceTransaction tx, submitted[8];
static int applied, copied, callbacks, before_apply, live, creates, fail_copy;
static bool reverse, stall, early, late, unsignaled;
static int display_fd = -1;
static bool expire, skip, lose, pause_setup, destroy_setup;
static uint64_t *generation;
static bool *background, *surface_ok, *quit;
static bool shutdown_gpu, lost_gpu, stuck, slow_gpu;
static int freed;
static void free_image(uintptr_t dev, uintptr_t img, void *alloc) { freed++; }
static int64_t now_ns, gpu_ready, admission;
static int waits, fence_wakes, receipt_wakes;
static void complete(int i);
static ASurfaceControl control;
static ASurfaceControl *open_control(void *win) { return &control; }
static void ASurfaceControl_release(ASurfaceControl *c) { assert(c == &control); live--; }
static ASurfaceTransaction *ASurfaceTransaction_create(void) { creates++; return &tx; }
static void ASurfaceTransaction_setBuffer(ASurfaceTransaction *t, ASurfaceControl *c, AHardwareBuffer *b, int fd) {
    assert(fd == -1 && b->seq <= copied);
    t->seq = b->seq;
}
static void target(ASurfaceTransaction *t, int64_t id) {
    t->token = id;
    if (expire && id == 4) now_ns += 1000000;
    if (pause_setup) *background = true;
    if (destroy_setup) *surface_ok = false;
}
static void ASurfaceTransaction_setOnComplete(ASurfaceTransaction *t, void *ctx,
                                             void (*fn)(void *, ASurfaceTransactionStats *)) {
    t->callback = fn;
    t->ctx = ctx;
}
static void ASurfaceTransaction_apply(ASurfaceTransaction *t) {
    if (!t->seq) return;
    assert(t->seq == applied + 1 && copied == t->seq);
    assert(t->token == 4 * t->seq + (expire || skip));
    assert(!*background && *surface_ok && !*generation);
    if (early && t->seq > 1)
        assert(now_ns == (gpu_ready > admission ? gpu_ready : admission));
    submitted[++applied] = *t;
    *t = (ASurfaceTransaction){0};

    if (reverse && applied == 2) complete(2);
}
static void *deliver(void *arg) {
    int i = *(int *)arg;
    assert(submitted[i].callback);
    submitted[i].callback(submitted[i].ctx, &i);
    submitted[i].callback = NULL;
    return NULL;
}
static void complete(int i) {
    pthread_t binder;
    assert(!pthread_create(&binder, NULL, deliver, &i));
    assert(!pthread_join(binder, NULL));
    callbacks++;
}

static int wait_fd(struct pollfd *fd, nfds_t n, int timeout) {
    if (timeout && !poll(fd, n, 0)) {
        receipt_wakes++;
        if (stall || fd->fd == display_fd) {
            now_ns += timeout * 1000000ll;
            return 0;
        }
        if (reverse && applied == 2) complete(1);
        else {
            if (applied == callbacks + 1) before_apply++;
            complete(callbacks + 1);
        }
    }
    return poll(fd, n, 0);
}
static void recover_timeline(int64_t delta);
static int wait_copy(int dev, int count, int *fence, int all, uint64_t timeout) {
    assert(*fence == copied + 1 && applied == copied);
    waits++;
    if (shutdown_gpu || lost_gpu || stuck || slow_gpu) {
        assert(timeout > 0 && timeout <= 10000000);
        assert(waits < 100);
        now_ns += timeout;
        if (shutdown_gpu) *quit = true;
        if (lost_gpu) *surface_ok = false;
        if (stuck && waits == 26) {
            recover_timeline(waits * 5000000ll);
        } else if (!slow_gpu || waits < 3) return 2;
    }
    if (fail_copy) return VK_ERROR_DEVICE_LOST;
    if (gpu_ready > now_ns) {
        now_ns = gpu_ready;
        fence_wakes++;
    }
    copied++;
    return 0;
}
#define poll wait_fd
#define ASurfaceTransactionStats_getPresentFenceFd(s) (unsignaled ? (display_fd = eventfd(0, EFD_NONBLOCK)) : -1)
#define ASurfaceTransactionStats_getPreviousReleaseFenceFd(s,c) eventfd(*(s), EFD_NONBLOCK)
#define ASurfaceTransaction_setVisibility(...) ((void)0)
#define ASurfaceTransaction_setFrameRate(...) ((void)0)
#define ASurfaceTransaction_reparent(...) ((void)0)
#define ASurfaceTransaction_delete(t) (*(t) = (ASurfaceTransaction){0})
#define AHardwareBuffer_release(...) ((void)0)
#define AHardwareBuffer_allocate(...) (-1)
#define AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM 1
#define AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT 1
#define AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE 2
#define AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY 4
typedef struct { int width, height, layers, format, usage; } AHardwareBuffer_Desc;
#define rl_log(...) ((void)0)
#define IDLE_WAIT_MS 1
#define ALooper_pollOnce(timeout, ...) poll_timeline(timeout)
typedef struct {
    uintptr_t device;
    int (*checked_WaitForFences)(int, int, int *, int, uint64_t);
    rlvk_proc (*vkGetDeviceProcAddr)(rlvk_handle, const char *);
    void (*vkDestroyImage)(uintptr_t, uintptr_t, void *);
    void (*vkFreeMemory)(uintptr_t, uintptr_t, void *);
} rlvk_dev;
typedef struct { ASurfaceControl *(*create_layer)(void *); } backend;
typedef struct { backend *b; bool background; uint64_t generation; } window;
typedef window rl_window;
typedef struct {
    struct android_layer *layer;
    struct layer_image *pending_image;
    uint64_t gen_seen;
    bool surface_ok, quit;
    pthread_mutex_t lock;
    rlvk_dev *d;
    window *win;
    int source_hint, sc_w, sc_h, fence, source_last, layer_image, output_turn;
} rl_present;
static struct {
    int64_t tick;
    rl_fg_target slots[7];
    int count, pending;
    void (*target)(ASurfaceTransaction *, int64_t);
} timeline = { .tick = 8333333, .count = 7, .target = target };
static void recover_timeline(int64_t delta) {
    for (int k = 0; k < 7; ++k) {
        timeline.slots[k].expected += delta;
        timeline.slots[k].deadline += delta;
    }
}
static int sleeps, pumps, polls, requests;
static bool retry;

uint64_t rl_clock_ns(void) { return now_ns; }
static void poll_timeline(int timeout) {
    if (timeout) {
        assert(timeline.pending && retry);
        pumps++;
        now_ns += timeline.tick;
        timeline.count = 7;
    } else {
        polls++;
    }
    timeline.pending = false;
}
static void sample_timeline(void) {
    poll_timeline(0);
    if (!timeline.pending) {
        requests++;
        timeline.pending = true;
    }
}
static void rl_sleep_ns(uint64_t duration) {
    assert(early);
    now_ns += duration;
    assert(now_ns == timeline.slots[3].deadline - timeline.tick);
    if (lose) ++*generation;
    sleeps++;
}
static void rl_present_window_wake(rl_window *win);
#include "present_android.h"

static unsigned window_wakes;
static rl_window wake_window;
static uint64_t wake_generation;
static bool wake_background;

static void rl_present_window_wake(rl_window *win) {
    assert(!pthread_mutex_trylock(&window_lock));
    window_wakes++;
    assert(win == &wake_window);
    wake_generation = win->generation;
    wake_background = win->background;
    assert(!pthread_mutex_unlock(&window_lock));
}

static void check_window_wakes(void) {
    rl_present_window_changed(&wake_window, 1);
    assert(window_wakes == 1 && wake_generation == 1 && wake_background);
    rl_present_window_changed(&wake_window, -1);
    assert(window_wakes == 2 && wake_generation == 2 && wake_background);
    rl_present_window_changed(&wake_window, 0);
    assert(window_wakes == 3 && wake_generation == 3 && !wake_background);
    rl_present_window_changed(&wake_window, -1);
    assert(window_wakes == 4 && wake_generation == 4 && !wake_background);
}

static int probes;
static rlvk_proc probe(rlvk_handle dev, const char *name) {
    probes++;
    return NULL;
}

int main(int argc, char **argv) {
    check_window_wakes();
    shutdown_gpu = argc > 1 && argv[1][0] == 'q';
    lost_gpu = argc > 1 && argv[1][0] == 'f';
    stuck = argc > 1 && argv[1][0] == 't';
    slow_gpu = argc > 1 && argv[1][0] == 'w';
    expire = argc > 1 && argv[1][0] == 'x';
    skip = argc > 1 && argv[1][0] == 'k';
    lose = argc > 1 && argv[1][0] == 'g';
    pause_setup = argc > 1 && argv[1][0] == 'a';
    destroy_setup = argc > 1 && argv[1][0] == 'd';
    retry = argc > 1 && argv[1][0] == 'p';
    reverse = argc > 1 && argv[1][0] == 'r';
    late = argc > 1 && argv[1][0] == 'l';
    early = lose || late || (argc > 1 && argv[1][0] == 'e');
    unsignaled = argc > 1 && argv[1][0] == 'u';
    stall = argc > 1 && argv[1][0] == 's';
    rlvk_dev dev = { .checked_WaitForFences = wait_copy };
    backend host = { open_control };
    window win = { &host };
    rl_present p = { .d = &dev, .win = &win, .source_hint = 30 };
    p.surface_ok = true;
    assert(!pthread_mutex_init(&p.lock, NULL));
    generation = &win.generation;
    background = &win.background;
    surface_ok = &p.surface_ok;
    quit = &p.quit;
    live = 1;
    assert(layer_open(&p));
    if (argc > 1 && argv[1][0] == 'b') {
        dev.vkGetDeviceProcAddr = probe;
        for (int j = 0; j < 4; j++) {
            layer_image *img = calloc(1, sizeof *img);
            img->release = eventfd(0, EFD_NONBLOCK);
            img->next = p.layer->pool;
            p.layer->pool = img;
        }
        assert(!layer_acquire(&p) && !probes);
        layer_image *ready = p.layer->pool->next;
        assert(!eventfd_write(ready->release, 1));
        assert(layer_acquire(&p) == ready && ready->release == -1 && !probes);
        layer_drop(&p);
        return 0;
    }
    AHardwareBuffer ahb[7];
    layer_image b[7];
    for (int i = 1; i <= 6; i++) {
        ahb[i].seq = i;
        b[i] = (layer_image){ .ahb = &ahb[i], .release = -1 };
        for (int j = 0; j < 7; j++) {
            int id = 4 * i - 3 + j;
            timeline.slots[j] = (rl_fg_target){id, timeline.tick * id, timeline.tick * (id - 2)};
        }

        timeline.pending = true;
        if (retry && i == 1) timeline.count = 0;
        now_ns = timeline.slots[3].deadline - (early && i > 1 ? 3 * timeline.tick : 1000000);
        if (retry && i == 1) now_ns -= timeline.tick;
        if (slow_gpu) now_ns -= 3 * 5000000;
        if (skip || (expire && i > 1)) now_ns += timeline.tick;
        admission = timeline.slots[3].deadline - timeline.tick;
        gpu_ready = early && i > 1 ? admission + (late ? 1000000 : -1000000) : now_ns;
        int before = sleeps + pumps + fence_wakes;
        p.fence = i;
        fail_copy = (i == 6);
        layer_image *candidate = &b[i];
        if (shutdown_gpu || lost_gpu || stuck) {
            dev.vkDestroyImage = free_image;
            candidate = p.layer->pool = malloc(sizeof *candidate);
            *candidate = b[i];
            candidate->image = (VkImage)(uintptr_t)1;
        }
        layer_result result = layer_submit(&p, candidate, 0);
        bool ok = result != LAYER_FAILED;
        if (stuck) {
            assert(ok && waits == 26 && applied == 1 && !freed && !p.pending_image);
            layer_drop(&p);
            assert(!live && freed == 1);
            return 0;
        }
        if (shutdown_gpu || lost_gpu) {
            assert(!ok && !applied && !callbacks);
            assert(waits == 1);
            layer_drop(&p);
            assert(!live && !freed && p.pending_image == candidate);
            shutdown_gpu = lost_gpu = stuck = false;
            assert(layer_collect_copy(&p, 0) && freed == 1 && !p.pending_image);
            return 0;
        }
        if (slow_gpu) {
            assert(ok && applied == 1 && waits == 3);
            layer_drop(&p);
            return 0;
        }
        if (pause_setup || destroy_setup || (lose && i == 2)) {
            assert(!ok && applied == i - 1);
            layer_drop(&p);
            assert(!live && applied == i - 1);
            return 0;
        }
        assert(waits == i);
        if (!fail_copy && (requests != (retry ? 1 : 0) || polls < i || pumps != (retry ? 1 : 0))) {
            fprintf(stderr, "FAIL frame %d: %d speculative requests, %d polls and %d pumps\n",
                    i, requests, polls, pumps);
            return 1;
        }
        if (early && i > 1 && !fail_copy) {
            int wakes = sleeps + pumps + fence_wakes - before;
            if (wakes != 1 + late || receipt_wakes != i - 1) {
                fprintf(stderr, "FAIL frame %d: %d admission wakes (%d expected), %d receipt wakes\n",
                        i, wakes, 1 + late, receipt_wakes);
                return 1;
            }
        }
        if (early && pumps) {
            fprintf(stderr, "FAIL: %d extra Choreographer wakes before frame %d's admission window\n", pumps, i);
            return 1;
        }
        if (argc > 1 && argv[1][0] == 'c' && i == 2) {
            int index = i;
            pthread_t binder;
            assert(!pthread_create(&binder, NULL, deliver, &index));
            layer_drop(&p);
            assert(!pthread_join(binder, NULL));
            assert(!live && !pending_receipts);
            return 0;
        }
        if ((stall || unsignaled) && i == 2) {
            assert(result == LAYER_RETIRED && applied == 2 && callbacks == unsignaled);
            assert(!p.layer->submitted && p.layer->current == &b[i]);
            if (unsignaled) assert(fcntl(display_fd, F_GETFD) == -1 && errno == EBADF);
            layer_drop(&p);
            assert(!live && !pending_receipts);
            complete(2);
            if (stall) complete(1);
            return 0;
        }
        assert(ok == !fail_copy && applied == i - fail_copy);
        if (i == 2 && before_apply) {
            fprintf(stderr, "FAIL: presenter waited for callback 1 before applying ready frame 2\n");
            return 1;
        }
        assert(!before_apply && creates == 1);
        assert(applied - callbacks <= 1);
        if (!fail_copy && i >= 3) {
            eventfd_t value;
            assert(!eventfd_read(b[i-2].release, &value) && value == i-1);
            close(b[i-2].release);
        }
    }
    layer_drop(&p);
    assert(!live);
    complete(5);
    assert(!live && callbacks == 5);
    if (early) {
        assert(sleeps == 5 && !pumps && fence_wakes == (late ? 4 : 0));
        puts("PASS: one admission wake plus a fence wake only for a late copy");
    }
    if (reverse) puts("PASS: delivery of callback 2 before 1");
    puts("PASS: own fence, ordered tokens, delayed callbacks, release attribution, failed copy, drop");
}