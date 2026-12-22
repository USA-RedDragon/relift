#include "../../present.c"

#include <assert.h>
#include <unistd.h>

static unsigned probes, submits, acquired, freed, idle_calls, release_waits, fence_count;
static bool fenced, outstanding[MAX_IMAGES];
static rlvk_result result;

static rlvk_result capabilities(rlvk_handle d, rlvk_handle h, rlvk_surface_capabilities *caps)
{
    (void)d; (void)h;
    *caps = (rlvk_surface_capabilities){.currentExtent = {32, 32}, .minImageCount = 1,
        .supportedTransforms = 1, .supportedCompositeAlpha = 1, .supportedUsageFlags = RLVK_IMAGE_USAGE_TRANSFER_DST_BIT};
    return 0;
}

static rlvk_result formats(rlvk_handle d, rlvk_handle h, uint32_t *n, rlvk_surface_format *out)
{
    (void)d; (void)h;
    *n = 1;
    *out = (rlvk_surface_format){.format = RLVK_FORMAT_R8G8B8A8_UNORM};
    return 0;
}

static rlvk_result modes(rlvk_handle d, rlvk_handle h, uint32_t *n, int32_t *out)
{
    (void)d; (void)h;
    *n = 1;
    *out = RLVK_PRESENT_MODE_FIFO_KHR;
    return 0;
}

static rlvk_result create_swap(rlvk_handle d, const rlvk_swapchain_create_info *ci, const void *a, rlvk_handle *out)
{
    (void)d; (void)a;
    assert(ci->oldSwapchain == 2 && ci->surface == 1);
    *out = 64;
    return 0;
}

static rlvk_result images(rlvk_handle d, rlvk_handle h, uint32_t *n, rlvk_handle *out)
{
    (void)d; (void)h;
    *n = 1;
    *out = 62;
    return 0;
}

static rlvk_result create_sem(rlvk_handle d, const rlvk_semaphore_create_info *ci, const void *a, rlvk_handle *out)
{
    (void)d; (void)ci; (void)a;
    *out = 63;
    return 0;
}

static rlvk_result timeline(rlvk_handle d, const void *info, uint64_t timeout)
{
    (void)d; (void)info;
    assert(!timeout);
    return ++probes >= 3 ? RLVK_SUCCESS : RLVK_TIMEOUT;
}

static rlvk_result acquire(rlvk_handle d, rlvk_handle sc, uint64_t ns, rlvk_handle sem, rlvk_handle fence, uint32_t *index)
{
    (void)d; (void)sc; (void)ns;
    assert(!sem && fence == 4);
    *index = 0;
    return RLVK_SUCCESS;
}

static rlvk_result wait(rlvk_handle d, uint32_t n, const rlvk_handle *f, uint32_t all, uint64_t ns)
{
    (void)d;
    assert(ns <= 10000000 && all);
    for (unsigned i = 0; i < n; ++i) {
        if (f[i] == 4)
            acquired++;
        if (f[i] >= 100) {
            assert(outstanding[f[i] - 100]);
            if (!release_waits++)
                return RLVK_TIMEOUT;
            outstanding[f[i] - 100] = false;
        }
    }
    return RLVK_SUCCESS;
}

static rlvk_result reset(rlvk_handle d, uint32_t n, const rlvk_handle *f)
{
    (void)d;
    assert(n == 1 && (*f < 100 || !outstanding[*f - 100]));
    return RLVK_SUCCESS;
}

static rlvk_result create(rlvk_handle d, const rlvk_fence_create_info *fi, const void *a, rlvk_handle *out)
{
    (void)d; (void)fi; (void)a;
    assert(fence_count < MAX_IMAGES);
    *out = 100 + fence_count++;
    return RLVK_SUCCESS;
}

static rlvk_result submit(rlvk_handle q, uint32_t n, const rlvk_submit_info *s, rlvk_handle f)
{
    (void)q; (void)f;
    assert(n == 1 && s->signalSemaphoreCount == 1 && *s->pSignalSemaphores == 5);
    assert(acquired == ++submits);
    return RLVK_SUCCESS;
}

static rlvk_result queue_present(rlvk_handle q, const rlvk_present_info *pi)
{
    (void)q;
    assert(pi->waitSemaphoreCount == 1 && *pi->pWaitSemaphores == 5);
    if (fenced) {
        struct receipt { int32_t type; const void *next; uint32_t n; const rlvk_handle *f; } r;
        assert(pi->pNext);
        memcpy(&r, pi->pNext, sizeof r);
        assert(r.type == 1000275001 && r.n == 1 && *r.f >= 100 && *r.f < 100 + MAX_IMAGES);
        assert(!outstanding[*r.f - 100]);
        outstanding[*r.f - 100] = true;
    }
    return result;
}

static void destroy(rlvk_handle d, rlvk_handle h, const void *a)
{
    (void)d; (void)a;
    for (unsigned i = 0; i < fence_count; ++i)
        assert(!outstanding[i]);
    if (h == 1 || h == 2 || h == 5)
        freed++;
}

