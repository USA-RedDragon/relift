#undef poll
#undef eventfd_write
typedef struct sdl_win { rl_window head; struct sdl_win *next; } sdl_win;
typedef struct { int type; } SDL_Event;
enum { SDL_EVENT_WILL_ENTER_BACKGROUND = 1, SDL_EVENT_DID_ENTER_FOREGROUND,
       SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED, SDL_EVENT_DISPLAY_ORIENTATION, SDL_EVENT_DISPLAY_REMOVED };
static void pixel_size(sdl_win *w) {}
static void lifecycle(const SDL_Event *e);
static sem_t waiting, applied, applying, publishing, published_state;
static SDL_Event change;
static void *publish_state(void *arg) {
    assert(!sem_wait(&applying));
    sem_post(&publishing);
    lifecycle(&change);
    sem_post(&published_state);
    return NULL;
}
static ASurfaceTransaction frames[16];
static int count, longest, interrupts, display = -1;
static bool missing, fence, reuse, gpu;
static int copies, timeouts;
static sem_t deliver, next_copy;

static _Thread_local int delivering;
static int publish_event(int fd, eventfd_t value) {
    int rc = eventfd_write(fd, value);
    if (delivering == 1) assert(!sem_wait(&next_copy));
    return rc;
}
static atomic_int published;
static void *binder(void *arg) {
    for (int i = 1; i <= 8; ++i) {
        assert(!sem_wait(&deliver));
        delivering = i;
        frames[i].callback(frames[i].ctx, NULL);
        atomic_store(&published, i);
    }
    return NULL;
}
static ASurfaceControl control;
static ASurfaceControl *open_control(rl_window *w) { return &control; }
static void target(ASurfaceTransaction *t, int64_t id) {}
static void pump(void) {
    int64_t now = rl_clock_ns();
    timeline.tick = 8333333;
    timeline.count = 2;
    timeline.expected = now + 12000000;
    timeline.latch = now + 7000000;
    timeline.pending = false;
    for (int i = 0; i < 2; ++i)
        timeline.slots[i] = (rl_fg_target){now + i, timeline.expected + i * timeline.tick,
                                           now + 7000000 + i * timeline.tick};
}
uint64_t rl_clock_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ull + t.tv_nsec;
}
void rl_sleep_ns(uint64_t ns) { usleep(ns / 1000); }

