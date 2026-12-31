/**
 * @file test_present.c
 * @brief The window presenter: where a picture sits in a window for each
 * picture.filter and in a turned swapchain, and, on a host whose Vulkan has headless surfaces, frames
 * shown through a real swapchain: placed and scaled as planned, sharp
 * bilinear blending only at pixel edges, the surface let go and made again,
 * a resize making a new swapchain, a caller never waiting on the display, and present.capture writing the
 * swapchain image the window shows.
 * Native headless swapchains require a presenting queue on the selected device. Virtual offscreen windows do not.
 */
#include "runner.h"

#include "ffx.h"
#include "framegen.h"
#include "hostlib.h"
#include "png.h"
#include "warmup_int.h"
#include "postgpu.h"
#include "present.h"
#include "vkdev.h"
#include "vkmin.h"

#include <relift/menu.h>
#include <relift/post.h>
#include <relift/sceneup.h>
#include <relift/settings.h>
#include <relift/upscale.h>
#include <relift/warmup.h>
#include <relift/window.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

TEST(present_capture_picks_every_nth_draw_of_the_frames_in_its_window)
{
    CHECK(rl_present_capture_due(1, 1, 1, 0, 0));
    CHECK(rl_present_capture_due(7, 3, 1, 0, 0));
    CHECK(rl_present_capture_due(1, 1, 3, 0, 0));
    CHECK(!rl_present_capture_due(2, 1, 3, 0, 0));
    CHECK(rl_present_capture_due(4, 2, 3, 0, 0));
    CHECK(!rl_present_capture_due(40, 4, 1, 5, 8));
    CHECK(rl_present_capture_due(41, 5, 1, 5, 8));
    CHECK(rl_present_capture_due(42, 5, 1, 5, 8));
    CHECK(rl_present_capture_due(60, 7, 1, 5, 8));
    CHECK(!rl_present_capture_due(61, 8, 1, 5, 8));
    CHECK(rl_present_capture_due(43, 6, 2, 5, 8));
    CHECK(!rl_present_capture_due(44, 6, 2, 5, 8));
}

TEST(present_place_match_window_tracks_the_rounded_picture_height)
{
    rl_present_rect r;
    rl_present_place(1280, 720, 1281, 900, false, &r);
    CHECK_EQ(r.h, 721u);
    rl_render_window_size_set(1281, 900);
    CHECK_EQ(rl_render_window_lines(), r.h);
    rl_render_window_size_set(1080, 1920);
    CHECK_EQ(rl_render_window_lines(), 608u);
    rl_render_window_size_set(0, 0);
}

TEST(present_place_integer_and_fill)
{
    rl_present_rect r;
    rl_present_place(256, 192, 1240, 1080, true, &r);
    CHECK_EQ(r.w, 1024u);
    CHECK_EQ(r.h, 768u);
    CHECK_EQ(r.x, 108u);
    CHECK_EQ(r.y, 156u);
    rl_present_place(256, 192, 1240, 1080, false, &r);
    CHECK_EQ(r.w, 1240u);
    CHECK_EQ(r.h, 930u);
    CHECK_EQ(r.x, 0u);
    CHECK_EQ(r.y, 75u);
    rl_present_place(256, 384, 1920, 1080, false, &r);
    CHECK_EQ(r.h, 1080u);
    CHECK_EQ(r.w, 720u);
    CHECK_EQ(r.x, 600u);
    rl_present_place(256, 192, 200, 100, true, &r);
    CHECK_EQ(r.h, 100u);
    CHECK_EQ(r.w, 133u);
    rl_present_place(0, 192, 200, 100, true, &r);
    CHECK_EQ(r.w, 0u);
    rl_present_place(256, 192, 0, 100, false, &r);
    CHECK_EQ(r.h, 0u);
}

TEST(a_fresh_window_fills_with_the_shape_kept_and_integer_stays_the_players_choice)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_present_rect r;
    /* A 720p game in a 1920x1200 window: filled to 1920x1080, letterboxed, not left at 1:1. */
    rl_present_place(1280, 720, 1920, 1200, rl_post_integer(RL_PRESENT_DEFAULT_FIT), &r);
    CHECK_EQ(r.w, 1920u);
    CHECK_EQ(r.h, 1080u);
    CHECK_EQ(r.x, 0u);
    CHECK_EQ(r.y, 60u);
    CHECK(rl_settings_set("picture.filter", "integer") == RL_SETTING_OK);
    rl_present_place(1280, 720, 1920, 1200, rl_post_integer(RL_PRESENT_DEFAULT_FIT), &r);
    CHECK_EQ(r.w, 1280u);
    CHECK_EQ(r.h, 720u);
    rl_settings_reset();
}

TEST(present_turn_maps_the_picture_into_a_turned_swapchain)
{
    rl_present_rect in = { 10, 20, 100, 50 }, out;
    rl_present_turn(&in, 300, 200, RLVK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, &out);
    CHECK(out.x == 10 && out.y == 20 && out.w == 100 && out.h == 50);
    rl_present_turn(&in, 300, 200, RLVK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR, &out);
    CHECK(out.x == 130 && out.y == 10 && out.w == 50 && out.h == 100);
    rl_present_turn(&in, 300, 200, RLVK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR, &out);
    CHECK(out.x == 20 && out.y == 190 && out.w == 50 && out.h == 100);
    rl_present_turn(&in, 300, 200, RLVK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR, &out);
    CHECK(out.x == 190 && out.y == 130 && out.w == 100 && out.h == 50);
}

TEST(present_mode_choice_follows_the_setting_and_falls_back)
{
    const int32_t wayland[] = { RLVK_PRESENT_MODE_MAILBOX_KHR, RLVK_PRESENT_MODE_FIFO_LATEST_READY_KHR,
                                RLVK_PRESENT_MODE_FIFO_KHR, RLVK_PRESENT_MODE_IMMEDIATE_KHR };
    const int32_t relaxed[] = { RLVK_PRESENT_MODE_FIFO_KHR, RLVK_PRESENT_MODE_FIFO_RELAXED_KHR };
    const int32_t fifo_only[] = { RLVK_PRESENT_MODE_FIFO_KHR };
    /* auto takes the caller's base where offered, else FIFO */
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_AUTO, RLVK_PRESENT_MODE_FIFO_KHR, wayland, 4),
             RLVK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_AUTO, RLVK_PRESENT_MODE_MAILBOX_KHR, wayland, 4),
             RLVK_PRESENT_MODE_MAILBOX_KHR);
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_AUTO, RLVK_PRESENT_MODE_MAILBOX_KHR, relaxed, 2),
             RLVK_PRESENT_MODE_FIFO_KHR);
    /* a named mode is used where offered */
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_RELAXED, RLVK_PRESENT_MODE_FIFO_KHR, relaxed, 2),
             RLVK_PRESENT_MODE_FIFO_RELAXED_KHR);
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_LATEST_READY, RLVK_PRESENT_MODE_FIFO_KHR, wayland, 4),
             RLVK_PRESENT_MODE_FIFO_LATEST_READY_KHR);
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_IMMEDIATE, RLVK_PRESENT_MODE_FIFO_KHR, wayland, 4),
             RLVK_PRESENT_MODE_IMMEDIATE_KHR);
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_FIFO, RLVK_PRESENT_MODE_MAILBOX_KHR, wayland, 4),
             RLVK_PRESENT_MODE_FIFO_KHR);
    /* a named mode the surface lacks falls back to auto, then FIFO */
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_RELAXED, RLVK_PRESENT_MODE_FIFO_KHR, wayland, 4),
             RLVK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_MAILBOX, RLVK_PRESENT_MODE_MAILBOX_KHR, fifo_only, 1),
             RLVK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(rl_present_mode_choose(RL_PRESENT_MODE_RELAXED, RLVK_PRESENT_MODE_FIFO_KHR, NULL, 0),
             RLVK_PRESENT_MODE_FIFO_KHR);
    /* a choice past the list is auto */
    CHECK_EQ(rl_present_mode_choose(99, RLVK_PRESENT_MODE_FIFO_KHR, wayland, 4), RLVK_PRESENT_MODE_FIFO_KHR);
}

TEST(present_auto_uses_fifo_only_while_the_fixed_grid_is_active)
{
    const int32_t modes[] = { RLVK_PRESENT_MODE_MAILBOX_KHR, RLVK_PRESENT_MODE_FIFO_KHR,
                              RLVK_PRESENT_MODE_FIFO_RELAXED_KHR };
    CHECK_EQ(rl_present_grid_mode(RL_PRESENT_MODE_AUTO, true, false, modes, 3), RLVK_PRESENT_MODE_FIFO_KHR);
    CHECK_EQ(rl_present_grid_mode(RL_PRESENT_MODE_AUTO, false, false, modes, 3), RLVK_PRESENT_MODE_MAILBOX_KHR);
    CHECK_EQ(rl_present_grid_mode(RL_PRESENT_MODE_AUTO, true, true, modes, 3), RLVK_PRESENT_MODE_FIFO_RELAXED_KHR);
    CHECK_EQ(rl_present_grid_mode(RL_PRESENT_MODE_MAILBOX, true, false, modes, 3), RLVK_PRESENT_MODE_MAILBOX_KHR);
    CHECK_EQ(rl_present_grid_mode(RL_PRESENT_MODE_FIFO, false, false, modes, 3), RLVK_PRESENT_MODE_FIFO_KHR);
}

TEST(present_filter_setting_picks_the_scaling)
{
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_post_integer(false));
    CHECK(!rl_post_integer(true));
    CHECK_EQ(rl_post_sampling(256, 192, 1024, 768), RL_POST_SAMPLE_NEAREST);
    CHECK_EQ(rl_post_sampling(256, 192, 1240, 930), RL_POST_SAMPLE_SHARP);
    CHECK_EQ(rl_post_sampling(256, 192, 512, 384), RL_POST_SAMPLE_NEAREST);
    CHECK_EQ(rl_post_sampling(256, 192, 400, 300), RL_POST_SAMPLE_LINEAR);
    CHECK_EQ(rl_post_sampling(256, 192, 512, 400), RL_POST_SAMPLE_LINEAR);
    CHECK_EQ(rl_post_sampling(256, 192, 520, 390), RL_POST_SAMPLE_SHARP);
    CHECK_EQ(rl_post_sampling(256, 192, 200, 150), RL_POST_SAMPLE_LINEAR);
    CHECK(rl_settings_set("picture.filter", "integer") == RL_SETTING_OK);
    CHECK(rl_post_integer(true));
    CHECK_EQ(rl_post_sampling(256, 192, 200, 150), RL_POST_SAMPLE_NEAREST);
    CHECK(rl_settings_set("picture.filter", "nearest") == RL_SETTING_OK);
    CHECK(!rl_post_integer(false));
    CHECK_EQ(rl_post_sampling(256, 192, 1240, 930), RL_POST_SAMPLE_NEAREST);
    CHECK(rl_settings_set("picture.filter", "sharp_bilinear") == RL_SETTING_OK);
    CHECK(!rl_post_integer(false));
    CHECK_EQ(rl_post_sampling(256, 192, 400, 300), RL_POST_SAMPLE_SHARP);
    CHECK_EQ(rl_post_sampling(256, 192, 768, 576), RL_POST_SAMPLE_NEAREST);
    CHECK(rl_settings_set("picture.filter", "bilinear") == RL_SETTING_INVALID);
    rl_settings_reset();
}

typedef struct headless_info {
    int32_t sType;
    const void *pNext;
    uint32_t flags;
} headless_info;

typedef rlvk_result(RLVK_CALL *headless_fn)(rlvk_handle, const headless_info *, const void *, rlvk_handle *);

static const char *const g_exts[] = { "VK_KHR_surface", "VK_EXT_headless_surface", NULL };
static uint32_t g_w = 300, g_h = 200;
static rl_window g_win;
static int32_t h_surface(rl_window *w, void *instance, uint64_t *surface);

typedef struct test_vk_properties {
    uint32_t api, driver, vendor, device;
    int32_t type;
    char name[256];
    uint8_t uuid[16];
    uint64_t rest[128];
} test_vk_properties;

