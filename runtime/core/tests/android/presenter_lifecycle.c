#include "../../present.c"

#include <assert.h>
#include <semaphore.h>
#include <unistd.h>

enum { ACQUIRE, COPY, PACING, CLOSE };
static int mode;
static rl_present *active;
static unsigned acquires, copies;
static uint64_t acquire_timeout, copy_timeout, slept;
static rlvk_handle acquire_sem, acquire_fence;
static atomic_bool gpu_done, premature;
static sem_t waiting, destroyed;

static void stop_surface(void)
{
    pthread_mutex_lock(&active->lock);
    active->surface_ok = false;
    pthread_mutex_unlock(&active->lock);
}

static rlvk_result acquire(rlvk_handle dev, rlvk_handle sc, uint64_t timeout, rlvk_handle sem,
                           rlvk_handle fence, uint32_t *index)
{
    (void)dev; (void)sc; (void)index;
    acquires++;
    acquire_timeout = timeout;
    acquire_sem = sem;
    acquire_fence = fence;
    stop_surface();
    return mode == ACQUIRE ? RLVK_TIMEOUT : RLVK_ERROR_OUT_OF_DATE_KHR;
}

static rlvk_result copy(rlvk_handle dev, const void *info, uint64_t timeout)
{
    (void)dev; (void)info;
    copies++;
    copy_timeout = timeout;
    stop_surface();
    return RLVK_TIMEOUT;
}

static rlvk_result fence(rlvk_handle dev, uint32_t n, const rlvk_handle *fences, uint32_t all,
                        uint64_t timeout)
{
    (void)dev; (void)n; (void)fences; (void)all; (void)timeout;
    if (mode != CLOSE || atomic_load(&gpu_done))
        return RLVK_SUCCESS;
    sem_post(&waiting);
    return RLVK_TIMEOUT;
}

static rlvk_result reset(rlvk_handle dev, uint32_t n, const rlvk_handle *fences)
{
    (void)dev; (void)n; (void)fences;
    return RLVK_SUCCESS;
}

static rlvk_result device_idle(rlvk_handle dev)
{
    (void)dev;
    if (!atomic_load(&gpu_done))
        atomic_store(&premature, true);
    return RLVK_SUCCESS;
}

static void destroy_swapchain(rlvk_handle dev, rlvk_handle handle, const void *alloc)
{
    (void)dev; (void)handle; (void)alloc;
}

static void destroy_surface(rlvk_handle dev, rlvk_handle handle, const void *alloc)
{
    if (mode == CLOSE && !atomic_load(&gpu_done))
        atomic_store(&premature, true);
    destroy_swapchain(dev, handle, alloc);
}

static void destroy_fence(rlvk_handle dev, rlvk_handle handle, const void *alloc)
{
    if (!atomic_load(&gpu_done))
        atomic_store(&premature, true);
    destroy_swapchain(dev, handle, alloc);
}

static void destroy_pool(rlvk_handle dev, rlvk_handle handle, const void *alloc)
{
    if (!atomic_load(&gpu_done))
        atomic_store(&premature, true);
    destroy_swapchain(dev, handle, alloc);
    sem_post(&destroyed);
}

void __wrap_rl_sleep_ns(uint64_t delay);
void __wrap_rl_sleep_ns(uint64_t delay)
{
    if (mode == PACING) {
        slept += delay;
        stop_surface();
    }
}

static const rlvk_dev device = {
    .vkAcquireNextImageKHR = acquire,
    .checked_WaitForFences = fence,
    .checked_WaitSemaphores = copy,
    .vkResetFences = reset,
    .checked_DeviceWaitIdle = device_idle,
    .vkDestroySwapchainKHR = destroy_swapchain,
    .vkDestroySurfaceKHR = destroy_surface,
    .vkDestroyFence = destroy_fence,
    .vkDestroySemaphore = destroy_swapchain,
    .vkDestroyCommandPool = destroy_pool,
};

int main(int argc, char **argv)
{
    assert(argc == 2);
    mode = !strcmp(argv[1], "acquire") ? ACQUIRE : !strcmp(argv[1], "copy") ? COPY :
           !strcmp(argv[1], "pacing") ? PACING : CLOSE;
    alarm(4);
    rl_window window = { 0 };
    rl_present *p = calloc(1, sizeof *p);
    assert(p);
    active = p;
    p->win = &window;
    p->d = &device;
    p->surface_ok = true;
    p->surface = 1;
    p->swapchain = 2;
    p->fence = 3;
    p->acquired = 4;
    p->work_w = p->work_h = 16;
    p->cur_slot = p->next_slot = p->prev_slot = -1;
    p->fg_show = -1;
    assert(pthread_mutex_init(&p->lock, NULL) == 0);
    assert(pthread_cond_init(&p->cond, NULL) == 0);
    if (mode == ACQUIRE) {
        assert(!draw(p, false, true, NULL));
        assert(acquires == 1 && acquire_timeout > 0 && acquire_timeout <= 10000000);
        assert(!acquire_sem && acquire_fence);
    } else if (mode == COPY) {
        p->cur_slot = 0;
        p->slots[0].wait_sem = 8;
        p->slots[0].wait_cpu = true;
        assert(!draw(p, false, true, NULL));
        assert(copies == 1 && copy_timeout > 0 && copy_timeout <= 10000000 && !acquires);
        assert(p->slots[0].wait_sem == 8);
    } else if (mode == PACING) {
        p->last_queued_ns = (int64_t)rl_clock_ns();
        p->fg_spacing = 2000000000ll;
        assert(!pace_pair(p));
        assert(slept > 0 && slept <= 10000000);
    } else {
        assert(sem_init(&waiting, 0, 0) == 0 && sem_init(&destroyed, 0, 0) == 0);
        p->pool = 5;
        p->holds = true;
        assert(pthread_create(&p->thread, NULL, thread_main, p) == 0);
        p->thread_started = true;
        rl_present_close(p);
        assert(!atomic_load(&premature));
        assert(sem_wait(&waiting) == 0);
        assert(sem_trywait(&destroyed) == -1 && errno == EAGAIN);
        atomic_store(&gpu_done, true);
        assert(sem_wait(&destroyed) == 0);
        assert(!atomic_load(&premature));
        return 0;
    }
    pthread_cond_destroy(&p->cond);
    pthread_mutex_destroy(&p->lock);
    free(p);
    return 0;
}