rlvk_result rl_vkdev_result(rlvk_result result) { return result; }
void rl_vkacct_tick(int from) {}
int rl_perf_enabled;
void rl_perf_present_(int from) {}
static int present_fd(void) {
    return fence && display < 0 ? (display = eventfd(0, EFD_NONBLOCK)) : -1;
}
static void apply(ASurfaceTransaction *t) {
    if (!t->buffer) return;
    assert(t->requested_hz == (gpu ? 120.0f : 30.0f));
    assert(t->transform == (gpu ? ANATIVEWINDOW_TRANSFORM_ROTATE_270 : 0));
    assert(t->opaque == gpu);
    if (change.type) {
        sem_post(&applying);
        assert(!sem_wait(&publishing));
        struct timespec until;
        deadline(&until, 30);
        assert(sem_timedwait(&published_state, &until) == -1 && errno == ETIMEDOUT);
    }
    frames[++count] = *t;
    *t = (ASurfaceTransaction){0};
    if (reuse) {
        if (count > 2) assert(frames[count].ctx != frames[count - 2].ctx);
        if (count >= 2) sem_post(&deliver);
        if (count == 8) sem_post(&deliver);
    } else if (fence || (missing && count != 2)) {
        frames[count].callback(frames[count].ctx, NULL);
    }
    sem_post(&applied);
}
static int wait_fd(struct pollfd *fd, nfds_t n, int ms) {
    if (ms) {
        if (ms > longest) longest = ms;
        sem_post(&waiting);
        if (missing && count == 3 && interrupts++ < 15) {
            usleep(4000);
            errno = EINTR;
            return -1;
        }
    }
    return poll(fd, n, ms);
}
static void destroy(rlvk_handle d, rlvk_handle h, const void *a) {}
static rlvk_result reset(rlvk_handle d, rlvk_flags f) { return 0; }
static rlvk_result reset_fences(rlvk_handle d, uint32_t n, const rlvk_handle *f) { return 0; }
static rlvk_result fallback_acquire(rlvk_handle d, rlvk_handle sc, uint64_t wait, rlvk_handle sem,
                                    rlvk_handle fence_handle, uint32_t *index)
{
    assert(!sem && fence_handle && wait && wait <= WAIT_SLICE_NS);
    ++copies;
    return RLVK_ERROR_OUT_OF_DATE_KHR;
}
static rlvk_result submit(rlvk_handle q, uint32_t n, const rlvk_submit_info *s, rlvk_handle f) {
    ++copies;
    assert(!s->signalSemaphoreCount);
    if (reuse && count == 2) sem_post(&next_copy);
    return 0;
}
static rlvk_result wait_copy(rlvk_handle d, uint32_t n, const rlvk_handle *f, uint32_t all, uint64_t ns) {
    if (gpu && copies && timeouts < 25) {
        assert(ns && ns <= 10000000);
        rl_sleep_ns(ns);
        ++timeouts;
        return RLVK_TIMEOUT;
    }
    return 0;
}
static void post(AChoreographer *c, AChoreographer_vsyncCallback fn, void *arg) { pump(); }
static size_t preferred(const AChoreographerFrameCallbackData *data) { return 0; }
static int64_t display_time(const AChoreographerFrameCallbackData *data, size_t i) { return 0; }
static _Thread_local bool presenting;
void rl_place_role_enter(rl_place_role role)
{
    assert(role == RL_PLACE_PRESENT && !presenting);
    presenting = true;
}
void rl_place_role_leave(void)
{
    assert(presenting);
    presenting = false;
}
static void *worker(void *arg) {
    timeline.preferred = preferred;
    timeline.post = post;
    timeline.display = timeline.deadline = display_time;
    timeline.initialized = true;
    timeline.target = target;
    pump();
    return thread_main(arg);
}
static void check_vote(rl_window *win, uint32_t hz) {
    assert(hz == (gpu ? 120u : 30u));
}
static rl_window_backend host = {.create_layer = open_control, .source_rate = check_vote};
static sdl_win window = {.head = {.b = &host}};
static sdl_win *g_wins = &window;
static rl_present *start(void) {
    static rlvk_dev dev = {.hardware_buffers = true, .checked_QueueSubmit = submit, .checked_WaitForFences = wait_copy,
        .vkResetCommandBuffer = reset, .vkResetFences = reset_fences, .vkDestroySurfaceKHR = destroy,
        .vkDestroySwapchainKHR = destroy, .vkDestroySemaphore = destroy, .vkDestroyCommandPool = destroy,
        .vkDestroyFence = destroy, .vkDestroyImage = destroy};
    rl_present *p = calloc(1, sizeof *p);
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->cond, NULL);
    p->d = &dev;
    p->win = &window.head;
    p->pool = p->fence = p->acquired = p->surface = p->swapchain = 1;
    p->sc_format = RLVK_FORMAT_R8G8B8A8_UNORM;
    p->sc_transform = RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    p->source_hint = 30;
    rl_present_source_rate(p, 30);
    p->next_slot = p->prev_slot = p->cur_slot = -1;
    p->surface_ok = true;
    p->next_w = p->next_h = 16;

    portrait_supported = gpu;
    p->sc_w = 1920;
    p->sc_h = 1080;
    p->made_current = RLVK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    assert(layer_open(p));
    AHardwareBuffer_Desc desc = layer_desc(p);
    assert(p->output_turn == (gpu ? 1 : 0));
    assert(desc.width == (gpu ? 1080 : 1920));
    assert(desc.height == (gpu ? 1920 : 1080));
    static AHardwareBuffer buffers[4];
    for (int i = 0; i < 4; ++i) {
        layer_image *b = calloc(1, sizeof *b);
        b->release = -1;
        b->ahb = &buffers[i];
        b->image = (VkImage)(uintptr_t)(i + 1);
        b->next = p->layer->pool;
        p->layer->pool = b;
    }
    p->thread_started = true;
    assert(!pthread_create(&p->thread, NULL, worker, p));
    return p;
}
static void send_frame(rl_present *p) {
    pthread_mutex_lock(&p->lock);
    p->next_ready_ns = rl_clock_ns();
    p->fresh = true;
    pthread_cond_signal(&p->cond);
    pthread_mutex_unlock(&p->lock);
    assert(!sem_wait(&applied));
}
static rlvk_image_memory_barrier observed;
static void observe_barrier(rlvk_handle cmd, rlvk_flags src, rlvk_flags dst, rlvk_flags flags,
                            uint32_t n, const rlvk_memory_barrier *memory, uint32_t k, const void *buffers,
                            uint32_t count_images, const void *images)
{
    assert(count_images == 1);
    observed = *(const rlvk_image_memory_barrier *)images;
}
static void check_foreign(void)
{
    rlvk_dev dev = { .vkCmdPipelineBarrier = observe_barrier, .family = 5 };
    rl_present p = { .d = &dev, .layer_image = 9 };
    layout(&p, 9, RLVK_IMAGE_LAYOUT_UNDEFINED, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0, 0, 0);
    assert(observed.srcQueueFamilyIndex == VK_QUEUE_FAMILY_FOREIGN_EXT && observed.dstQueueFamilyIndex == 5);
    layout(&p, 9, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0, 0, 0);
    assert(observed.srcQueueFamilyIndex == 5 && observed.dstQueueFamilyIndex == VK_QUEUE_FAMILY_FOREIGN_EXT);
    assert(observed.newLayout == RLVK_IMAGE_LAYOUT_GENERAL);
    layout(&p, 8, RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, RLVK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0, 0, 0);
    assert(observed.srcQueueFamilyIndex == RLVK_QUEUE_FAMILY_IGNORED && observed.dstQueueFamilyIndex == RLVK_QUEUE_FAMILY_IGNORED);
    assert(observed.newLayout == RLVK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}
int main(int argc, char **argv) {
    if (!strcmp(argv[1], "busy") || !strcmp(argv[1], "ready")) {
        check_slots(!strcmp(argv[1], "ready"));
        return 0;
    }
    if (!strcmp(argv[1], "foreign")) {
        check_foreign();
        return 0;
    }
    if (!strcmp(argv[1], "wsi")) {
        rlvk_dev dev = { .vkAcquireNextImageKHR = fallback_acquire, .vkResetFences = reset_fences,
                         .checked_WaitForFences = wait_copy };
        rl_present p = { .win = &window.head, .d = &dev, .surface_ok = true, .source_hint = 30,
                         .work_w = 16, .work_h = 16, .surface = 1, .swapchain = 2, .acquired = 3,
                         .cur_slot = -1, .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER,
                         .sc_format = RLVK_FORMAT_R8G8B8A8_UNORM, .sc_transform = RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR };
        assert(!draw(&p, false, true, NULL));
        assert(copies == 1 && !p.layer && p.stale);
        return 0;
    }
    gpu = !strcmp(argv[1], "gpu");
    missing = !strcmp(argv[1], "missing");
    fence = !strcmp(argv[1], "fence");
    reuse = !strcmp(argv[1], "reuse");
    pthread_t callback;
    sem_init(&deliver, 0, 0);
    sem_init(&next_copy, 0, 0);
    if (reuse) assert(!pthread_create(&callback, NULL, binder, NULL));
    sem_init(&waiting, 0, 0);
    sem_init(&applied, 0, 0);
    if (!strcmp(argv[1], "pause")) change.type = SDL_EVENT_WILL_ENTER_BACKGROUND;
    if (!strcmp(argv[1], "generation")) change.type = SDL_EVENT_DISPLAY_ORIENTATION;
    if (!strcmp(argv[1], "removed")) change.type = SDL_EVENT_DISPLAY_REMOVED;
    if (change.type) {
        sem_init(&applying, 0, 0);
        sem_init(&publishing, 0, 0);
        sem_init(&published_state, 0, 0);
        assert(!pthread_create(&callback, NULL, publish_state, NULL));
    }
    rl_present_companion(true);
    if (gpu) rl_present_companion(true);
    rl_present_companion(false);
    rl_present *p = start();
    send_frame(p);
    if (change.type) {
        assert(!pthread_join(callback, NULL));
        rl_present_close(p);
        assert(count == 1 && window.head.generation == 1);
        assert(window.head.background == (change.type == SDL_EVENT_WILL_ENTER_BACKGROUND));
        return 0;
    }
    if (gpu) {
        rl_present_close(p);
        assert(timeouts == 25 && copies == 1 && count == 1 && frames[1].buffer);
        return 0;
    }
    usleep(34000);
    uint64_t began = rl_clock_ns();
    send_frame(p);
    if (reuse || missing || fence) {
        for (int i = 3; i <= 8; ++i) {
            usleep(34000);
            send_frame(p);
            if (i == (missing ? 4 : 3) && !reuse) {
                assert(rl_clock_ns() - began < 300000000);
                if (missing) {
                    assert(frames[4].buffer != frames[1].buffer);
                    frames[2].callback(frames[2].ctx, NULL);
                }
            }
        }
        if (reuse) {
            assert(!pthread_join(callback, NULL));
            assert(atomic_load(&published) == 8);
        }
        rl_present_close(p);
        assert(!pending_receipts && count == 8);
        if (fence) assert(fcntl(display, F_GETFD) < 0 && errno == EBADF);
        return 0;
    }
    assert(!sem_wait(&waiting));
    uint64_t start_ns = rl_clock_ns();
    if (!strcmp(argv[1], "surface")) rl_present_surface(p, false);
    rl_present_close(p);
    assert(rl_clock_ns() - start_ns < 100000000 && longest <= 5);
    assert(!pending_receipts);
}