static bool headless_device_select(void)
{
    rlvk_gipa_fn get = (rlvk_gipa_fn)rl_hostlib_vulkan_gipa();
    rlvk_create_instance_fn create = get ? (rlvk_create_instance_fn)get(0, "vkCreateInstance") : NULL;
    const char *want = getenv("RELIFT_VK_DEVICE");
    if (!create) {
        T_NEED_VK(0);
        return false;
    }
    rlvk_instance_create_info ci = { .sType = RLVK_ST_INSTANCE_CREATE_INFO,
                                     .enabledExtensionCount = 2, .ppEnabledExtensionNames = g_exts };
    rlvk_handle instance = 0, surface = 0;
    rlvk_result rc = create(&ci, NULL, &instance);
    if (rc == RLVK_ERROR_EXTENSION_NOT_PRESENT || rc == RLVK_ERROR_INCOMPATIBLE_DRIVER) {
        if (T_NEED_VK(rl_vkdev_probe()))
            t_skip("Vulkan driver lacks VK_EXT_headless_surface");
        return false;
    }
    if (!T_CHECK_SETUP(rc == RLVK_SUCCESS && instance))
        return false;
    void (RLVK_CALL *destroy)(rlvk_handle, const void *) = (void *)get(instance, "vkDestroyInstance");
    void (RLVK_CALL *destroy_surface)(rlvk_handle, rlvk_handle, const void *) =
        (void *)get(instance, "vkDestroySurfaceKHR");
    rlvk_result (RLVK_CALL *enumerate)(rlvk_handle, uint32_t *, rlvk_handle *) =
        (void *)get(instance, "vkEnumeratePhysicalDevices");
    void (RLVK_CALL *families)(rlvk_handle, uint32_t *, rlvk_queue_family_properties *) =
        (void *)get(instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    void (RLVK_CALL *properties)(rlvk_handle, test_vk_properties *) =
        (void *)get(instance, "vkGetPhysicalDeviceProperties");
    rlvk_result (RLVK_CALL *support)(rlvk_handle, uint32_t, rlvk_handle, uint32_t *) =
        (void *)get(instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
    bool found = false;
    if (!T_CHECK_SETUP(destroy && destroy_surface && enumerate && families && properties && support))
        goto done;
    if (!T_CHECK_SETUP(h_surface(&g_win, (void *)(uintptr_t)instance, &surface) == RLVK_SUCCESS && surface))
        goto done;
    uint32_t count = 0;
    if (!T_CHECK_SETUP(enumerate(instance, &count, NULL) == RLVK_SUCCESS))
        goto done;
    rlvk_handle *devices = calloc(count ? count : 1, sizeof *devices);
    if (!T_CHECK_SETUP(devices != NULL))
        goto done;
    if (!T_CHECK_SETUP(enumerate(instance, &count, devices) == RLVK_SUCCESS)) {
        free(devices);
        goto done;
    }
    for (uint32_t i = 0; i < count && !found; i++) {
        test_vk_properties p = { 0 };
        properties(devices[i], &p);
        if (want && *want && !rl_vkdev_name_matches(p.name, want))
            continue;
        rlvk_queue_family_properties fam[16];
        uint32_t n = 0;
        families(devices[i], &n, NULL);
        if (n > 16)
            n = 16;
        families(devices[i], &n, fam);
        int chosen = -1;
        for (uint32_t j = 0; j < n; j++) {
            if (!(fam[j].queueFlags & RLVK_QUEUE_COMPUTE_BIT) || !fam[j].queueCount)
                continue;
            if (chosen < 0 || (!(fam[chosen].queueFlags & RLVK_QUEUE_GRAPHICS_BIT) &&
                               (fam[j].queueFlags & RLVK_QUEUE_GRAPHICS_BIT)))
                chosen = (int)j;
        }
        uint32_t supported = 0;
        if (chosen < 0)
            continue;
        if (!T_CHECK_SETUP(support(devices[i], (uint32_t)chosen, surface, &supported) == RLVK_SUCCESS))
            break;
        if (supported) {
            found = T_CHECK_SETUP(rl_settings_set("vk.device", p.name) == RL_SETTING_OK);
        }
    }
    free(devices);
    if (!found && !t_stopped() && T_NEED_VK(rl_vkdev_probe()))
        t_skip("selected Vulkan device has no queue supporting headless presentation");
done:
    if (surface && destroy_surface)
        destroy_surface(instance, surface, NULL);
    if (destroy)
        destroy(instance, NULL);
    return found;
}

static int h_init(void) { return 0; }

static void h_run(bool (*done)(void *user), void *user)
{
    while (!done(user))
        usleep(1000);
}

static void h_wake(void) {}

static void h_size(rl_window *w, uint32_t *width, uint32_t *height)
{
    (void)w;
    *width = __atomic_load_n(&g_w, __ATOMIC_RELAXED);
    *height = __atomic_load_n(&g_h, __ATOMIC_RELAXED);
}

static const char *const *h_exts(void) { return g_exts; }

static int32_t h_surface(rl_window *w, void *instance, uint64_t *surface)
{
    (void)w;
    rlvk_gipa_fn gipa = (rlvk_gipa_fn)rl_hostlib_vulkan_gipa();
    headless_fn make = gipa ? (headless_fn)gipa((rlvk_handle)(uintptr_t)instance, "vkCreateHeadlessSurfaceEXT") : NULL;
    headless_info info = { .sType = 1000256000 };
    return make ? make((rlvk_handle)(uintptr_t)instance, &info, NULL, surface) : -3;
}

static const rl_window_backend g_headless = {
    .name = "headless test",
    .init = h_init,
    .run = h_run,
    .wake = h_wake,
    .size = h_size,
    .vulkan_extensions = h_exts,
    .vulkan_surface = h_surface,
};

/** @brief A 4 by 2 frame of distinct colors. */
static const uint8_t g_frame[4 * 2 * 3] = {
    255, 0, 0,  0, 255, 0,  0, 0, 255,  255, 255, 0,
    0, 255, 255,  255, 0, 255,  255, 255, 255,  128, 64, 32,
};

static const uint8_t *px(const uint8_t *img, uint32_t w, uint32_t x, uint32_t y) { return img + ((size_t)y * w + x) * 4; }

static bool same(const uint8_t *a, const uint8_t *rgb) { return a[0] == rgb[0] && a[1] == rgb[1] && a[2] == rgb[2]; }

static uint8_t *capture(rl_present *p, uint32_t *w, uint32_t *h)
{
    rl_present_frame(p, g_frame, 4, 2, 4, 2, true, g_w, g_h, NULL);
    return rl_present_capture(p, 5000, w, h);
}

/** @brief Upload a guest slot or read back the vendor's sampled colour image after the presenter has stopped. */
static bool transfer_picture(rlvk_handle image, const uint8_t *src, uint8_t *dst, uint32_t w, uint32_t h)
{
    const rlvk_dev *d = rl_vkdev();
    rlvk_buf stage = { 0 };
    uint32_t usage = src ? RLVK_BUFFER_USAGE_TRANSFER_SRC_BIT : RLVK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!d || !rl_vkdev_buf_make(d, &stage, (rlvk_size)w * h * 4, usage, true, false))
        return false;
    if (src) {
        memcpy(stage.map, src, (size_t)w * h * 4);
        rl_vkdev_buf_flush(d, &stage);
    }
    rlvk_handle pool = 0, cmd = 0, fence = 0;
    rlvk_command_pool_create_info pi = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = d->family };
    d->vkCreateCommandPool(d->device, &pi, NULL, &pool);
    rlvk_command_buffer_allocate_info ai = {
        .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1
    };
    d->vkAllocateCommandBuffers(d->device, &ai, &cmd);
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    d->vkCreateFence(d->device, &fi, NULL, &fence);
    rlvk_command_buffer_begin_info bi = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO };
    d->vkBeginCommandBuffer(cmd, &bi);
    enum { sampled = 5 /* VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL */ };
    rlvk_image_memory_barrier b = {
        .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src ? 0 : RLVK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = src ? RLVK_ACCESS_TRANSFER_WRITE_BIT : RLVK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = src ? RLVK_IMAGE_LAYOUT_UNDEFINED : sampled,
        .newLayout = src ? RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    d->vkCmdPipelineBarrier(cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                            NULL, 1, &b);
    rlvk_buffer_image_copy c = { .imageSubresource = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    if (!src) {
        d->vkCmdCopyImageToBuffer(cmd, image, b.newLayout, stage.buffer, 1, &c);
    } else {
        d->vkCmdCopyBufferToImage(cmd, stage.buffer, image, b.newLayout, 1, &c);
        b.srcAccessMask = RLVK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = RLVK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout = RLVK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = RLVK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        d->vkCmdPipelineBarrier(cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                                1, &b);
    }
    d->vkEndCommandBuffer(cmd);
    rlvk_submit_info si = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    rl_vkdev_guest_queue_lock();
    bool ok = d->checked_QueueSubmit(d->guest_queue, 1, &si, fence) == RLVK_SUCCESS;
    rl_vkdev_guest_queue_unlock();
    ok = ok && d->checked_WaitForFences(d->device, 1, &fence, 1, ~(uint64_t)0) == RLVK_SUCCESS;
    d->vkDestroyFence(d->device, fence, NULL);
    d->vkDestroyCommandPool(d->device, pool, NULL);
    if (ok && dst) {
        ok = rl_vkdev_read_begin(d, &stage) == RLVK_SUCCESS;
        if (ok) {
            memcpy(dst, stage.map, (size_t)w * h * 4);
            rl_vkdev_read_end();
        }
    }
    rl_vkdev_buf_free(d, &stage);
    return ok;
}

static bool fill_slot(const rl_present_slot *s, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    return transfer_picture(s->image, rgba, NULL, w, h);
}

/** @brief Shows a w by h RGB picture through a slot, as a GPU guest layer would, and captures the window. */
static uint8_t *capture_slot_with_fit(rl_present *p, const uint8_t *rgb, uint32_t w, uint32_t h, bool request_fit,
                                      uint32_t *cw, uint32_t *ch)
{
    uint8_t *rgba = malloc((size_t)w * h * 4);
    rl_present_slot s;
    if (!rgba || !rl_present_slot_begin(p, w, h, &s)) {
        free(rgba);
        return NULL;
    }
    for (size_t i = 0; i < (size_t)w * h; i++) {
        memcpy(rgba + i * 4, rgb + i * 3, 3);
        rgba[i * 4 + 3] = 255;
    }
    if (!fill_slot(&s, rgba, w, h)) {
        rl_present_slot_abort(p, &s);
        free(rgba);
        return NULL;
    }
    free(rgba);
    if (request_fit)
        rl_present_set_fit(p, true);
    rl_present_slot_end(p, &s, w, h);
    return rl_present_capture(p, 5000, cw, ch);
}

static uint8_t *capture_slot(rl_present *p, const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t *cw, uint32_t *ch)
{
    return capture_slot_with_fit(p, rgb, w, h, true, cw, ch);
}

/** @brief A w by h picture with a diagonal edge, to give the anti-aliasing passes something to change. */
static uint8_t *diagonal(uint32_t w, uint32_t h)
{
    uint8_t *rgb = malloc((size_t)w * h * 3);
    for (uint32_t y = 0; rgb && y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            memset(rgb + ((size_t)y * w + x) * 3, x * h > y * w ? 255 : 0, 3);
    return rgb;
}

#define EXPECT(c)                                                                                                    \
    do {                                                                                                             \
        if (!(c)) {                                                                                                  \
            fprintf(stderr, "    %s:%d: %s\n", __FILE__, __LINE__, #c);                                              \
            (*failures)++;                                                                                           \
        }                                                                                                            \
    } while (0)

/**
 * @brief The picture's sides (rl_post_sides) on a presenter: the 4 by 2 frame at 300 by 150, its outer columns black,
 * then out of focus, the middle as it was, frames from the CPU and from a slot alike.
 */
static void sides_checks(rl_present *p, int *failures)
{
    rl_settings_set("picture.filter", "integer");
    static const uint8_t black[3] = { 0, 0, 0 };
    for (int style = RL_SIDES_BLUR; style <= RL_SIDES_BLACK; style++) {
        rl_post_sides(0.25f, style);
        uint32_t w = 0, h = 0, sw = 0, sh = 0;
        uint8_t *cpu = capture(p, &w, &h);
        uint8_t *gpu = capture_slot(p, g_frame, 4, 2, &sw, &sh);
        EXPECT(cpu && gpu && w == g_w && h == g_h && sw == w && sh == h);
        for (int i = 0; i < 2 && cpu && gpu && w == g_w && h == g_h; i++) {
            const uint8_t *img = i ? gpu : cpu;
            EXPECT(same(px(img, w, 100, 60), &g_frame[3]));
            EXPECT(same(px(img, w, 190, 140), &g_frame[18]));
            EXPECT(same(px(img, w, 150, 10), black));
            if (style == RL_SIDES_BLACK) {
                EXPECT(same(px(img, w, 10, 60), black));
                EXPECT(same(px(img, w, 290, 140), black));
            } else {
                EXPECT(!same(px(img, w, 10, 60), &g_frame[0]) && !same(px(img, w, 10, 60), black));
                EXPECT(!same(px(img, w, 290, 140), &g_frame[21]) && !same(px(img, w, 290, 140), black));
            }
        }
        if (cpu && gpu && sw == w && sh == h)
            EXPECT(!memcmp(cpu, gpu, (size_t)w * h * 4));
        free(cpu);
        free(gpu);
    }
    rl_post_sides(0.0f, RL_SIDES_OFF);
}

/** @brief The test overlay: where it puts the picture and its pixels, the view's size, changed by the test. */
static uint8_t *g_ov;
static int32_t g_ov_place[4] = { 10, 20, 100, 50 };
static uint32_t g_ov_ver, g_ov_seen;
/** @brief The overlay draws nothing: no pixels, though it reports the view's size (an idle on-screen controller). */
static bool g_ov_empty;
/** @brief The overlay's own size when it lags the window's (0: the window's). */
static uint32_t g_ov_w, g_ov_h;

static bool ov_place(void *user, int32_t rect[4])
{
    (void)user;
    memcpy(rect, g_ov_place, sizeof g_ov_place);
    return true;
}

static const uint8_t *ov_pixels(void *user, uint64_t now_ns, uint32_t *width, uint32_t *height, int32_t dirty[4])
{
    (void)user;
    (void)now_ns;
    *width = g_ov_w ? g_ov_w : g_w;
    *height = g_ov_h ? g_ov_h : g_h;
    uint32_t v = __atomic_load_n(&g_ov_ver, __ATOMIC_ACQUIRE);
    bool changed = v != g_ov_seen;
    g_ov_seen = v;
    dirty[0] = dirty[1] = 0;
    dirty[2] = changed ? (int32_t)g_w : 0;
    dirty[3] = changed ? (int32_t)g_h : 0;
    if (g_ov_empty) {
        dirty[2] = dirty[3] = 0;
        return NULL;
    }
    return g_ov;
}

/** @brief Paints the test overlay: a half-covering red block over the picture's corner and an opaque blue square. */
static void ov_paint(uint32_t blue_x)
{
    memset(g_ov, 0, (size_t)g_w * g_h * 4);
    for (uint32_t y = 0; y < 30; y++)
        for (uint32_t x = 0; x < 50; x++)
            memcpy(g_ov + ((size_t)y * g_w + x) * 4, (const uint8_t[4]){ 64, 0, 0, 128 }, 4);
    for (uint32_t y = 150; y < 160; y++)
        for (uint32_t x = blue_x; x < blue_x + 10; x++)
            memcpy(g_ov + ((size_t)y * g_w + x) * 4, (const uint8_t[4]){ 0, 0, 255, 255 }, 4);
    __atomic_add_fetch(&g_ov_ver, 1, __ATOMIC_RELEASE);
}

static uint32_t word(const uint8_t *rgb) { return (uint32_t)rgb[0] | (uint32_t)rgb[1] << 8 | (uint32_t)rgb[2] << 16; }

/** @brief Whether a captured pixel is the overlay's blend over the frame color rgb (RGB only). */
static bool blended(const uint8_t *got, const uint8_t *rgb, uint32_t x, uint32_t y)
{
    uint32_t want = rl_present_overlay_blend(word(rgb), *(const uint32_t *)(g_ov + ((size_t)y * g_w + x) * 4));
    const uint8_t w8[3] = { (uint8_t)want, (uint8_t)(want >> 8), (uint8_t)(want >> 16) };
    return same(got, w8);
}

/** @brief The overlay on a presenter: placed picture, blended corner, opaque square, a change shown with no new frame. */
static void overlay_checks(rl_present *p, int *failures)
{
    g_ov = calloc((size_t)g_w * g_h, 4);
    if (!g_ov)
        return;
    ov_paint(200);
    rl_present_overlay ov = { .place = ov_place, .pixels = ov_pixels };
    rl_present_set_overlay(p, &ov);
    rl_settings_set("picture.filter", "integer");
    uint32_t w = 0, h = 0, sw = 0, sh = 0;
    uint8_t *cpu = capture(p, &w, &h);
    uint8_t *gpu = capture_slot(p, g_frame, 4, 2, &sw, &sh);
    EXPECT(cpu && gpu && w == g_w && h == g_h && sw == w && sh == h);
    static const uint8_t black[3] = { 0, 0, 0 }, blue[3] = { 0, 0, 255 };
    for (int i = 0; i < 2 && cpu && gpu && w == g_w && h == g_h; i++) {
        const uint8_t *img = i ? gpu : cpu;
        EXPECT(same(px(img, w, 12, 35), &g_frame[0]));
        EXPECT(same(px(img, w, 108, 68), &g_frame[21]));
        EXPECT(same(px(img, w, 120, 45), black));
        EXPECT(blended(px(img, w, 5, 5), black, 5, 5));
        EXPECT(blended(px(img, w, 30, 25), &g_frame[0], 30, 25));
        EXPECT(!same(px(img, w, 30, 25), &g_frame[0]));
        EXPECT(same(px(img, w, 205, 155), blue));
    }
    if (cpu && gpu && sw == w && sh == h)
        EXPECT(!memcmp(cpu, gpu, (size_t)w * h * 4));
    free(cpu);
    free(gpu);
    rl_present_stats before, now;
    rl_present_stats_get(p, &before);
    ov_paint(250);
    for (int i = 0; i < 100; i++) {
        usleep(10000);
        rl_present_stats_get(p, &now);
        if (now.presented > before.presented)
            break;
    }
    EXPECT(now.presented > before.presented);
    uint8_t *moved = rl_present_snapshot(p, 5000, &w, &h);
    EXPECT(moved && w == g_w && same(px(moved, w, 255, 155), blue));
    EXPECT(moved && w == g_w && same(px(moved, w, 205, 155), black));
    free(moved);
    /* An overlay that does not change, and one that is empty, make no draws without new frames. */
    for (int empty = 0; empty < 2; empty++) {
        g_ov_empty = empty;
        usleep(100000);
        rl_present_stats_get(p, &before);
        usleep(300000);
        rl_present_stats_get(p, &now);
        EXPECT(now.presented == before.presented);
    }
    g_ov_empty = false;
    /* A wider window makes the blend pass's buffers again; a new buffer can get the old one's handle, and the pass
     * must still bind the new one (the far blue square is past the old buffers' ends). */
    free(g_ov);
    uint32_t old_w = g_w;
    __atomic_store_n(&g_w, old_w + 40, __ATOMIC_RELAXED);
    g_ov = calloc((size_t)g_w * g_h, 4);
    if (g_ov) {
        ov_paint(old_w + 20);
        __atomic_add_fetch(&g_win.generation, 1, __ATOMIC_RELEASE);
        uint8_t *wide = capture_slot(p, g_frame, 4, 2, &sw, &sh);
        EXPECT(wide && sw == g_w && same(px(wide, sw, old_w + 25, 155), blue));
        EXPECT(wide && sw == g_w && blended(px(wide, sw, 5, 5), black, 5, 5));
        free(wide);
    }
    __atomic_store_n(&g_w, old_w, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_win.generation, 1, __ATOMIC_RELEASE);
    /* the window grows while the overlay still has its old size (a settings screen over a window going fullscreen),
       then the overlay follows: the presenter keeps showing frames */
    g_ov_w = g_w;
    g_ov_h = g_h;
    uint32_t ow = g_w, oh = g_h;
    __atomic_store_n(&g_w, 640, __ATOMIC_RELAXED);
    __atomic_store_n(&g_h, 400, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_win.generation, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 3; i++) {
        uint8_t *big = capture(p, &w, &h);
        EXPECT(big && w == 640 && h == 400);
        free(big);
    }
    uint8_t *grown = calloc((size_t)640 * 400, 4);
    uint8_t *old = g_ov;
    g_ov = grown;
    g_ov_w = g_ov_h = 0;
    __atomic_add_fetch(&g_ov_ver, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 3; i++) {
        uint8_t *big = capture(p, &w, &h);
        EXPECT(big && w == 640 && h == 400);
        free(big);
    }
    rl_present_set_overlay(p, NULL);
    __atomic_store_n(&g_w, ow, __ATOMIC_RELAXED);
    __atomic_store_n(&g_h, oh, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_win.generation, 1, __ATOMIC_RELEASE);
    /* the slot checks after this start from a guest frame shown, as before */
    free(capture_slot(p, g_frame, 4, 2, &sw, &sh));
    free(old);
    free(g_ov);
    g_ov = NULL;
}

static int body(void *arg)
{
    int *failures = arg;
    rl_present *p = rl_present_open(&g_win);
    if (!p) {
        printf("    (no Vulkan with headless surfaces: the swapchain is not run)\n");
        return 0;
    }
    EXPECT(rl_render_window_lines() == 169u);
    rl_settings_set("picture.filter", "integer");
    rl_settings_set("picture.upscaler", "off");
    uint32_t w = 0, h = 0;
    uint8_t *img = capture(p, &w, &h);
    EXPECT(img && w == 300 && h == 200);
    if (img && w == 300 && h == 200) {
        static const uint8_t black[3] = { 0, 0, 0 };
        EXPECT(same(px(img, w, 150, 10), black));
        EXPECT(same(px(img, w, 150, 190), black));
        EXPECT(same(px(img, w, 10, 30), &g_frame[0]));
        EXPECT(same(px(img, w, 80, 30), &g_frame[3]));
        EXPECT(same(px(img, w, 299, 174), &g_frame[21]));
        EXPECT(same(px(img, w, 74, 99), &g_frame[0]));
        EXPECT(same(px(img, w, 75, 100), &g_frame[15]));
    }
    free(img);

    __atomic_store_n(&g_w, 310, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_win.generation, 1, __ATOMIC_RELEASE);
    rl_settings_set("picture.filter", "sharp_bilinear");
    img = capture(p, &w, &h);
    EXPECT(img && w == 310 && h == 200);
    EXPECT(rl_render_window_lines() == 174u);
    if (img && w == 310) {
        EXPECT(same(px(img, w, 10, 30), &g_frame[0]));
        const uint8_t *edge = px(img, w, 77, 50);
        EXPECT(edge[0] > 0 && edge[0] < 255 && edge[1] > 0 && edge[1] < 255);
    }
    free(img);

    rl_present_surface(p, false);
    rl_present_stats st;
    rl_present_stats_get(p, &st);
    EXPECT(st.mode == -1);
    EXPECT(rl_render_window_lines() == 0u);
    rl_present_surface(p, true);
    img = capture(p, &w, &h);
    EXPECT(img && w == 310);
    EXPECT(rl_render_window_lines() == 174u);
    free(img);
    rl_present_stats_get(p, &st);
    EXPECT(st.swapchains == 3);
    EXPECT(st.presented >= 3);

    rl_settings_set("video.frame_limit", "off");
    for (int i = 0; i < 200; i++)
        rl_present_frame(p, g_frame, 4, 2, 4, 2, true, g_w, g_h, NULL);
    rl_present_stats_get(p, &st);
    EXPECT(st.replaced > 0);
    /* the frame limit holds frames handed over early: 6 at 30 fps take at least 5 periods */
    rl_settings_set("video.frame_limit", "30");
    uint64_t t0 = rl_clock_ns();
    for (int i = 0; i < 6; i++)
        rl_present_frame(p, g_frame, 4, 2, 4, 2, true, g_w, g_h, NULL);
    EXPECT(rl_clock_ns() - t0 > 160000000ull);
    rl_settings_set("video.frame_limit", "off");

    rl_settings_set("picture.filter", "integer");
    uint32_t sw = 0, sh = 0;
    uint8_t *cpu = capture(p, &w, &h);
    uint8_t *gpu = capture_slot(p, g_frame, 4, 2, &sw, &sh);
    EXPECT(cpu && gpu && w == sw && h == sh);
    EXPECT(cpu && gpu && w == sw && h == sh && !memcmp(cpu, gpu, (size_t)w * h * 4));
    free(cpu);
    free(gpu);

    uint8_t *edge = diagonal(48, 32);
    rl_settings_set("picture.aa", "off");
    uint8_t *plain = NULL, *aa_cpu = NULL, *aa_gpu = NULL;
    rl_present_frame(p, edge, 48, 32, 48, 32, true, g_w, g_h, NULL);
    plain = rl_present_capture(p, 5000, &w, &h);
    uint8_t soft[48 * 32 * 3];
    for (size_t i = 0; i < sizeof soft; i++)
        soft[i] = (uint8_t)(32 + (i * 7 + i / 13) % 190);
    EXPECT(rl_settings_set("picture.upscaler", "off") == RL_SETTING_OK);
    EXPECT(rl_settings_set("picture.sharpness", "100") == RL_SETTING_OK);
    rl_present_frame(p, soft, 48, 32, 48, 32, true, g_w, g_h, NULL);
    uint32_t bw = 0, bh = 0;
    uint8_t *unfiltered = rl_present_capture(p, 5000, &bw, &bh);
    const char *const methods[] = { "cas", "rcas" };
    for (size_t i = 0; i < sizeof methods / sizeof *methods; i++) {
        EXPECT(rl_settings_set("picture.sharpening", methods[i]) == RL_SETTING_OK);
        rl_present_frame(p, soft, 48, 32, 48, 32, true, g_w, g_h, NULL);
        uint32_t cw = 0, ch = 0;
        uint8_t *filtered = rl_present_capture(p, 5000, &cw, &ch);
        uint8_t *slot = capture_slot(p, soft, 48, 32, &sw, &sh);
        EXPECT(unfiltered && filtered && slot && cw == bw && ch == bh && sw == bw && sh == bh);
        if (unfiltered && filtered && slot && cw == bw && ch == bh && sw == bw && sh == bh) {
            EXPECT(memcmp(unfiltered, filtered, (size_t)bw * bh * 4) != 0);
            EXPECT(!memcmp(filtered, slot, (size_t)bw * bh * 4));
        }
        free(slot);
        free(filtered);
    }
    free(unfiltered);
    EXPECT(rl_settings_set("picture.sharpening", "off") == RL_SETTING_OK);
    EXPECT(rl_settings_set("picture.aa", "fxaa") == RL_SETTING_OK);
    rl_present_frame(p, edge, 48, 32, 48, 32, true, g_w, g_h, NULL);
    aa_cpu = rl_present_capture(p, 5000, &w, &h);
    aa_gpu = capture_slot(p, edge, 48, 32, &sw, &sh);
    EXPECT(plain && aa_cpu && aa_gpu && sw == w && sh == h);
    if (plain && aa_cpu && aa_gpu && sw == w && sh == h) {
        EXPECT(memcmp(plain, aa_cpu, (size_t)w * h * 4) != 0);
        EXPECT(!memcmp(aa_cpu, aa_gpu, (size_t)w * h * 4));
    }
    rl_settings_set("picture.aa", "off");
    EXPECT(rl_settings_set("picture.upscaler", "bilinear") == RL_SETTING_OK);
    EXPECT(rl_settings_set("picture.upscale_scale", "2") == RL_SETTING_OK);
    rl_present_frame(p, edge, 48, 32, 48, 32, true, g_w, g_h, NULL);
    uint8_t *up_cpu = rl_present_capture(p, 5000, &w, &h);
    uint8_t *up_gpu = capture_slot(p, edge, 48, 32, &sw, &sh);
    EXPECT(up_cpu && up_gpu && sw == w && sh == h);
    if (up_cpu && up_gpu && sw == w && sh == h)
        EXPECT(!memcmp(up_cpu, up_gpu, (size_t)w * h * 4));
    if (up_cpu && plain)
        EXPECT(memcmp(up_cpu, plain, (size_t)w * h * 4) != 0);
    free(up_cpu);
    free(up_gpu);
    rl_settings_set("picture.upscaler", "off");
    free(edge);
    free(plain);
    free(aa_cpu);
    free(aa_gpu);

    sides_checks(p, failures);
    overlay_checks(p, failures);

    rl_present_slot s[4];
    uint32_t got = 0;
    for (; got < 4 && rl_present_slot_begin(p, 4, 2, &s[got]); got++)
        ;
    /* Every slot but the one shown (one more is kept as the frame before only while frame generation is on). */
    EXPECT(got == 3);
    /* A slow presenter owns all remaining slots. No copy has failed: a
     * nonblocking producer may skip this picture and take the next one. */
    rl_present_slot next;
    bool busy = false;
    EXPECT(!rl_present_slot_try_begin(p, 4, 2, &next, &busy) && busy);
    EXPECT(!rl_present_slot_try_begin(p, 0, 2, &next, &busy) && !busy);
    if (got) {
        rl_present_slot_abort(p, &s[--got]);
        EXPECT(rl_present_slot_try_begin(p, 4, 2, &next, &busy) && !busy);
        rl_present_slot_abort(p, &next);
    }
    for (uint32_t i = 0; i < got; i++)
        rl_present_slot_abort(p, &s[i]);
    rl_present_close(p);
    EXPECT(rl_render_window_lines() == 0u);
    return 0;
}

/** @brief A still the compile screen put up and took away before the game's first frame must not stop that frame. */
static int still_body(void *arg)
{
    int *failures = arg;
    rl_present *p = rl_present_open(&g_win);
    if (!p) {
        printf("    (no Vulkan with headless surfaces: the swapchain is not run)\n");
        return 0;
    }
    static uint8_t card[16 * 16 * 3];
    memset(card, 0x40, sizeof card);
    rl_present_still(p, card, 16, 16);
    usleep(200000);
    rl_present_still(p, NULL, 0, 0);
    usleep(200000);
    uint32_t w = 0, h = 0;
    uint8_t *img = capture(p, &w, &h);
    EXPECT(img != NULL);
    free(img);
    return 0;
}

TEST(a_still_taken_away_before_the_first_frame_lets_the_frame_through)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!headless_device_select())
        return;
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(still_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

/** @brief The capture folder of the present.capture test, under TMPDIR. */
static const char *pc_folder(void)
{
    static char dir[512];
    snprintf(dir, sizeof dir, "%s/relift-present-capture-%d/sub", t_tmpdir(), (int)getpid());
    return dir;
}

/**
 * @brief Reads a PNG that rl_png_write_rgb wrote (8-bit RGB, one IDAT of stored deflate blocks, no row filters) into
 * RGBA rows; NULL when it is not one.
 */
static uint8_t *pc_load(const char *path, uint32_t *w, uint32_t *h)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n);
    bool ok = b && fread(b, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    uint8_t *out = NULL;
#define BE32(q) ((uint32_t)(q)[0] << 24 | (uint32_t)(q)[1] << 16 | (uint32_t)(q)[2] << 8 | (q)[3])
    if (ok && n > 33 && !memcmp(b, "\x89PNG", 4) && !memcmp(b + 12, "IHDR", 4) && b[24] == 8 && b[25] == 2) {
        *w = BE32(b + 16);
        *h = BE32(b + 20);
        size_t at = 33;
        while (at + 8 <= (size_t)n && memcmp(b + at + 4, "IDAT", 4))
            at += 12 + BE32(b + at);
        size_t row = 1 + (size_t)*w * 3, raw = row * *h, got = 0;
        uint8_t *rows = malloc(raw);
        if (rows && at + 8 <= (size_t)n) {
            const uint8_t *z = b + at + 8 + 2;
            while (got < raw) {
                size_t len = (size_t)z[1] | (size_t)z[2] << 8;
                memcpy(rows + got, z + 5, len);
                got += len;
                z += 5 + len;
            }
            out = malloc((size_t)*w * *h * 4);
            for (uint32_t y = 0; out && y < *h; y++)
                for (uint32_t x = 0; x < *w; x++) {
                    uint8_t *d = out + ((size_t)y * *w + x) * 4;
                    memcpy(d, rows + y * row + 1 + x * 3, 3);
                    d[3] = 255;
                }
        }
        free(rows);
    }
#undef BE32
    free(b);
    return out;
}

/** @brief present.capture writes each draw as a PNG equal to the image the presenter read back for the same draw. */
static int capture_body(void *arg)
{
    int *failures = arg;
    rl_present *p = rl_present_open(&g_win);
    if (!p) {
        printf("    (no Vulkan with headless surfaces: the swapchain is not run)\n");
        return 0;
    }
    rl_settings_set("picture.filter", "integer");
    uint32_t w = 0, h = 0;
    uint8_t *img = capture(p, &w, &h);
    EXPECT(img && w == 300 && h == 200);
    rl_present_close(p);
    char name[256] = "", best[1024] = "";
    DIR *dir = opendir(pc_folder());
    EXPECT(dir != NULL);
    for (struct dirent *e; dir && (e = readdir(dir));)
        if (!strncmp(e->d_name, "present-", 8) && strcmp(e->d_name, name) > 0)
            snprintf(name, sizeof name, "%s", e->d_name);
    if (dir)
        closedir(dir);
    if (name[0])
        snprintf(best, sizeof best, "%s/%s", pc_folder(), name);
    EXPECT(best[0]);
    uint32_t pw = 0, ph = 0;
    uint8_t *png = best[0] ? pc_load(best, &pw, &ph) : NULL;
    EXPECT(png && pw == w && ph == h);
    if (img && png && pw == w && ph == h) {
        bool equal = true;
        for (size_t i = 0; i < (size_t)w * h; i++)
            equal = equal && !memcmp(img + i * 4, png + i * 4, 3);
        EXPECT(equal);
    }
    free(png);
    free(img);
    dir = opendir(pc_folder());
    for (struct dirent *e; dir && (e = readdir(dir));)
        if (!strncmp(e->d_name, "present-", 8)) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", pc_folder(), e->d_name);
            unlink(path);
        }
    if (dir)
        closedir(dir);
    char parent[512];
    snprintf(parent, sizeof parent, "%s", pc_folder());
    rmdir(parent);
    *strrchr(parent, '/') = 0;
    rmdir(parent);
    return 0;
}

TEST(present_capture_writes_the_swapchain_image_the_window_shows)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!headless_device_select())
        return;
    CHECK(rl_settings_set("present.capture", pc_folder()) == RL_SETTING_OK);
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(capture_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

static int default_slot_fit_body(void *unused)
{
    (void)unused;
    const rl_window_backend *b = rl_window_backend_current();
    if (!T_CHECK_SETUP(b && b->open))
        return 0;
    rl_window *win = b->open("present fit test", 310, 200);
    if (!T_CHECK_SETUP(win != NULL))
        return 0;
    rl_present *p = rl_window_presenter(win);
    if (T_NEED_VK(rl_vkdev_probe()) && T_CHECK_SETUP(p != NULL)) {
        const char *filters[] = { "default", "integer" };
        const uint32_t widths[] = { 310, 308 };
        for (size_t i = 0; i < sizeof widths / sizeof widths[0]; i++) {
            if (!T_CHECK_SETUP(rl_settings_set("picture.filter", filters[i]) == RL_SETTING_OK))
                break;
            uint32_t w = 0, h = 0, fw = 0, fh = 0;
            uint8_t *img = capture_slot_with_fit(p, g_frame, 4, 2, false, &w, &h);
            rl_present_rect at = { 0 };
            bool shown = rl_present_shown(p, &at, &fw, &fh);
            if (!T_CHECK_SETUP(img && shown && w == 310 && h == 200 && fw == 4 && fh == 2)) {
                free(img);
                break;
            }
            free(img);
            if (!T_CHECK_SETUP(at.w == widths[i] && at.h == widths[i] / 2 &&
                               at.x == (w - at.w) / 2 && at.y == (h - at.h) / 2))
                break;
        }
    }
    b->close(win);
    return 0;
}

TEST(a_fresh_gpu_slot_fits_without_an_explicit_request_until_integer_is_selected)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_window_set_backend(rl_offscreen_backend());
    int rc = rl_window_main(default_slot_fit_body, NULL);
    rl_window_set_backend(NULL);
    rl_settings_reset();
    CHECK_EQ(rc, 0);
}

