#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void observe_overwrites(bool depth)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    enum { W = 64, H = 32 };
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, dst = heap + 0x800, src = heap + 0x1000;
    CHECK(nvn_pool_make(pool, heap + 0x10000, 0x100000, 0));
    nvn_tex_desc d = { .target = 1, .format = depth ? 52 : 37, .width = W, .height = H, .depth = 1,
                       .levels = 1, .flags = 1, .swizzle = { 2, 3, 4, 5 }, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(dst, &d, NULL));
    d.offset = 0x80000;
    if (depth)
        CHECK(nvn_texture_record(src, &d, NULL));
    struct {
        float color[4];
        nvn_region region;
    } bytes = { { 1, 0, 0, 1 }, { 0, 0, 0, W, H, 1 } };
    nvn_cmdset set = { .bytes = (uint8_t *)&bytes, .nbytes = sizeof bytes };
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st, .s = &set };
    vimg *a = nvn_vk_image(&r, dst), *b = depth ? nvn_vk_image(&r, src) : a;
    CHECK(a && b);
    rt target = { .v = b, .layers = 1, .view = b->view, .format = b->format };
    nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, 15 } };
    nvn_cmd copy = { .op = NVN_CMD_COPY_TEXTURE_TO_TEXTURE,
                     .x = { 0, src, 0, NVN_SNAP | 16, dst, 0, NVN_SNAP | 16, 0 } };
    if (depth) {
        st.depth = target;
        clear.op = NVN_CMD_CLEAR_DEPTH_STENCIL;
        clear.x[1] = 1;
        clear.x[3] = 0;
    } else {
        st.ncolor = 1;
        st.color[0] = target;
    }
    uint32_t pixels[W * H];
    staging s;
    CHECK(nvn_vk_readback_new(&s, sizeof pixels));
    for (unsigned i = 0; i < 2; i++) {
        float z = i ? 0.75f : 0.5f;
        uint32_t expected = i ? 0xff00ff00u : 0xff0000ffu;
        if (depth) {
            memcpy(clear.d, &z, sizeof z);
            memcpy(&expected, &z, sizeof z);
        } else {
            bytes.color[0] = !i;
            bytes.color[1] = i;
        }
        CHECK_EQ(nvn_vk_cmd(&r, &clear), RL_OK);
        if (depth)
            CHECK_EQ(nvn_vk_cmd(&r, &copy), RL_OK);
        CHECK(nvn_vk_submit(&r));
        CHECK(nvn_vk_begin(&r));
        VkBufferImageCopy region = { .imageSubresource = { a->aspect, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
        nvn_vk_barrier(g.cb);
        VK(vkCmdCopyImageToBuffer)(g.cb, a->image, VK_IMAGE_LAYOUT_GENERAL, s.buf, 1, &region);
        CHECK(nvn_vk_flush(&r));
        CHECK(nvn_vk_read_bytes(pixels, s.map, sizeof pixels));
        for (unsigned k = 0; k < W * H; k++)
            CHECK_EQ(pixels[k], expected);
    }
    nvn_vk_staging_free(&s);
}

TEST(nvn_observed_color_clear_survives_until_overwritten) { observe_overwrites(false); }
TEST(nvn_observed_depth_copy_survives_until_overwritten) { observe_overwrites(true); }

TEST(nvn_headless_present_saves_trigger_and_dispatch)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "nvn-diff-present-XXXXXX"));
    CHECK_EQ(setenv("RELIFT_VIDEO", "headless", 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_DIFF", dir.path, 1), 0);
    CHECK_EQ(setenv("RELIFT_NVN_DIFF_MIB", "8", 1), 0);
    CHECK_EQ(setenv("RELIFT_TRIGGER_AT", "0", 1), 0);
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    CHECK(nvn_diff_on());
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, tex = heap + 0x800;
    CHECK(nvn_pool_make(pool, heap + 0x10000, 0x10000, 0));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 256, .pool = pool };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, NULL));
    static nvn_gfx st;
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    CHECK(nvn_vk_begin(&r));
    uint8_t c0[NVN_BANK2_BYTES] = { 0 };
    nvn_diff_dispatch dd = { .key = "0123456789abcdef", .groups = { 2, 3, 4 }, .c0 = c0, .c0_bytes = sizeof c0 };
    nvn_diff_dispatch_reset();
    nvn_diff_dispatch_begin(&r, &dd);
    nvn_diff_dispatch_end(&r);
    CHECK_EQ(nvn_present(c, t_mem(), 0, tex, (const int32_t[]){ 0, 0, 64, 64 }, 0), RL_OK);
    const char *names[] = { "capture", "trigger" };
    for (unsigned i = 0; i < 2; i++) {
        char path[PATH_MAX + 64], json[1024] = { 0 };
        snprintf(path, sizeof path, "%s/diff-000000/%s.json", dir.path, names[i]);
        FILE *f = fopen(path, "rb");
        CHECK(f);
        CHECK(fread(json, 1, sizeof json - 1, f) > 0);
        CHECK_EQ(fclose(f), 0);
        CHECK(strstr(json, "\"present\":0,"));
        CHECK(strstr(json, i ? "\"source\":\"at\"" : "\"groups\":[2,3,4]"));
    }
}