static rlvk_result device_idle(rlvk_handle d)
{
    (void)d;
    idle_calls++; return RLVK_SUCCESS;
}

static rlvk_result begin(rlvk_handle c, const rlvk_command_buffer_begin_info *b)
{
    (void)c; (void)b;
    return RLVK_SUCCESS;
}

static rlvk_result end(rlvk_handle c)
{
    (void)c;
    return RLVK_SUCCESS;
}

static rlvk_result reset_cmd(rlvk_handle c, rlvk_flags f)
{
    (void)c; (void)f;
    return RLVK_SUCCESS;
}

static void barrier(rlvk_handle c, rlvk_flags a, rlvk_flags b, rlvk_flags f, uint32_t n, const rlvk_memory_barrier *m,
                    uint32_t k, const void *x, uint32_t l, const void *y)
{
    (void)c; (void)a; (void)b; (void)f; (void)n; (void)m; (void)k; (void)x; (void)l; (void)y;
}

static void clear(rlvk_handle c, rlvk_handle h, int32_t l, const rlvk_clear_color *v, uint32_t n,
                  const rlvk_image_subresource_range *r)
{
    (void)c; (void)h; (void)l; (void)v; (void)n; (void)r;
}

static void blit_image(rlvk_handle c, rlvk_handle s, int32_t a, rlvk_handle d, int32_t b, uint32_t n,
                       const rlvk_image_blit *r, int32_t f)
{
    (void)c; (void)s; (void)a; (void)d; (void)b; (void)n; (void)r; (void)f;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    alarm(4);
    fenced = !strcmp(argv[1], "fenced");
    rlvk_dev d = { .checked_WaitSemaphores = timeline, .checked_WaitForFences = wait, .vkResetFences = reset,
        .vkGetPhysicalDeviceSurfaceCapabilitiesKHR = capabilities, .vkGetPhysicalDeviceSurfaceFormatsKHR = formats,
        .vkGetPhysicalDeviceSurfacePresentModesKHR = modes, .vkCreateSwapchainKHR = create_swap,
        .vkGetSwapchainImagesKHR = images, .vkCreateSemaphore = create_sem,
        .vkCreateFence = create, .vkDestroyFence = destroy, .vkAcquireNextImageKHR = acquire,
        .vkQueuePresentKHR = queue_present, .checked_QueueSubmit = submit, .checked_DeviceWaitIdle = device_idle,
        .vkDestroySwapchainKHR = destroy, .vkDestroySemaphore = destroy, .vkDestroySurfaceKHR = destroy,
        .vkBeginCommandBuffer = begin, .vkEndCommandBuffer = end, .vkResetCommandBuffer = reset_cmd,
        .vkCmdPipelineBarrier = barrier, .vkCmdClearColorImage = clear, .vkCmdBlitImage = blit_image };
    d.present_fences = fenced;
    rl_window window = { 0 };
    rl_present p = { .win = &window, .d = &d, .surface_ok = true, .surface = 1, .swapchain = 2, .fence = 3,
        .acquired = 4, .nimages = 1, .done = { 5 }, .images = { 6 }, .work_w = 16, .work_h = 16, .work_sw = 16,
        .work_sh = 16, .sc_w = 16, .sc_h = 16, .post_failed = true, .fg_show = -1, .next_slot = -1, .prev_slot = -1,
        .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };
    p.slots[0].im = (image){ .image = 8, .w = 16, .h = 16, .format = source_format(&p) };
    if (!strcmp(argv[1], "mailbox")) {
        rl_present_slot first = { .index = 0 }, second = { .index = 1 }, ready;
        for (unsigned i = 0; i < SLOTS; i++)
            p.slots[i].state = SLOT_FILLING;
        rl_present_slot_end_after(&p, &first, 16, 16, 7, 1, false);
        rl_present_slot_end(&p, &second, 16, 16);
        bool busy;
        assert(!rl_present_slot_try_begin(&p, 16, 16, &ready, &busy) && busy);
        assert(rl_present_slot_begin(&p, 16, 16, &ready));
        assert(ready.index == 0 && probes == 3);
        return 0;
    }
    unsigned frames = fenced ? MAX_IMAGES + 1 : 2;
    for (unsigned i = 0; i < frames; i++) {
        if (i + 1 == frames)
            result = !strcmp(argv[1], "oom") ? RLVK_ERROR_OUT_OF_DEVICE_MEMORY : RLVK_ERROR_OUT_OF_DATE_KHR;
        assert(draw(&p, false, false, NULL) == (result == RLVK_SUCCESS));
    }
    assert(submits == frames && p.stale);
    if (!strcmp(argv[1], "resize")) {
        assert(make_swapchain(&p));
        assert(p.swapchain == 64 && p.surface == 1 && !freed);
    }
    drop_surface(&p);
    assert(!idle_calls);
    assert(freed == (fenced || result == RLVK_ERROR_OUT_OF_DEVICE_MEMORY ? 3u : 0u));
    if (fenced)
        assert(release_waits >= 2);
    return 0;
}