typedef enum recovery_case {
    RECOVERY_ZERO_EXTENT, RECOVERY_SWAPCHAIN, RECOVERY_LOST_SURFACE,
    RECOVERY_MINIMIZED, RECOVERY_CLOSE, RECOVERY_PAUSE, RECOVERY_OPAQUE,
} recovery_case;

static struct {
    __typeof__(((rlvk_dev *)0)->vkGetPhysicalDeviceSurfaceCapabilitiesKHR) caps;
    __typeof__(((rlvk_dev *)0)->vkCreateSwapchainKHR) swapchain;
    unsigned reads, makes, creates;
    bool zero, lost;
    unsigned reject_surface, reject_swapchain;
    bool opaque;
    uint64_t previous_surface_ns, last_surface_gap_ns;
} recovery;

static bool use_refusal(unsigned *left)
{
    unsigned n = __atomic_load_n(left, __ATOMIC_RELAXED);
    if (n)
        __atomic_store_n(left, n - 1, __ATOMIC_RELAXED);
    return n != 0;
}

static int32_t recovery_surface(rl_window *w, void *instance, uint64_t *surface)
{
    uint64_t now = rl_clock_ns();
    __atomic_store_n(&recovery.last_surface_gap_ns, now - recovery.previous_surface_ns, __ATOMIC_RELEASE);
    recovery.previous_surface_ns = now;
    __atomic_add_fetch(&recovery.makes, 1, __ATOMIC_RELEASE);
    if (use_refusal(&recovery.reject_surface))
        return recovery.opaque ? RLVK_ERROR_UNKNOWN : RLVK_ERROR_SURFACE_LOST_KHR;
    return rl_offscreen_backend()->vulkan_surface(w, instance, surface);
}

