#if defined(RL_CHECKS) && !defined(_WIN32)
#include "nvn/nvn_async.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_sched.h"
#include "nvn/nvn_vk.h"
#include "png.h"
#include "tc.h"

#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static nvn_cmdset *pixels_clear(uint64_t texture, uint64_t event, bool green)
{
    struct { uint64_t texture; float color[4]; } payload = { texture, { !green, green, 0, 1 } };
    const unsigned count = event ? 3 : 2;
    nvn_cmdset *set = calloc(1, sizeof *set + count * sizeof(nvn_cmd));
    if (!set)
        return NULL;
    set->refs = 1;
    set->n = count;
    set->bytes = malloc(sizeof payload);
    if (!set->bytes) {
        nvn_cmdset_release(set);
        return NULL;
    }
    set->nbytes = sizeof payload;
    memcpy(set->bytes, &payload, sizeof payload);
    if (event)
        set->cmds[0] = (nvn_cmd){ .op = NVN_CMD_WAIT_EVENT, .x = { 0, event, NVN_EVENT_WAIT_EQUAL, 1 } };
    set->cmds[count - 2] = (nvn_cmd){ .op = NVN_CMD_SET_RENDER_TARGETS, .x = { 0, 1, NVN_SNAP } };
    set->cmds[count - 1] = (nvn_cmd){ .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP | 8, 15 } };
    return set;
}

static uint32_t pixels_read(const char *dir, unsigned frame, bool remove_capture)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/frame-%06u-*.png", dir, frame);
    glob_t files = { 0 };
    if (glob(path, 0, NULL, &files) || files.gl_pathc != 1) {
        globfree(&files);
        return 0;
    }
    FILE *fp = fopen(files.gl_pathv[0], "rb");
    if (!fp) {
        globfree(&files);
        return 0;
    }
    uint8_t png[4096];
    size_t bytes = fread(png, 1, sizeof png, fp);
    fclose(fp);
    bool cleaned = !remove_capture || unlink(files.gl_pathv[0]) == 0;
    globfree(&files);
    uint32_t w = 0, h = 0, value = 0;
    uint8_t *rgba = rl_png_read_rgba(png, bytes, &w, &h);
    if (cleaned && rgba && w == 16 && h == 16) {
        value = ((uint32_t)rgba[0] << 24) | ((uint32_t)rgba[1] << 16) | ((uint32_t)rgba[2] << 8) | rgba[3];
        for (unsigned k = 1; k < 16 * 16; k++)
            if (memcmp(rgba, rgba + k * 4, 4)) {
                value = 0;
                break;
            }
    }
    free(rgba);
    return value;
}

TEST(nvn_present_pixels_keep_waited_frame_distinct)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nvn-present-pixels-XXXXXX"));
    CHECK_EQ(setenv("RELIFT_VIDEO", "headless", 1), 0);
    CHECK_EQ(setenv("RELIFT_VK_CAPTURE", dir.path, 1), 0);
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 128, queue = heap + 512, window = heap + 768;
    uint64_t texture = heap + 2048, event = heap + 4096, at = (heap + 0x1ffff) & ~0xffffull;
    CHECK(heap && nvn_pool_make(pool, at, 0x40000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 16, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 64, .pool = pool, .offset = 0x10000, .swizzle = { 2, 3, 4, 5 } };
    CHECK(nvn_tex_layout(&d) && nvn_texture_record(texture, &d, NULL));
    CHECK(nvn_window_make_for_test(window, texture));
    nvn_cmdset *first = pixels_clear(texture, 0, false), *second = pixels_clear(texture, event, true);
    CHECK(first && second);
    c->x[30] = 0x7000000;
    rl_st32(t_mem(), event, 0);
    nvn_render_thread_force(1);
    nvn_rt_ahead_force(1);
    CHECK_EQ(nvn_vk_run(c, t_mem(), queue, first), RL_OK);
    c->x[0] = queue;
    c->x[1] = window;
    c->x[2] = 0;
    CHECK_EQ(nvnh_nvnQueuePresentTexture(c, t_mem()), c->x[30]);
    nvn_async_drain();
    CHECK_EQ(nvn_vk_run(c, t_mem(), queue, second), RL_OK);
    c->x[0] = queue;
    c->x[1] = window;
    c->x[2] = 0;
    CHECK_EQ(nvnh_nvnQueuePresentTexture(c, t_mem()), c->x[30]);
    nvn_async_drain();
    uint32_t early = pixels_read(dir.path, 1, false);
    __atomic_store_n((uint32_t *)(t_mem() + event), 1, __ATOMIC_RELEASE);
    c->x[0] = queue;
    CHECK_EQ(nvnh_nvnQueueFinish(c, t_mem()), c->x[30]);
    nvn_async_drain();
    uint32_t p0 = pixels_read(dir.path, 0, true), p1 = pixels_read(dir.path, 1, true);
    fprintf(stderr, "device=%s present-first=%08x before-release=%08x present-second=%08x\n", g.name, p0, early, p1);
    nvn_rt_ahead_force(-1);
    nvn_render_thread_force(-1);
    nvn_cmdset_release(first);
    nvn_cmdset_release(second);
    CHECK_EQ(p0, 0xff0000ffu);
    CHECK_EQ(p1, 0x00ff00ffu);
    CHECK_EQ(early, 0u);
}
#endif