static rlvk_result RLVK_CALL recovery_caps(rlvk_handle phys, rlvk_handle surface, rlvk_surface_capabilities *caps)
{
    if (__atomic_exchange_n(&recovery.lost, false, __ATOMIC_ACQ_REL)) {
        __atomic_store_n(&recovery.reject_surface, recovery.opaque ? 5 : 1, __ATOMIC_RELAXED);
        return RLVK_ERROR_SURFACE_LOST_KHR;
    }
    rlvk_result r = recovery.caps(phys, surface, caps);
    if (r == RLVK_SUCCESS && __atomic_load_n(&recovery.zero, __ATOMIC_ACQUIRE))
        caps->currentExtent.width = caps->currentExtent.height = 0;
    __atomic_add_fetch(&recovery.reads, 1, __ATOMIC_RELEASE);
    return r;
}

static rlvk_result RLVK_CALL recovery_swapchain(rlvk_handle device, const rlvk_swapchain_create_info *info,
                                                 const void *a, rlvk_handle *swapchain)
{
    __atomic_add_fetch(&recovery.creates, 1, __ATOMIC_RELEASE);
    if (use_refusal(&recovery.reject_swapchain))
        return RLVK_ERROR_INITIALIZATION_FAILED;
    return recovery.swapchain(device, info, a, swapchain);
}

static bool recovery_observed(unsigned *counter, unsigned target)
{
    const uint64_t until = rl_clock_ns() + UINT64_C(2000000000);
    while (__atomic_load_n(counter, __ATOMIC_ACQUIRE) < target && rl_clock_ns() < until)
        usleep(1000);
    return __atomic_load_n(counter, __ATOMIC_ACQUIRE) >= target;
}

static bool recovery_presented(rl_present *p, uint64_t after, uint64_t timeout_ns)
{
    const uint64_t until = rl_clock_ns() + timeout_ns;
    rl_present_stats stats;
    do {
        rl_present_stats_get(p, &stats);
        if (stats.presented > after)
            return true;
        usleep(1000);
    } while (rl_clock_ns() < until);
    return false;
}

static int recovery_body(void *arg)
{
    const recovery_case what = *(const recovery_case *)arg;
    const rl_window_backend *original = rl_offscreen_backend();
    rlvk_dev *d = (rlvk_dev *)rl_vkdev();
    if (!T_NEED_VK(rl_vkdev_probe()) || !T_CHECK_SETUP(d && d->surfaces))
        return 0;
    rl_window *w = original->open("surface recovery", 4, 2);
    if (!T_CHECK_SETUP(w))
        return 0;
    rl_window_backend backend = *original;
    backend.vulkan_surface = recovery_surface;
    w->b = &backend;
    memset(&recovery, 0, sizeof recovery);
    recovery.opaque = what == RECOVERY_OPAQUE;
    recovery.caps = d->vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
    recovery.swapchain = d->vkCreateSwapchainKHR;
    d->vkGetPhysicalDeviceSurfaceCapabilitiesKHR = recovery_caps;
    d->vkCreateSwapchainKHR = recovery_swapchain;
    rl_present *p = rl_window_presenter(w);
    int count = 0, *failures = &count;
    uint8_t *before = NULL, *expected = NULL;
    if (!T_CHECK_SETUP(p))
        goto done;
    uint8_t pending[sizeof g_frame];
    for (size_t i = 0; i < sizeof pending; i++)
        pending[i] = g_frame[sizeof pending - 1 - i];
    uint32_t baseline_w = 0, baseline_h = 0;
    rl_present_frame(p, pending, 4, 2, 4, 2, true, 4, 2, NULL);
    expected = rl_present_capture(p, 4500, &baseline_w, &baseline_h);
    if (!T_CHECK_SETUP(expected && baseline_w == 4 && baseline_h == 2))
        goto done;
    rl_present_frame(p, g_frame, 4, 2, 4, 2, true, 4, 2, NULL);
    before = rl_present_capture(p, 4500, &baseline_w, &baseline_h);
    if (!T_CHECK_SETUP(before && baseline_w == 4 && baseline_h == 2 && memcmp(before, expected, 4 * 2 * 4) != 0))
        goto done;
    rl_present_stats stats;
    rl_present_stats_get(p, &stats);
    const unsigned reads = __atomic_load_n(&recovery.reads, __ATOMIC_ACQUIRE);
    const unsigned creates = __atomic_load_n(&recovery.creates, __ATOMIC_ACQUIRE);
    if (what == RECOVERY_LOST_SURFACE || what == RECOVERY_OPAQUE) {
        __atomic_store_n(&recovery.lost, true, __ATOMIC_RELEASE);
    } else if (what == RECOVERY_SWAPCHAIN) {
        __atomic_store_n(&recovery.reject_swapchain, 3, __ATOMIC_RELAXED);
    } else if (what == RECOVERY_CLOSE || what == RECOVERY_PAUSE) {
        __atomic_store_n(&recovery.reject_swapchain, 100, __ATOMIC_RELAXED);
    } else {
        __atomic_store_n(&recovery.zero, true, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&w->generation, 1, __ATOMIC_RELEASE);
    rl_present_frame(p, pending, 4, 2, 4, 2, true, 4, 2, NULL);
    if (what == RECOVERY_ZERO_EXTENT || what == RECOVERY_MINIMIZED) {
        EXPECT(recovery_observed(&recovery.reads, reads + 1));
        if (what == RECOVERY_MINIMIZED) {
            usleep(1200000);
            EXPECT(__atomic_load_n(&recovery.reads, __ATOMIC_ACQUIRE) <= reads + 8);
            EXPECT(__atomic_load_n(&recovery.creates, __ATOMIC_ACQUIRE) == creates);
        }
        __atomic_store_n(&recovery.zero, false, __ATOMIC_RELEASE);
    } else if (what == RECOVERY_CLOSE || what == RECOVERY_PAUSE) {
        EXPECT(recovery_observed(&recovery.creates, creates + 2));
        if (what == RECOVERY_CLOSE)
            goto done;
        rl_present_surface(p, false);
        unsigned paused = __atomic_load_n(&recovery.creates, __ATOMIC_ACQUIRE);
        usleep(350000);
        EXPECT(__atomic_load_n(&recovery.creates, __ATOMIC_ACQUIRE) == paused);
        __atomic_store_n(&recovery.reject_swapchain, 0, __ATOMIC_RELAXED);
        rl_present_surface(p, true);
    }
    EXPECT(recovery_presented(p, stats.presented, what == RECOVERY_OPAQUE ? UINT64_C(8000000000) : UINT64_C(4500000000)));
    uint32_t width = 0, height = 0;
    uint8_t *pixels = rl_present_capture(p, 4500, &width, &height);
    EXPECT(pixels && width == 4 && height == 2 && !memcmp(expected, pixels, width * height * 4));
    free(pixels);
    if (what == RECOVERY_LOST_SURFACE)
        EXPECT(__atomic_load_n(&recovery.makes, __ATOMIC_ACQUIRE) >= 3);
    if (what == RECOVERY_OPAQUE) {
        EXPECT(__atomic_load_n(&recovery.makes, __ATOMIC_ACQUIRE) == 7);
        EXPECT(__atomic_load_n(&recovery.last_surface_gap_ns, __ATOMIC_ACQUIRE) >= UINT64_C(1800000000));
    }
done:
    free(before);
    free(expected);
    original->close(w);
    w->b = original;
    d->vkGetPhysicalDeviceSurfaceCapabilitiesKHR = recovery.caps;
    d->vkCreateSwapchainKHR = recovery.swapchain;
    return count;
}

static void run_recovery(recovery_case what)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("picture.filter", "nearest") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.upscaler", "off") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    int rc = rl_window_main(recovery_body, &what);
    rl_window_set_backend(NULL);
    rl_settings_reset();
    CHECK_EQ(rc, 0);
}

TEST(vulkan_recovers_after_zero_extent_without_window_event) { run_recovery(RECOVERY_ZERO_EXTENT); }
TEST(vulkan_retries_transient_swapchain_creation) { run_recovery(RECOVERY_SWAPCHAIN); }
TEST(vulkan_retries_surface_creation_after_surface_loss) { run_recovery(RECOVERY_LOST_SURFACE); }
TEST(vulkan_minimized_window_does_not_spin_and_recovers) { run_recovery(RECOVERY_MINIMIZED); }
TEST(vulkan_closes_while_surface_is_retrying) { run_recovery(RECOVERY_CLOSE); }
TEST(vulkan_pauses_and_resumes_a_surface_retry) { run_recovery(RECOVERY_PAUSE); }
TEST(vulkan_opaque_surface_recovers_after_the_fast_retries_without_an_event) { run_recovery(RECOVERY_OPAQUE); }

#if defined(__linux__) && defined(__x86_64__)
#if RL_HAVE_SCREENFX
static bool screenfx_fixture(char *path, size_t size)
{
    static const char shader[] =
        "#version 450\n"
        "layout(push_constant) uniform Push { uint FrameCount; } params;\n"
        "layout(std140, set=0, binding=0) uniform UBO { mat4 MVP; } global;\n"
        "#pragma stage vertex\n"
        "layout(location=0) in vec4 Position;\n"
        "layout(location=1) in vec2 TexCoord;\n"
        "layout(location=0) out vec2 uv;\n"
        "void main() { gl_Position = global.MVP * Position; uv = TexCoord; }\n"
        "#pragma stage fragment\n"
        "layout(location=0) in vec2 uv;\n"
        "layout(location=0) out vec4 color;\n"
        "layout(set=0, binding=1) uniform sampler2D OriginalHistory1;\n"
        "void main() { color = vec4(0.0, texture(OriginalHistory1, uv).r, float(params.FrameCount) / 16.0, 1.0); }\n";
    int n = snprintf(path, size, "%s/frame.slang", getenv("XDG_DATA_HOME"));
    if (n < 0 || (size_t)n >= size)
        return false;
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    bool ok = fwrite(shader, 1, sizeof shader - 1, f) == sizeof shader - 1;
    return fclose(f) == 0 && ok;
}

static void screenfx_temporal_checks(rl_present *p, uint32_t w, uint32_t h, int *failures)
{
    char preset[1024];
    if (!T_CHECK_SETUP(screenfx_fixture(preset, sizeof preset)))
        return;
    EXPECT(rl_settings_set("picture.screen_shader", preset) == RL_SETTING_OK);
    uint32_t bw = 0, bh = 0;
    uint8_t *prev = capture(p, &bw, &bh);
    if (!T_CHECK_SETUP(prev && bw == w && bh == h)) {
        free(prev);
        return;
    }
    uint8_t *next = rl_present_capture(p, 5000, &bw, &bh);
    if (T_CHECK_SETUP(next && bw == w && bh == h)) {
        const uint8_t *a = px(prev, w, 12, 35), *b = px(next, w, 12, 35);
        EXPECT(b[0] == 0 && b[1] == 255 && b[2] - a[2] == 16);
    }
    free(next);
    free(prev);
    uint8_t resized[8 * 4 * 3];
    memset(resized, 0, sizeof resized);
    rl_present_frame(p, resized, 8, 4, 8, 4, true, w, h, NULL);
    next = rl_present_capture(p, 5000, &bw, &bh);
    if (T_CHECK_SETUP(next && bw == w && bh == h)) {
        const uint8_t *b = px(next, w, 12, 35);
        EXPECT(b[0] == 0 && b[1] == 0 && b[2] <= 16);
    }
    free(next);
}

static void screenfx_check_validation(const char *log)
{
    FILE *f = fopen(log, "r");
    if (!f) {
        CHECK(!getenv("RELIFT_TEST_REQUIRE_SCREENFX_VALIDATION"));
        return;
    }
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, "Validation Error")) {
            fputs(line, stderr);
            CHECK(false);
        }
    }
    CHECK(!ferror(f));
    fclose(f);
}
#endif

#if RL_HAVE_SCREENFX
static bool screenfx_focus(const char *label)
{
    char title[128], rows[64][128];
    uint32_t n = rl_menu_test_rows(title, sizeof title, rows, 64);
    for (uint32_t i = 0; i < n; i++) {
        int focus = rl_menu_test_focus();
        if (focus >= 0 && (uint32_t)focus < n && !strcmp(label, rows[focus]))
            return true;
        rl_menu_nav(RL_MENU_DOWN);
    }
    return false;
}

static void screenfx_menu_shots(const char *dir, int *failures)
{
    const char *font = getenv("RELIFT_TEST_SCREENFX_FONT");
    FILE *f = font ? fopen(font, "rb") : NULL;
    if (f) {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        rewind(f);
        uint8_t *data = len > 0 ? malloc((size_t)len) : NULL;
        if (data && fread(data, 1, (size_t)len, f) == (size_t)len)
            rl_wu_add_font(data, (size_t)len);
        else
            free(data);
        fclose(f);
    }
    const uint32_t sizes[][2] = {{1280, 800}, {390, 844}};
    for (unsigned i = 0; i < 2; i++) {
        rl_menu_view(sizes[i][0], sizes[i][1], 0);
        for (unsigned dark = 0; dark < 2; dark++) {
            rl_menu_set_dark(dark);
            EXPECT(rl_menu_show_page("Picture"));
            EXPECT(screenfx_focus("Strength"));
            uint32_t w, h;
            int32_t dirty[4];
            const uint8_t *pixels = rl_menu_pixels(&w, &h, dirty);
            char path[600];
            snprintf(path, sizeof path, "%s/runtime-%s-%s.png", dir, i ? "phone" : "desktop", dark ? "dark" : "light");
            EXPECT(pixels && w == sizes[i][0] && h == sizes[i][1] &&
                   rl_png_write_rgb(path, w, h, pixels, (size_t)w * 4, false));
        }
    }
    rl_wu_reset_fonts();
}

static void screenfx_menu_checks(int *failures)
{
    rl_menu_reset();
    rl_menu_set_game("relift", "", NULL, 0, 0);
    rl_menu_view(1280, 800, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    EXPECT(rl_menu_show_page("Picture"));
    EXPECT(rl_present_screenfx_available());
    char value[96];
    EXPECT(rl_menu_test_row_value("Strength", value, sizeof value) == 1 && !strcmp(value, "100%"));
    if (T_CHECK_SETUP(screenfx_focus("ScreenFX preset"))) {
        rl_menu_nav(RL_MENU_ACCEPT);
        char title[128], rows[64][128];
        uint32_t n = rl_menu_test_rows(title, sizeof title, rows, 64);
        static const char *const expected[] = {"Off", "Scanlines (relift)", "xBR Level 2", "HQ2x (Halphon)",
                                               "ScaleFX", "CRT (Lottes)", "LCD grid (LCD3x)"};
        unsigned found = 0;
        for (uint32_t i = 0; i < n && found < sizeof expected / sizeof expected[0]; i++)
            if (!strcmp(rows[i], expected[found]))
                found++;
        EXPECT(found == sizeof expected / sizeof expected[0]);
        if (T_CHECK_SETUP(screenfx_focus("Scanlines (relift)"))) {
            rl_menu_nav(RL_MENU_ACCEPT);
            rl_setting_text("picture.screen_shader", RL_SOURCE_ENV, value, sizeof value);
            EXPECT(!strcmp(value, "relift:scanlines"));
            EXPECT(rl_menu_show_page("Picture"));
            if (T_CHECK_SETUP(screenfx_focus("Strength"))) {
                rl_menu_nav(RL_MENU_ACCEPT);
                rl_menu_nav(RL_MENU_LEFT);
                EXPECT(rl_setting_int("picture.screen_shader_strength") == 95);
                rl_menu_nav(RL_MENU_RIGHT);
                rl_menu_nav(RL_MENU_ACCEPT);
                EXPECT(rl_setting_int("picture.screen_shader_strength") == 100);
            }
            const char *dir = getenv("RELIFT_MENU_SHOTS");
            if (dir && *dir)
                screenfx_menu_shots(dir, failures);
        }
    }
    rl_menu_reset();
    EXPECT(rl_settings_set("picture.screen_shader", "") == RL_SETTING_OK);
}
#endif

static int screenfx_body(void *arg)
{
    int *failures = arg;
    if (!T_NEED_VK(rl_vkdev_probe()))
        return 0;
    rl_present *p = rl_present_open(&g_win);
    if (!T_CHECK_SETUP(p != NULL))
        return 0;
#if RL_HAVE_SCREENFX
    screenfx_menu_checks(failures);
#else
    EXPECT(!rl_present_screenfx_available());
#endif
    g_ov = calloc((size_t)g_w * g_h, 4);
    if (!T_CHECK_SETUP(g_ov != NULL)) {
        rl_present_close(p);
        return 0;
    }
    ov_paint(200);
    for (uint32_t y = 36; y < 46; y++)
        for (uint32_t x = 12; x < 22; x++)
            memcpy(g_ov + ((size_t)y * g_w + x) * 4, (const uint8_t[4]){ 0, 0, 255, 255 }, 4);
    rl_present_overlay ov = { .place = ov_place, .pixels = ov_pixels };
    rl_present_set_overlay(p, &ov);
    uint32_t w = 0, h = 0, bw = 0, bh = 0;
    uint8_t *plain = capture(p, &w, &h);
    rl_setting_status selected = rl_settings_set("picture.screen_shader", "relift:scanlines");
    uint8_t *filtered = capture(p, &bw, &bh);
    if (T_CHECK_SETUP(plain && filtered && w == g_w && h == g_h && bw == w && bh == h)) {
#if RL_HAVE_SCREENFX
        unsigned changed = 0;
        for (uint32_t y = 30; y < 70; y++)
            for (uint32_t x = 10; x < 110; x++)
                changed += !same(px(filtered, w, x, y), px(plain, w, x, y));
        EXPECT(changed > 100);
        EXPECT(selected == RL_SETTING_OK);
        EXPECT(rl_settings_set("picture.screen_shader_strength", "0") == RL_SETTING_OK);
        uint8_t *zero = capture(p, &bw, &bh);
        EXPECT(zero && bw == w && bh == h && !memcmp(plain, zero, (size_t)w * h * 4));
        free(zero);
        EXPECT(rl_settings_set("picture.screen_shader_strength", "50") == RL_SETTING_OK);
        uint8_t *half = capture(p, &bw, &bh);
        if (T_CHECK_SETUP(half && bw == w && bh == h)) {
            unsigned blended = 0;
            for (uint32_t y = 30; y < 70; y++)
                for (uint32_t x = 10; x < 110; x++) {
                    const uint8_t *a = px(plain, w, x, y), *b = px(filtered, w, x, y), *c = px(half, w, x, y);
                    blended += c[0] > (a[0] < b[0] ? a[0] : b[0]) && c[0] < (a[0] > b[0] ? a[0] : b[0]);
                }
            EXPECT(blended > 100);
            EXPECT(same(px(half, w, 15, 40), px(plain, w, 15, 40)));
        }
        free(half);
        EXPECT(rl_settings_set("picture.screen_shader_strength", "100") == RL_SETTING_OK);
#else
        EXPECT(!memcmp(plain, filtered, (size_t)w * h * 4));
        EXPECT(selected == RL_SETTING_UNKNOWN);
#endif
        static const uint8_t blue[3] = { 0, 0, 255 };
        EXPECT(same(px(filtered, w, 205, 155), blue));
        for (uint32_t y = 36; y < 46; y++)
            EXPECT(same(px(filtered, w, 15, y), blue));
        EXPECT(same(px(filtered, w, 120, 45), px(plain, w, 120, 45)));
#if RL_HAVE_SCREENFX
        EXPECT(rl_settings_set("picture.screen_shader", "unavailable.slangp") == RL_SETTING_OK);
        uint8_t *fallback = capture(p, &bw, &bh);
        EXPECT(fallback && bw == w && bh == h && !memcmp(plain, fallback, (size_t)w * h * 4));
        free(fallback);
        EXPECT(rl_settings_set("picture.screen_shader", "") == RL_SETTING_OK);
        uint8_t *restored = capture(p, &bw, &bh);
        EXPECT(restored && bw == w && bh == h && !memcmp(plain, restored, (size_t)w * h * 4));
        free(restored);
        screenfx_temporal_checks(p, w, h, failures);
#endif
    }
    free(filtered);
    free(plain);
    rl_present_close(p);
    free(g_ov);
    g_ov = NULL;
    return 0;
}

TEST(present_screenfx_filters_picture_before_overlays_and_preserves_fallback)
{
    unsetenv(RL_WINDOW_ENV);
    T_SCOPED_DIR(data);
    if (!T_CHECK_SETUP(t_scoped_dir_make(&data, "screenfx.XXXXXX")))
        return;
    CHECK_EQ(setenv("XDG_DATA_HOME", data.path, 1), 0);
#if RL_HAVE_SCREENFX
    char log[sizeof data.path + sizeof "/validation.txt"];
    snprintf(log, sizeof log, "%s/validation.txt", data.path);
    setenv("VK_INSTANCE_LAYERS", "VK_LAYER_KHRONOS_validation", 1);
    setenv("VK_KHRONOS_VALIDATION_VALIDATE_SYNC", "true", 1);
    setenv("VK_KHRONOS_VALIDATION_REPORT_FLAGS", "error", 1);
    setenv("VK_KHRONOS_VALIDATION_DEBUG_ACTION", "VK_DBG_LAYER_ACTION_LOG_MSG", 1);
    setenv("VK_KHRONOS_VALIDATION_LOG_FILENAME", log, 1);
#endif
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!headless_device_select())
        return;
    CHECK(rl_settings_set("picture.upscaler", "off") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.aa", "off") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.filter", "sharp_bilinear") == RL_SETTING_OK);
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(screenfx_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
#if RL_HAVE_SCREENFX
    screenfx_check_validation(log);
#endif
}
#endif

static int overlay_target_body(void *arg)
{
    int *failures = arg;
    const rlvk_dev *d = rl_vkdev();
    if (!T_CHECK_SETUP(d && d->surfaces))
        return 0;
    uint64_t surface = 0;
    if (h_surface(&g_win, (void *)(uintptr_t)d->instance, &surface) != RLVK_SUCCESS || !surface) {
        t_fail(__FILE__, __LINE__, "create headless surface", 0, 0, 0);
        return 0;
    }
    uint32_t supported = 0;
    rlvk_result result = d->vkGetPhysicalDeviceSurfaceSupportKHR(d->phys, d->family, surface, &supported);
    d->vkDestroySurfaceKHR(d->instance, surface, NULL);
    if (result != RLVK_SUCCESS) {
        t_fail(__FILE__, __LINE__, "query headless surface support", 0, 0, 0);
        return 0;
    }
    if (!T_CHECK_SETUP(supported))
        return 0;
    rl_present *p = rl_present_open(&g_win);
    if (!p) {
        t_fail(__FILE__, __LINE__, "open headless presenter", 0, 0, 0);
        return 0;
    }
    g_ov_empty = true;
    rl_present_overlay ov = { .place = ov_place, .pixels = ov_pixels };
    rl_present_set_overlay(p, &ov);
    uint32_t w = 0, h = 0;
    uint8_t *pixels = capture(p, &w, &h);
    EXPECT(pixels != NULL);
    free(pixels);
    rl_present_close(p);
    g_ov_empty = false;
    rl_sceneup_window(&w, &h);
    EXPECT(w == (uint32_t)g_ov_place[2] && h == (uint32_t)g_ov_place[3]);
    return 0;
}

TEST(present_upscale_target_follows_overlay_picture)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!headless_device_select())
        return;
    CHECK(rl_settings_set("picture.upscaler", "fsr1") == RL_SETTING_OK);
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(overlay_target_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

TEST(present_publishes_the_fitted_picture_without_a_window_post_pass)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    if (!headless_device_select())
        return;
    CHECK(rl_settings_set("picture.upscaler", "dlss") == RL_SETTING_OK);
    setenv("RELIFT_STRETCH_UPSCALE", "0", 1);
    rl_upscale_in_frame();
    rl_post_gpu_target(0, 0);
    CHECK(!rl_post_gpu_wanted());
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(overlay_target_body, &failures), 0);
    rl_upscale_set_in_frame(false);
    unsetenv("RELIFT_STRETCH_UPSCALE");
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

static int stretch_body(void *arg)
{
    int *failures = arg;
    setenv("RELIFT_STRETCH_UPSCALE", "0", 1);
    rl_present *p = rl_present_open(&g_win);
    if (!p) {
        unsetenv("RELIFT_STRETCH_UPSCALE");
        printf("    (no Vulkan with headless surfaces: the swapchain is not run)\n");
        return 0;
    }
    rl_upscale_in_frame();
    uint32_t fw = 0, fh = 0, pw = 0, ph = 0;
    uint8_t *plain = capture(p, &pw, &ph);
    rl_present_close(p);
    unsetenv("RELIFT_STRETCH_UPSCALE");
    p = rl_present_open(&g_win);
    uint8_t *filtered = p ? capture(p, &fw, &fh) : NULL;
    if (p)
        rl_present_close(p);
    rl_upscale_set_in_frame(false);
    EXPECT(plain && filtered && fw == pw && fh == ph);
    if (plain && filtered && fw == pw && fh == ph)
        EXPECT(memcmp(plain, filtered, (size_t)fw * fh * 4) != 0);
    free(filtered);
    free(plain);
    return 0;
}

TEST(present_upscales_a_large_stretch_after_in_frame_upscale)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!headless_device_select())
        return;
    CHECK(rl_settings_set("picture.upscaler", "auto") == RL_SETTING_OK);
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(stretch_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

TEST(present_headless_swapchain_shows_frames)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!headless_device_select())
        return;
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

/** @brief Stripes 8 px wide, moved right by shift, in a w by h RGBA picture. */
static void stripes(uint8_t *rgba, uint32_t w, uint32_t h, uint32_t shift)
{
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *q = rgba + ((size_t)y * w + x) * 4;
            uint32_t v = ((x + 64 - shift) / 8) & 1 ? 200u : 40u;
            q[0] = (uint8_t)v;
            q[1] = (uint8_t)(255 - v);
            q[2] = (uint8_t)(x * 4);
            q[3] = 255;
        }
}

/**
 * @brief Plays the upscaler call of a frame that pans right by shift pixels: a motion field from motion vectors of
 * -shift (each pixel was shift to the left the frame before), recorded on the core's device as a guest layer does.
 */
static bool pan_field(uint32_t w, uint32_t h, float shift)
{
    const rlvk_dev *d = rl_vkdev();
    rl_post_device dev = { .instance = (uint64_t)d->instance,
                           .physical_device = (uint64_t)d->phys,
                           .device = (uint64_t)d->device,
                           .queue = (uint64_t)d->guest_queue,
                           .queue_family = d->family };
    rlvk_gipa_fn gdpa = (rlvk_gipa_fn)d->gipa(d->instance, "vkGetDeviceProcAddr");
    memcpy(&dev.get_device_proc_addr, &gdpa, sizeof gdpa);
    rl_ffx_vk vk;
    rl_ffx_image mv = { 0 }, depth = { 0 };
    if (!rl_ffx_vk_load(&vk, &dev, "test") || !rl_ffx_image_new(&vk, 103 /* R32G32_SFLOAT */, w, h, 1, &mv) ||
        !rl_ffx_image_new(&vk, 100 /* R32_SFLOAT */, w, h, 1, &depth))
        return false;
    rlvk_handle pool = 0, cmd = 0, fence = 0;
    rlvk_command_pool_create_info pi = { .sType = RLVK_ST_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = d->family };
    d->vkCreateCommandPool(d->device, &pi, NULL, &pool);
    rlvk_command_buffer_allocate_info ai = {
        .sType = RLVK_ST_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1
    };
    d->vkAllocateCommandBuffers(d->device, &ai, &cmd);
    rlvk_fence_create_info fi = { .sType = RLVK_ST_FENCE_CREATE_INFO };
    d->vkCreateFence(d->device, &fi, NULL, &fence);
    rlvk_command_buffer_begin_info bi = { .sType = RLVK_ST_COMMAND_BUFFER_BEGIN_INFO };
    d->vkBeginCommandBuffer(cmd, &bi);
    rlvk_handle imgs[2] = { mv.image, depth.image };
    for (int i = 0; i < 2; i++) {
        rlvk_image_memory_barrier b = {
            .sType = RLVK_ST_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = RLVK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = RLVK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = RLVK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = RLVK_QUEUE_FAMILY_IGNORED,
            .image = imgs[i],
            .subresourceRange = { RLVK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        d->vkCmdPipelineBarrier(cmd, RLVK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, RLVK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL,
                                0, NULL, 1, &b);
    }
    rl_ffx_clear(&vk, (uint64_t)cmd, mv.image, -shift, 0.0f);
    rl_ffx_clear(&vk, (uint64_t)cmd, depth.image, 0.5f, 0.0f);
    rl_ffx_barrier(&vk, (uint64_t)cmd, RLVK_PIPELINE_STAGE_TRANSFER_BIT, RLVK_ACCESS_TRANSFER_WRITE_BIT,
                   RLVK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, RLVK_ACCESS_SHADER_READ_BIT);
    rl_upscale_inputs in = {
        .depth = { .handle = (uint64_t)depth.view, .width = w, .height = h },
        .depth_inverted = true,
        .motion = { .handle = (uint64_t)mv.view, .width = w, .height = h },
        .motion_scale = { 1.0f, 1.0f },
        .in = { 0, 0, w, h },
        .out_rect = { 0, 0, w, h },
        .out = { .handle = 1, .width = w, .height = h },
    };
    uint64_t before = rl_fg_latest();
    rl_fg_capture(&dev, (uint64_t)cmd, &in);
    d->vkEndCommandBuffer(cmd);
    rlvk_submit_info si = { .sType = RLVK_ST_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    rl_vkdev_guest_queue_lock();
    bool ok = d->checked_QueueSubmit(d->guest_queue, 1, &si, fence) == RLVK_SUCCESS;
    rl_vkdev_guest_queue_unlock();
    ok = ok && d->checked_WaitForFences(d->device, 1, &fence, 1, ~(uint64_t)0) == RLVK_SUCCESS;
    rl_fg_capture_retire_slot(0);
    d->vkDestroyFence(d->device, fence, NULL);
    d->vkDestroyCommandPool(d->device, pool, NULL);
    rl_ffx_image_free(&vk, &mv);
    rl_ffx_image_free(&vk, &depth);
    return ok && rl_fg_latest() != before;
}

/** @brief The capture of draw n (present.capture names it present-<frame>-d<n>.png), loaded; NULL when missing. */
static uint8_t *pc_draw(uint64_t n, uint32_t *w, uint32_t *h)
{
    DIR *dir = opendir(pc_folder());
    char want[32], path[1024] = "";
    snprintf(want, sizeof want, "-d%06llu.png", (unsigned long long)n);
    for (struct dirent *e; dir && (e = readdir(dir));)
        if (!strncmp(e->d_name, "present-", 8) && strstr(e->d_name, want))
            snprintf(path, sizeof path, "%s/%s", pc_folder(), e->d_name);
    if (dir)
        closedir(dir);
    return path[0] ? pc_load(path, w, h) : NULL;
}

/** @brief Removes the capture folder and its pictures. */
static void pc_clean(void)
{
    DIR *dir = opendir(pc_folder());
    for (struct dirent *e; dir && (e = readdir(dir));)
        if (!strncmp(e->d_name, "present-", 8)) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", pc_folder(), e->d_name);
            unlink(path);
        }
    if (dir)
        closedir(dir);
    char parent[512];
    snprintf(parent, sizeof parent, "%s", pc_folder());
    rmdir(parent);
    *strrchr(parent, '/') = 0;
    rmdir(parent);
}

/** @brief The test's frame clock (rl_present_test_clock): the time the test sets, nothing else moves it. */
static uint64_t g_fg_now;
static uint64_t fg_clock(void) { return __atomic_load_n(&g_fg_now, __ATOMIC_ACQUIRE); }

/** @brief Synchronize on completed draws, not the speed of a cold driver's first shader compile.
 * The guest clock controls the intervals under test. The runner's watchdog bounds a missing draw. */
static uint64_t wait_for_draws(rl_present *p, unsigned count)
{
    rl_present_stats stats = { 0 };
    do {
        rl_sleep_ns(1000000);
        rl_present_stats_get(p, &stats);
    } while (stats.presented < count);
    return stats.presented;
}

/** @brief A burst after a slower stretch puts several inputs between successive display samples. */
static int grid_burst_body(void *arg)
{
    int *failures = arg;
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b && b->open ? b->open("grid", 64, 32) : NULL;
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    if (p) {
        static uint8_t rgba[64 * 32 * 4];
        rl_present_test_clock(fg_clock);
        __atomic_store_n(&g_fg_now, rl_clock_ns(), __ATOMIC_RELEASE);
        /* Eight gaps establish the slower grid. Then no draw is due for several inputs, but
         * the producer must still be able to acquire a slot for the next frame. */
        for (int i = 0; i < 16; i++) {
            rl_present_slot s;
            bool got = rl_present_slot_begin(p, 64, 32, &s);
            EXPECT(got);
            if (!got)
                break;
            EXPECT(fill_slot(&s, rgba, 64, 32));
            __atomic_add_fetch(&g_fg_now, i <= 8 ? 34000000 : 1000000, __ATOMIC_ACQ_REL);
            rl_present_slot_end(p, &s, 64, 32);
            if (i <= 8) {
                uint32_t w, h;
                uint8_t *pixels = rl_present_capture(p, 5000, &w, &h);
                EXPECT(pixels != NULL);
                free(pixels);
            } else {
                rl_sleep_ns(10000000);
            }
        }
    } else {
        printf("    (no Vulkan with headless surfaces: the presenter is not run)\n");
    }
    if (win)
        b->close(win);
    rl_present_test_clock(NULL);
    return 0;
}

TEST(presenter_recycles_slots_between_display_samples)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("video.present_mode", "fifo") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation", "off") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    int failures = 0;
    CHECK_EQ(rl_window_main(grid_burst_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

static int fg_off_retention_body(void *arg)
{
    if (!T_NEED_VK(rl_vkdev_probe()))
        return 0;
    int *failures = arg;
    enum { W = 64, H = 32, FRAMES = 24 };
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b && b->open ? b->open("FG-off retention", W, H) : NULL;
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    EXPECT(p != NULL);
    if (!p) {
        if (win)
            b->close(win);
        return 0;
    }
    rl_present_test_clock(fg_clock);
    uint64_t start = rl_clock_ns();
    unsigned submitted = 0;
    rl_present_stats stats = { 0 };
    for (unsigned i = 1; i <= FRAMES; i++) {
        uint8_t rgba[W * H * 4];
        memset(rgba, (int)i * 8, sizeof rgba);
        for (unsigned k = 3; k < sizeof rgba; k += 4)
            rgba[k] = 255;
        rl_present_slot s;
        bool got = rl_present_slot_begin(p, W, H, &s);
        EXPECT(got);
        if (!got)
            break;
        bool filled = fill_slot(&s, rgba, W, H);
        EXPECT(filled);
        if (!filled) {
            rl_present_slot_abort(p, &s);
            break;
        }
        __atomic_store_n(&g_fg_now, start + i * UINT64_C(1000000000) / 30, __ATOMIC_RELEASE);
        rl_present_slot_end(p, &s, W, H);
        submitted++;

        uint64_t deadline = rl_clock_ns() + UINT64_C(2000000000);
        do {
            rl_present_stats_get(p, &stats);
            if (stats.presented >= i)
                break;
            rl_sleep_ns(1000000);
        } while (rl_clock_ns() < deadline);
        if (stats.presented != i) {
            fprintf(stderr, "    %s Hz: source frame %u was not presented once (total %llu)\n",
                    getenv("RELIFT_OFFSCREEN_HZ"), i, (unsigned long long)stats.presented);
            break;
        }
    }
    EXPECT(submitted == FRAMES && stats.presented == FRAMES && stats.replaced == 0);
    b->close(win);
    rl_present_test_clock(NULL);

    for (unsigned i = 1; i <= FRAMES; i++) {
        uint32_t w = 0, h = 0;
        uint8_t *pixels = pc_draw(i, &w, &h);
        size_t center = ((size_t)(H / 2) * W + W / 2) * 4;
        bool tagged = pixels && w == W && h == H && pixels[center] == i * 8;
        free(pixels);
        EXPECT(tagged);
        if (!tagged)
            break;
    }
    uint32_t w, h;
    uint8_t *extra = pc_draw(FRAMES + 1, &w, &h);
    EXPECT(extra == NULL);
    free(extra);
    pc_clean();
    return 0;
}

TEST(framegen_off_presents_every_source_frame_on_divisor_and_non_divisor_displays)
{
    const char *hz[] = { "164.96", "144", "120", "60" };
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("present.capture", pc_folder()) == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.filter", "integer") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.present_mode", "fifo") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation", "off") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    for (size_t i = 0; i < sizeof hz / sizeof hz[0]; i++) {
        setenv("RELIFT_OFFSCREEN_HZ", hz[i], 1);
        int failures = 0;
        CHECK_EQ(rl_window_main(fg_off_retention_body, &failures), 0);
        CHECK_EQ(failures, 0);
    }
    unsetenv("RELIFT_OFFSCREEN_HZ");
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

/** @brief framegen_body's choice: the second game frame this long after the first, by the test's clock. */
static uint64_t g_fg_gap;
static unsigned g_fg_refused;

/**
 * @brief Frame generation through the presenter on the offscreen backend: two game frames g_fg_gap apart by a fixed
 * clock, the second with a pan's motion field. Under RL_FG_HITCH_NS: the first, a made frame half way, then the second
 * unchanged. At or over it: a hitch, the two game frames and no made frame.
 */
static int framegen_body(void *arg)
{
    int *failures = arg;
    enum { W = 64, H = 32, SHIFT = 8 };
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b && b->open ? b->open("framegen", W, H) : NULL;
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    if (!p) {
        printf("    (no Vulkan with headless surfaces: the presenter is not run)\n");
        if (win)
            b->close(win);
        return 0;
    }
    static uint8_t a[W * H * 4], c[W * H * 4];
    stripes(a, W, H, 0);
    stripes(c, W, H, SHIFT);
    rl_present_set_fit(p, true);
    rl_present_test_clock(fg_clock);
    __atomic_store_n(&g_fg_now, rl_clock_ns(), __ATOMIC_RELEASE);
    rl_present_slot s;
    EXPECT(rl_present_slot_begin(p, W, H, &s) && fill_slot(&s, a, W, H));
    s.fg_hud_refused = g_fg_refused == 1;
    rl_present_slot_end(p, &s, W, H);
    /* Mailbox presentation can replace the first frame if both are posted before the worker runs. */
    EXPECT(wait_for_draws(p, 1) == 1);
    EXPECT(pan_field(W, H, (float)SHIFT));
    EXPECT(rl_present_slot_begin(p, W, H, &s) && fill_slot(&s, c, W, H));
    /* The first draw has established the swapchain. Even a BGRA surface must leave the slot RGBA. */
    EXPECT(s.format == RLVK_FORMAT_R8G8B8A8_UNORM);
    __atomic_add_fetch(&g_fg_now, g_fg_gap, __ATOMIC_ACQ_REL);
    s.fg_hud_refused = g_fg_refused == 2;
    rl_present_slot_end(p, &s, W, H);
    bool hitch = g_fg_gap >= (uint64_t)RL_FG_HITCH_NS;
    bool skip = hitch || g_fg_refused;
    unsigned expected = skip ? 2 : 3;
    EXPECT(wait_for_draws(p, expected) == expected);
    b->close(win);
    rl_present_test_clock(NULL);
    uint32_t w = 0, h = 0;
    uint8_t *d1 = pc_draw(1, &w, &h), *d2 = pc_draw(2, &w, &h), *d3 = pc_draw(3, &w, &h), *d4 = pc_draw(4, &w, &h);
    uint8_t *last_d = skip ? d2 : d3;
    EXPECT(d1 && last_d && (skip ? !d3 : !d4) && w == W && h == H);
    int first = 0, made = 0, last = 0;
    static uint8_t half[W * H * 4];
    stripes(half, W, H, SHIFT / 2);
    for (uint32_t y = 0; d1 && last_d && y < H; y++)
        for (uint32_t x = SHIFT; x < W - SHIFT; x++) {
            size_t i = ((size_t)y * W + x) * 4;
            first += memcmp(d1 + i, a + i, 3) != 0;
            if (!skip && d2)
                made += abs((int)d2[i] - (int)half[i]) > 2 || abs((int)d2[i + 1] - (int)half[i + 1]) > 2;
            last += memcmp(last_d + i, c + i, 3) != 0;
        }
    printf("    framegen through the presenter, frames %.0f ms apart: pixels off in the first game frame %d, the made "
           "frame %d%s, the second game frame %d\n",
           (double)g_fg_gap / 1e6, first, made, hitch ? " (none: a hitch)" : g_fg_refused ? " (none: HUD refused)" : "", last);
    EXPECT(first == 0 && made == 0 && last == 0);
    free(d1);
    free(d2);
    free(d3);
    free(d4);
    pc_clean();
    return 0;
}

/** @brief Runs framegen_body with the second game frame gap ns after the first. */
static void framegen_run(uint64_t gap, unsigned refused)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("present.capture", pc_folder()) == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.filter", "integer") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation", "2x") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    g_fg_gap = gap;
    g_fg_refused = refused;
    int failures = 0;
    CHECK_EQ(rl_window_main(framegen_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_fg_reset();
    rl_settings_reset();
}

TEST(framegen_presenter_shows_a_made_frame_between_two_game_frames) { framegen_run(16000000, 0); }

TEST(framegen_r158_presenter_does_not_make_frames_next_to_refused_hud)
{
    framegen_run(16000000, 1);
    framegen_run(16000000, 2);
}

/** @brief Three real slots: the first pair seeds DLSS, the second must record a midpoint. */
static int dlss_bgra_body(void *arg)
{
    int *failures = arg;
    enum { W = 128, H = 64 };
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b && b->open ? b->open("DLSS slots", W, H) : NULL;
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    EXPECT(p != NULL);
    if (!p) {
        if (win)
            b->close(win);
        return 0;
    }
    rl_present_test_clock(fg_clock);
    __atomic_store_n(&g_fg_now, rl_clock_ns(), __ATOMIC_RELEASE);
    uint8_t pixels[W * H * 4], got[W * H * 4];
    for (unsigned i = 0; i < 3; i++) {
        stripes(pixels, W, H, i * 4);
        EXPECT(pan_field(W, H, 4.0f));
        rl_present_slot s;
        bool acquired = rl_present_slot_begin(p, W, H, &s);
        EXPECT(acquired);
        if (!acquired)
            break;
        EXPECT(s.format == RLVK_FORMAT_R8G8B8A8_UNORM);
        bool filled = fill_slot(&s, pixels, W, H);
        EXPECT(filled);
        if (!filled) {
            rl_present_slot_abort(p, &s);
            break;
        }
        __atomic_add_fetch(&g_fg_now, 16000000, __ATOMIC_ACQ_REL);
        rl_present_slot_end(p, &s, W, H);
        /* Don't let the mailbox replace a frame. Closing joins the worker after the last pair. */
        wait_for_draws(p, i + 1);
    }
    b->close(win);
    rl_present_test_clock(NULL);
    /* Seed draws only the original. The next pair draws the midpoint then the third original through BGRA. */
    uint32_t w = 0, h = 0;
    uint8_t *shown = pc_draw(4, &w, &h);
    EXPECT(shown && w == W && h == H && !memcmp(shown, pixels, sizeof pixels));
    free(shown);
    /* The fake saves its arguments. The vendor images live until rl_fg_reset, after the presenter joins. */
    rl_fg_vendor_frame frames[3];
    FILE *file = fopen(getenv("RELIFT_TEST_FG_FRAMES"), "rb");
    size_t n = file ? fread(frames, sizeof frames[0], 3, file) : 0;
    if (file)
        fclose(file);
    EXPECT(n == 2);
    if (n == 2) {
        const rl_fg_vendor_frame *last = &frames[1];
        EXPECT(frames[0].reset && !last->reset && last->id == frames[0].id + 1);
        EXPECT(frames[0].color_format == RLVK_FORMAT_R8G8B8A8_UNORM && last->color_format == frames[0].color_format);
        EXPECT(last->width == W && last->height == H && last->color && last->real_depth && last->motion_uv);
        if (last->color && last->width == W && last->height == H) {
            bool read = transfer_picture(last->color, NULL, got, W, H);
            EXPECT(read && !memcmp(got, pixels, sizeof pixels));
            if (read)
                printf("    DLSS seed + midpoint: colour format %d, first RGBA %u %u %u %u, %zu bytes compared\n",
                       last->color_format, got[0], got[1], got[2], got[3], sizeof pixels);
        }
    }
    pc_clean();
    return 0;
}

TEST(framegen_presenter_blits_rgba_slots_to_a_bgra_swapchain)
{
    if (!getenv("RELIFT_TEST_VENDOR_LOG") || !getenv("RELIFT_TEST_FG_FRAMES"))
        return;
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("present.capture", pc_folder()) == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.upscaler", "off") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation", "2x") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation_method", "dlssg") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    rl_offscreen_test_bgra(true);
    int failures = 0;
    int rc = rl_window_main(dlss_bgra_body, &failures);
    rl_offscreen_test_bgra(false);
    rl_window_set_backend(NULL);
    rl_fg_reset();
    rl_settings_reset();
    CHECK_EQ(rc, 0);
    CHECK_EQ(failures, 0);
}

TEST(framegen_presenter_makes_no_frame_across_a_hitch) { framegen_run((uint64_t)RL_FG_HITCH_NS + 50000000, 0); }

/** @brief With interpolation off, non-divisor source frames are all presented, and the previous
 * source slot must retire when the next frame is drawn. Since 93678eff2, interpolation-off cadence
 * only accepts near-divisor rates, which the presenter leaves off its fixed grid, so this case cannot skip. */
static int source_frame_retires_previous_slot_body(void *arg)
{
    int *failures = arg;
    enum { W = 64, H = 32 };
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b->open("cadence", W, H);
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    if (!p) {
        printf("    (no Vulkan with headless surfaces: the presenter is not run)\n");
        if (win)
            b->close(win);
        return 0;
    }
    rl_present_test_clock(fg_clock);
    __atomic_store_n(&g_fg_now, rl_clock_ns(), __ATOMIC_RELEASE);
    uint8_t pixels[W * H * 4] = { 0 };
    rl_present_stats stats;
    for (unsigned i = 1; i <= 9; i++) {
        rl_present_slot s;
        bool got = rl_present_slot_begin(p, W, H, &s);
        EXPECT(got);
        if (!got)
            break;
        EXPECT(fill_slot(&s, pixels, W, H));
        __atomic_add_fetch(&g_fg_now, 34000000, __ATOMIC_ACQ_REL);
        rl_present_slot_end(p, &s, W, H);
        if (i == 9)
            break;
        uint64_t until = rl_clock_ns() + 2000000000ull;
        do {
            rl_present_stats_get(p, &stats);
            if (stats.presented >= i)
                break;
            rl_sleep_ns(1000000);
        } while (rl_clock_ns() < until);
        EXPECT(stats.presented == i);
    }
    rl_present_slot spare[3];
    unsigned got = 0;
    while (got < 3 && rl_present_slot_begin(p, W, H, &spare[got]))
        got++;
    EXPECT(got == 3);
    EXPECT(wait_for_draws(p, 9) == 9);
    rl_present_stats_get(p, &stats);
    EXPECT(stats.presented == 9 && stats.replaced == 0);
    while (got)
        rl_present_slot_abort(p, &spare[--got]);
    b->close(win);
    rl_present_test_clock(NULL);
    return 0;
}

TEST(a_source_frame_releases_the_previous_gpu_slot)
{
    setenv("RELIFT_OFFSCREEN_HZ", "120", 1);
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("video.present_mode", "fifo") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation", "off") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    int failures = 0;
    CHECK_EQ(rl_window_main(source_frame_retires_previous_slot_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

/** @brief At 120 Hz the display grid would show four pictures per 30 Hz input. FSR 3 makes only one
 * midpoint; don't replace the original or fill intervening vblanks with copies. */
static int fsr3_pairs_body(void *arg)
{
    int *failures = arg;
    enum { W = 64, H = 32, PAIRS = 14 };
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b && b->open ? b->open("fsr3", W, H) : NULL;
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    if (!p) {
        if (win)
            b->close(win);
        return 0;
    }
    rl_present_test_clock(fg_clock);
    __atomic_store_n(&g_fg_now, rl_clock_ns(), __ATOMIC_RELEASE);
    uint64_t presented = 0;
    for (unsigned i = 0; i <= PAIRS; i++) {
        uint8_t pixels[W * H * 4];
        stripes(pixels, W, H, (int)i);
        rl_present_slot s;
        EXPECT(pan_field(W, H, 1.f));
        EXPECT(rl_present_slot_begin(p, W, H, &s) && fill_slot(&s, pixels, W, H));
        __atomic_add_fetch(&g_fg_now, 33333333, __ATOMIC_ACQ_REL);
        rl_present_slot_end(p, &s, W, H);
        presented = wait_for_draws(p, 1 + 2 * i);
        if (presented != 1 + 2 * i)
            break;
    }
    printf("    FSR 3: %llu pictures for %d inputs at 30 Hz on 120 Hz\n", (unsigned long long)presented, PAIRS + 1);
    EXPECT(presented == 1 + 2 * PAIRS);
    b->close(win);
    rl_present_test_clock(NULL);
    return 0;
}

#ifndef __ANDROID__
static int real_skipped_frame_body(void *arg)
{
    if (!T_NEED_VK(rl_vkdev_probe()))
        return 0;
    int *failures = arg;
    enum { W = 64, H = 32 };
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b->open("skipped grid", W, H);
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    EXPECT(p != NULL);
    if (!p) {
        if (win)
            b->close(win);
        return 0;
    }
    rl_present_test_clock(fg_clock);
    __atomic_store_n(&g_fg_now, rl_clock_ns(), __ATOMIC_RELEASE);
    uint8_t pixels[W * H * 4] = { 0 };
    for (unsigned i = 0; i < 11; i++) {
        rl_present_slot slot;
        bool got = rl_present_slot_begin(p, W, H, &slot);
        EXPECT(got);
        if (!got)
            goto done;
        EXPECT(fill_slot(&slot, pixels, W, H));
        __atomic_add_fetch(&g_fg_now, 34000000, __ATOMIC_ACQ_REL);
        rl_present_slot_end(p, &slot, W, H);
        uint32_t w, h;
        uint8_t *capture = rl_present_capture(p, 5000, &w, &h);
        EXPECT(capture != NULL);
        free(capture);
        if (!capture)
            goto done;
    }
    rl_present_stats before, after;
    rl_present_stats_get(p, &before);
    rl_present_slot next, spare[2];
    bool got = rl_present_slot_begin(p, W, H, &next);
    EXPECT(got);
    if (!got)
        goto done;
    EXPECT(fill_slot(&next, pixels, W, H));
    __atomic_add_fetch(&g_fg_now, 1, __ATOMIC_ACQ_REL);
    rl_present_slot_end(p, &next, W, H);
    unsigned count = 0;
    while (count < 2 && rl_present_slot_begin(p, W, H, &spare[count]))
        count++;
    EXPECT(count == 2);
    rl_present_stats_get(p, &after);
    EXPECT(after.presented == before.presented && after.replaced == before.replaced);
    while (count)
        rl_present_slot_abort(p, &spare[--count]);
done:
    b->close(win);
    rl_present_test_clock(NULL);
    return 0;
}

TEST(a_real_skipped_grid_frame_releases_previous_gpu_slot)
{
    setenv("RELIFT_OFFSCREEN_HZ", "120", 1);
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("video.present_mode", "fifo") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation", "2x") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_generation_method", "adreno") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    int failures = 0;
    CHECK_EQ(rl_window_main(real_skipped_frame_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}
#endif

TEST(framegen_fsr3_presents_one_midpoint_and_one_original_per_pair)
{
    setenv("RELIFT_OFFSCREEN_HZ", "120", 1);
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("video.frame_generation_method", "fsr3") == RL_SETTING_OK);
    CHECK_EQ(rl_setting_enum("video.frame_generation_method"), RL_FG_METHOD_FSR3);
    CHECK(rl_settings_set("video.frame_generation", "2x") == RL_SETTING_OK);
    CHECK(rl_settings_set("video.frame_pacing", "true") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    int failures = 0;
    CHECK_EQ(rl_window_main(fsr3_pairs_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_fg_reset();
    rl_settings_reset();
}

/** @brief Presents one RGB frame on the offscreen window, through rl_window_present_rgb as a CPU-drawn guest does. */
static int offscreen_rgb_body(void *arg)
{
    int *failures = arg;
    enum { W = 48, H = 24 };
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b && b->open ? b->open("rgb", W, H) : NULL;
    if (!win || !rl_window_presenter(win)) {
        printf("    (no Vulkan with headless surfaces: the presenter is not run)\n");
        if (win)
            b->close(win);
        return 0;
    }
    static uint8_t rgb[W * H * 3], rgba[W * H * 4];
    stripes(rgba, W, H, 0);
    for (size_t i = 0; i < (size_t)W * H; i++)
        memcpy(rgb + 3 * i, rgba + 4 * i, 3);
    EXPECT(rl_window_present_rgb(win, rgb, W, H));
    rl_sleep_ns(200000000);
    b->close(win);
    uint32_t w = 0, h = 0;
    uint8_t *d1 = pc_draw(1, &w, &h);
    EXPECT(d1 && w == W && h == H);
    int off = 0;
    for (size_t i = 0; d1 && i < (size_t)W * H; i++)
        off += memcmp(d1 + 4 * i, rgba + 4 * i, 3) != 0;
    printf("    an RGB frame on the offscreen window: captured %d, pixels off %d\n", d1 != NULL, off);
    EXPECT(off == 0);
    free(d1);
    pc_clean();
    return 0;
}

TEST(an_rgb_frame_on_the_offscreen_window_reaches_the_presenter)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("present.capture", pc_folder()) == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.filter", "integer") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.upscaler", "off") == RL_SETTING_OK);
    rl_window_set_backend(rl_offscreen_backend());
    int failures = 0;
    CHECK_EQ(rl_window_main(offscreen_rgb_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

typedef struct hdr_case {
    int failures;
    bool request, native, low;
} hdr_case;

static int headless_hdr10(void)
{
    const rlvk_dev *d = rl_vkdev();
    if (!d || !d->surfaces)
        return -1;
    bool colorspace = false;
    for (uint32_t i = 0; i < d->ninstance_exts; i++)
        colorspace |= !strcmp(d->instance_exts[i], "VK_EXT_swapchain_colorspace");
    if (!colorspace)
        return 0;
    rlvk_handle surface = 0;
    if (h_surface(&g_win, (void *)(uintptr_t)d->instance, &surface) != RLVK_SUCCESS || !surface)
        return -1;
    int hdr = -1;
    uint32_t n = 0;
    if (d->vkGetPhysicalDeviceSurfaceFormatsKHR(d->phys, surface, &n, NULL) == RLVK_SUCCESS && n) {
        rlvk_surface_format *formats = calloc(n, sizeof *formats);
        if (formats && d->vkGetPhysicalDeviceSurfaceFormatsKHR(d->phys, surface, &n, formats) == RLVK_SUCCESS) {
            hdr = 0;
            for (uint32_t i = 0; i < n; i++)
                if (formats[i].colorSpace == RLVK_COLOR_SPACE_HDR10_ST2084_EXT &&
                    (formats[i].format == RLVK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
                     formats[i].format == RLVK_FORMAT_A2R10G10B10_UNORM_PACK32))
                    hdr = 1;
        }
        free(formats);
    }
    d->vkDestroySurfaceKHR(d->instance, surface, NULL);
    return hdr;
}

static int hdr_body(void *arg)
{
    hdr_case *c = arg;
    int *failures = &c->failures;
    enum { W = 256, H = 4 };
    const rl_window_backend *b = rl_window_backend_current();
    int supported = c->native ? headless_hdr10() : 1;
    EXPECT(supported >= 0);
    if (c->native)
        printf("    native headless HDR10 support: %d\n", supported);
    rl_window *win = c->native ? &g_win : b->open("HDR10", W, H);
    rl_present *p = win ? (c->native ? rl_present_open(win) : rl_window_presenter(win)) : NULL;
    if (!p) {
        EXPECT(!c->native);
        printf("    (no Vulkan presenter: HDR10 case not run)\n");
        if (win && !c->native)
            b->close(win);
        return 0;
    }
    uint8_t rgb[H][W][3] = { 0 };
    for (unsigned x = 0; x < W; x++)
        for (unsigned ch = 0; ch < 3; ch++)
            rgb[0][x][ch] = rgb[1 + ch][x][ch] = (uint8_t)x;
    if (c->native) {
        rl_present_frame(p, rgb[0][0], W, H, W, H, true, g_w, g_h, NULL);
    } else {
        EXPECT(rl_window_present_rgb(win, rgb[0][0], W, H));
    }
    uint32_t w = 0, h = 0;
    uint8_t *preview = rl_present_capture(p, 5000, &w, &h);
    EXPECT(preview != NULL);
    bool hdr = c->request && supported > 0;
    if (preview && !c->native && w == W && h == H) {
        EXPECT(preview[0] == 0 && preview[255 * 4] == 255);
        if (!hdr)
            EXPECT(preview[128 * 4] == 128);
    }
    free(preview);
    if (c->native)
        rl_present_close(p);
    else
        b->close(win);
    char path[1024];
    snprintf(path, sizeof path, "%s/present-000001-d000001.hdr10", pc_folder());
    FILE *fp = fopen(path, "rb");
    EXPECT((fp != NULL) == hdr);
    if (fp && c->native) {
        EXPECT(fseek(fp, 0, SEEK_END) == 0);
        long length = ftell(fp);
        EXPECT(length > 0 && (uint64_t)length == (uint64_t)w * h * sizeof(uint32_t));
        fclose(fp);
    } else if (fp) {
        uint32_t raw[H][W];
        size_t got = fread(raw, sizeof raw, 1, fp);
        EXPECT(got == 1 && fgetc(fp) == EOF);
        fclose(fp);
        if (got) {
            int last = -1;
            for (unsigned x = 0; x < W; x++) {
                uint32_t u = raw[0][x];
                int code = (int)(u & 1023u);
                EXPECT((u >> 30) == 3 && abs(code - (int)((u >> 10) & 1023u)) <= 1 &&
                       abs(code - (int)((u >> 20) & 1023u)) <= 1);
                EXPECT(code >= last);
                last = code;
            }
            int mid = (int)(raw[0][128] & 1023u);
            printf("    HDR10 grey ramp: 0=%u 128=%d 255=%d\n", raw[0][0] & 1023u, mid, last);
            EXPECT((raw[0][0] & 1023u) == 0);
            EXPECT(abs(mid - (c->low ? 352 : 438)) <= 2 && abs(last - (c->low ? 668 : 769)) <= 2);
            EXPECT(abs((int)(raw[0][230] & 1023u) - (c->low ? 561 : 660)) <= 2);
            static const int ref[2][3][3] = {
                { { 545, 335, 225 }, { 535, 644, 405 }, { 296, 201, 582 } },
                { { 451, 261, 168 }, { 442, 545, 323 }, { 228, 148, 486 } },
            };
            for (unsigned ch = 0; ch < 3; ch++)
                for (unsigned i = 0; i < 3; i++)
                    EXPECT(abs((int)((raw[1 + ch][255] >> (i * 10)) & 1023u) - ref[c->low][ch][i]) <= 2);
        }
    }
    pc_clean();
    return 0;
}

static void hdr_run(hdr_case c)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (c.native && !headless_device_select())
        return;
    CHECK(rl_settings_set("present.capture", pc_folder()) == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.filter", "integer") == RL_SETTING_OK);
    CHECK(rl_settings_set("picture.upscaler", "off") == RL_SETTING_OK);
    if (c.request)
        CHECK(rl_settings_set("picture.hdr", "hdr10") == RL_SETTING_OK);
    if (c.low) {
        CHECK(rl_settings_set("picture.hdr_peak", "400") == RL_SETTING_OK);
        CHECK(rl_settings_set("picture.hdr_paper_white", "80") == RL_SETTING_OK);
    }
    g_win.b = &g_headless;
    rl_window_set_backend(c.native ? &g_headless : rl_offscreen_backend());
    CHECK_EQ(rl_window_main(hdr_body, &c), 0);
    CHECK_EQ(c.failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
}

TEST(hdr10_offscreen_is_opt_in) { hdr_run((hdr_case){ 0 }); }
TEST(hdr10_offscreen_encodes_an_srgb_ramp_and_primaries_as_bt2020_pq) { hdr_run((hdr_case){ .request = true }); }
TEST(hdr10_offscreen_uses_the_selected_paper_white_and_peak) { hdr_run((hdr_case){ .request = true, .low = true }); }
TEST(hdr10_native_headless_uses_hdr10_only_when_supported) { hdr_run((hdr_case){ .request = true, .native = true }); }

/** @brief No guest picture: two points in a long compile must reach the display before it finishes. */
static int compiling_body(void *arg)
{
    int *failures = arg;
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *win = b->open("compiling", 640, 360);
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    if (p) {
        rl_warmup_begin(10000, RL_WARMUP_BLOCKING);
        rl_warmup_done(1000, 0);
        uint32_t w, h;
        uint8_t *first = rl_present_snapshot(p, 2000, &w, &h);
        EXPECT(first && w == 640 && h == 360);
        /* A long driver compile completes nothing. Presentation must keep its own cadence. */
        rl_present_stats before, after;
        rl_present_stats_get(p, &before);
        rl_sleep_ns(300000000);
        rl_present_stats_get(p, &after);
        EXPECT(after.presented >= before.presented + 9);
        for (int i = 0; i < 7000; i++)
            rl_warmup_done(1, 0);
        /* The filled portion of the progress bar grows. Ignore the clock and other changing text. */
        bool changed = false;
        for (int i = 0; first && w == 640 && h == 360 && i < 50 && !changed; i++) {
            rl_sleep_ns(20000000);
            uint8_t *next = rl_present_snapshot(p, 1000, &w, &h);
            if (!next)
                break;
            unsigned blue = 0;
            if (w == 640 && h == 360) {
                for (size_t j = 0; j < (size_t)w * h * 4; j += 4)
                    blue += next[j + 2] > next[j] + 60 && first[j + 2] <= first[j] + 60;
            }
            changed = blue > 100;
            free(next);
        }
        EXPECT(changed);
        free(first);
        rl_warmup_done(2000, 0);
        rl_warmup_end();
        rl_warmup_game_started();
    } else {
        printf("    (no Vulkan: the presenter is not run)\n");
    }
    if (win)
        b->close(win);
    return 0;
}

TEST(offscreen_presents_progress_while_thousands_of_pipelines_are_still_compiling)
{
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_warmup_reset();
    rl_window_set_backend(rl_offscreen_backend());
    int failures = 0;
    CHECK_EQ(rl_window_main(compiling_body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_warmup_reset();
    rl_settings_reset();
}

static int g_desk_inits, g_body_ran;
static const rl_window_backend *g_body_backend;

static int desk_init(void)
{
    g_desk_inits++;
    return 0;
}

static int video_body(void *arg)
{
    (void)arg;
    g_body_ran++;
    g_body_backend = rl_window_backend_current();
    return 0;
}

/** @brief Runs rl_window_main with a windowed backend registered and RELIFT_VIDEO=value; the program's result. */
static int video_run(const char *value)
{
    static rl_window_backend desk;
    desk = g_headless;
    desk.name = "a desktop window";
    desk.init = desk_init;
    g_desk_inits = g_body_ran = 0;
    g_body_backend = NULL;
    setenv(RL_WINDOW_ENV, value, 1);
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_window_set_backend(&desk);
    int rc = rl_window_main(video_body, NULL);
    rl_window_set_backend(NULL);
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    return rc;
}

TEST(an_unknown_video_value_is_a_startup_error_naming_the_allowed_ones)
{
    char err[256] = "";
    setenv(RL_WINDOW_ENV, "bogus", 1);
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_setting_env_error("video", err, sizeof err));
    CHECK(strstr(err, "bogus") != NULL);
    CHECK(strstr(err, "auto") && strstr(err, "sdl3") && strstr(err, "headless") && strstr(err, "none") &&
          strstr(err, "offscreen"));
    CHECK(video_run("bogus") != 0);
    CHECK_EQ(g_body_ran, 0);
    CHECK_EQ(g_desk_inits, 0);
}

TEST(headless_and_offscreen_video_never_open_a_desktop_window)
{
    const char *const modes[] = { "headless", "none", "offscreen" };
    for (unsigned i = 0; i < 3; i++) {
        CHECK_EQ(video_run(modes[i]), 0);
        CHECK_EQ(g_body_ran, 1);
        CHECK_EQ(g_desk_inits, 0);
        if (i < 2)
            CHECK(g_body_backend == NULL);
        else
            CHECK(g_body_backend == rl_offscreen_backend());
    }
    /* The control: auto takes the registered window backend. */
    CHECK_EQ(video_run("auto"), 0);
    CHECK_EQ(g_desk_inits, 1);
}

#ifdef RL_HOST_VIDEO
static int sdl_body(void *arg)
{
    int *failures = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (!b || !b->open) {
        printf("    (no window backend: the SDL window is not run)\n");
        return 0;
    }
    rl_window *win = b->open("relift test", 320, 240);
    EXPECT(win != NULL);
    rl_present *p = win ? rl_window_presenter(win) : NULL;
    if (!p) {
        printf("    (the window has no presenter: not run)\n");
        return 0;
    }
    rl_settings_set("picture.filter", "integer");
    EXPECT(rl_window_present_rgb(win, g_frame, 4, 2));
    uint32_t w = 0, h = 0;
    uint8_t *img = rl_present_capture(p, 5000, &w, &h);
    EXPECT(img && w && h);
    rl_present_rect r;
    rl_present_place(4, 2, w, h, true, &r);
    uint32_t fx = 99, fy = 99;
    if (img && w && h && r.w && r.h) {
        EXPECT(same(px(img, w, r.x + 1, r.y + 1), &g_frame[0]));
        EXPECT(same(px(img, w, r.x + r.w - 2, r.y + r.h - 2), &g_frame[21]));
        rl_present_rect logical;
        rl_present_place(4, 2, 320, 240, true, &logical);
        EXPECT(rl_window_frame_point(win, (int32_t)(logical.x + 1), (int32_t)(logical.y + 1), &fx, &fy));
        EXPECT(fx == 0 && fy == 0);
        EXPECT(rl_window_frame_point(win, (int32_t)(logical.x + logical.w - 2), (int32_t)(logical.y + logical.h - 2),
                                     &fx, &fy));
        EXPECT(fx == 3 && fy == 1);
        EXPECT(!rl_window_frame_point(win, 0, 0, &fx, &fy));
    }
    free(img);
    uint32_t sw = 0, sh = 0;
    uint8_t *gpu = capture_slot(p, g_frame, 4, 2, &sw, &sh);
    EXPECT(gpu && sw == w && sh == h);
    if (gpu && sw == w && sh == h)
        EXPECT(same(px(gpu, sw, r.x + 1, r.y + 1), &g_frame[0]));
    free(gpu);
    b->close(win);
    return 0;
}

TEST(present_sdl_window_shows_cpu_and_gpu_frames)
{
    setenv(RL_WINDOW_ENV, "sdl3", 1);
    rl_settings_reset();
    rl_settings_declare_runtime();
    rl_window_set_backend(NULL);
    int failures = 0;
    CHECK_EQ(rl_window_main(sdl_body, &failures), 0);
    CHECK_EQ(failures, 0);
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
}
#endif

static rlvk_result RLVK_CALL reject_device(rlvk_handle gpu, const rlvk_device_create_info *ci,
                                          const void *allocator, rlvk_handle *device)
{
    (void)gpu;
    (void)allocator;
    (void)device;
    return ci->pEnabledFeatures ? -2 : -1;
}

TEST(vkdev_rejected_attempt_does_not_leave_merged_flags_in_the_retry_chain)
{
    uint32_t want[55] = { [8] = 1 };
    struct {
        int32_t type;
        void *next;
        uint32_t features[55];
    } f2 = { 1000059000, NULL, { [24] = 1 } };
    rlvk_dev d = { .vkCreateDevice = reject_device };
    rlvk_device_create_info ci = { .pNext = &f2, .pEnabledFeatures = want };
    CHECK_EQ(rl_vkdev_attempt(&d, ci), -1);
    CHECK_EQ(f2.features[8], 0u);
    CHECK_EQ(f2.features[24], 1u);
}

TEST(vkdev_create_info_merges_core_features_into_a_chained_features2)
{
    uint32_t want[55] = { [8] = 1 };
    struct {
        int32_t type;
        void *next;
        uint32_t features[55];
    } f2 = { 1000059000, NULL, { [24] = 1 } };
    struct {
        int32_t type;
        void *next;
    } before = { 1, &f2 };
    rlvk_device_create_info ci = { .pNext = &before, .pEnabledFeatures = want };
    rl_vkdev_merge_features(&ci);
    CHECK(!ci.pEnabledFeatures);
    CHECK(ci.pNext == &before && before.next == &f2);
    CHECK_EQ(f2.features[8], 1u);
    CHECK_EQ(f2.features[24], 1u);
    CHECK_EQ(f2.features[0], 0u);
    before.next = NULL;
    ci.pEnabledFeatures = want;
    rl_vkdev_merge_features(&ci);
    CHECK(ci.pEnabledFeatures == want);
    CHECK(ci.pNext == &before);
}

TEST(vkdev_chain_links_a_whole_chain_in_front_of_what_was_there)
{
    struct link {
        int32_t stype;
        void *next;
    } a = { 1, NULL }, b = { 2, NULL }, c = { 3, NULL };
    a.next = &b;
    rl_vkdev_build build;
    memset(&build, 0, sizeof build);
    build.pnext = &c;
    rl_vkdev_chain(&build, &a);
    CHECK(build.pnext == &a);
    CHECK(a.next == &b);
    CHECK(b.next == &c);
    CHECK(c.next == NULL);
    rl_vkdev_chain(&build, NULL);
    CHECK(build.pnext == &a);
}

TEST(present_headless_swapchain_frames_pass_validation)
{
    T_SCOPED_DIR(dir);
    char log[sizeof dir.path + sizeof "/validation.txt"];
    CHECK(t_scoped_dir_make(&dir, "relift-present-validation-XXXXXX"));
    snprintf(log, sizeof log, "%s/validation.txt", dir.path);
    setenv("VK_INSTANCE_LAYERS", "VK_LAYER_KHRONOS_validation", 1);
    setenv("VK_KHRONOS_VALIDATION_VALIDATE_SYNC", "true", 1);
    setenv("VK_KHRONOS_VALIDATION_REPORT_FLAGS", "error", 1);
    setenv("VK_KHRONOS_VALIDATION_DEBUG_ACTION", "VK_DBG_LAYER_ACTION_LOG_MSG", 1);
    setenv("VK_KHRONOS_VALIDATION_LOG_FILENAME", log, 1);
    unsetenv(RL_WINDOW_ENV);
    rl_settings_reset();
    rl_settings_declare_runtime();
    if (!headless_device_select())
        return;
    CHECK_EQ(rl_settings_set("picture.aa", "off"), RL_SETTING_OK);
    g_win.b = &g_headless;
    rl_window_set_backend(&g_headless);
    int failures = 0;
    CHECK_EQ(rl_window_main(body, &failures), 0);
    CHECK_EQ(failures, 0);
    rl_window_set_backend(NULL);
    rl_settings_reset();
    FILE *f = fopen(log, "r");
    if (!f) {
        printf("    (no validation layer: not checked)\n");
        return;
    }
    static char text[1 << 16];
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    CHECK_EQ(remove(log), 0);
    text[n] = 0;
    if (strstr(text, "Validation Error"))
        printf("%s\n", text);
    CHECK(strstr(text, "SYNC-HAZARD") == NULL);
    CHECK(strstr(text, "Validation Error") == NULL);
}

TEST(vkdev_instance_is_made_for_vulkan_1_1_where_the_loader_has_it)
{
    /* Android's loader calls the driver's vkGetPhysicalDeviceImageFormatProperties2 inside
       vkGetPhysicalDeviceSurfaceFormatsKHR and fills that entry only for a 1.1 instance (or one with
       VK_KHR_get_physical_device_properties2): a 1.0 instance crashed at swapchain creation on a custom driver. */
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    const rlvk_dev *d = rl_vkdev();
    CHECK(d->instance_api >= RLVK_API_VERSION_1_1);
}

TEST(present_frame_limit_waits_only_when_a_frame_comes_early)
{
    CHECK_EQ(rl_present_limit_wait_ns(0, 5000000000ull, 60), 0u);
    CHECK_EQ(rl_present_limit_wait_ns(1000000000ull, 1001000000ull, 0), 0u);
    /* 30 fps: a frame 10 ms after the last waits until 32.67 ms (33.3 ms less 2% slack) */
    uint64_t w = rl_present_limit_wait_ns(1000000000ull, 1010000000ull, 30);
    CHECK(w > 22000000ull && w < 23000000ull);
    /* a game paced at 60 Hz never waits on a 60 fps limit */
    CHECK_EQ(rl_present_limit_wait_ns(1000000000ull, 1016666667ull, 60), 0u);
    CHECK_EQ(rl_present_limit_wait_ns(1000000000ull, 1100000000ull, 120), 0u);
    uint64_t avg = 0;
    CHECK_EQ(rl_present_pace_wait_ns(0, 1000000000ull, &avg), 0u);
    CHECK_EQ(rl_present_pace_wait_ns(1000000000ull, 1020000000ull, &avg), 0u);
    CHECK_EQ(avg, 20000000u);
    uint64_t early = rl_present_pace_wait_ns(1020000000ull, 1030000000ull, &avg);
    CHECK(early > 5000000u && early < 10000000u);
    CHECK_EQ(rl_present_pace_wait_ns(1030000000ull, 1530000000ull, &avg), 0u);
}
