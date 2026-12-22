#include "nvn/nvn_module.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void cuda_launch_checks(rl_ctx *c, const char *fixture);

TEST(nvn_cuda_uses_sampled_and_storage_handles_from_the_launch_parameters)
{
    const char *fixture = getenv("RELIFT_CUDA_KAT_FIXTURE");
    const char *device = getenv("RELIFT_CUDA_KAT_DEVICE_OUT");
    if (!T_PREREQUISITE("CUDA KAT fixture or device-output mode requested", fixture || device))
        return;
    if (fixture) {
        CHECK_EQ(setenv("RELIFT_NVN_TABLES", fixture, 1), 0);
        char diff[PATH_MAX];
        int n = snprintf(diff, sizeof diff, "%s:none", fixture);
        CHECK(n > 0 && (size_t)n < sizeof diff);
        CHECK_EQ(setenv("RELIFT_NVN_DIFF", diff, 1), 0);
        CHECK_EQ(setenv("RELIFT_NVN_DIFF_MIB", "8", 1), 0);
    }
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    if (device) {
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/device.json", nvn_shader_dir());
        FILE *from = fopen(path, "rb");
        CHECK(from);
        FILE *to = fopen(device, "wb");
        CHECK(to);
        unsigned char bytes[4096];
        size_t n;
        while ((n = fread(bytes, 1, sizeof bytes, from)) != 0)
            CHECK_EQ(fwrite(bytes, 1, n, to), n);
        CHECK(!ferror(from));
        CHECK_EQ(fclose(from), 0);
        CHECK_EQ(fclose(to), 0);
    } else {
        cuda_launch_checks(c, fixture);
    }
}

static void cuda_launch_checks(rl_ctx *c, const char *fixture)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/kernel.key", fixture);
    FILE *key_file = fopen(path, "rb");
    CHECK(key_file);
    char key[65] = { 0 };
    CHECK_EQ(fread(key, 1, 64, key_file), 64u);
    CHECK_EQ(fclose(key_file), 0);

    const uint64_t heap = t_heap(c, 0x200000), page = hos.vm.host_page;
    const uint64_t backing = (heap + 0x20000 + page - 1) & ~(page - 1), pool = heap + 0x100;
    CHECK(nvn_pool_make(pool, backing, page * 4, 0));
    static nvn_gfx state;
    nvn_gfx_init(&state);
    uint8_t *mem = t_mem();
    replay r = { .c = c, .mem = mem, .st = &state };
    const uint8_t texels[][4] = { { 37, 61, 127, 255 }, { 129, 20, 43, 255 }, { 5, 8, 9, 10 } };
    vimg *images[2];
    uint64_t tex[4];
    nvn_lock();
    for (uint32_t i = 0; i < 4; ++i) {
        tex[i] = heap + 0x1000 + 0x100 * i;
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 1, .height = 1, .depth = 1,
                           .levels = 1, .flags = 1u << 4, .stride = 32, .swizzle = { 2, 3, 4, 5 },
                           .pool = pool, .offset = page * i };
        CHECK(nvn_tex_layout(&d));
        CHECK(nvn_texture_record(tex[i], &d, NULL));
        memcpy(mem + backing + d.offset, texels[i < 2 ? i : 2], sizeof texels[0]);
        c->x[1] = 15 + i;
        c->x[2] = tex[i];
        c->x[3] = 0;
        if (i < 2) {
            nvnh_nvnTexturePoolRegisterTexture(c, mem);
        } else {
            nvnh_nvnTexturePoolRegisterImage(c, mem);
            images[i - 2] = nvn_vk_image(&r, tex[i]);
            CHECK(images[i - 2]);
        }
    }
    const uint32_t shape[3] = { 1, 1, 1 };
    for (unsigned i = 0; i < 2; ++i) {
        const uint64_t args[2] = { 15 + i, 17 + i };
        CHECK_EQ(nvn_cuda_dispatch(&r, key, (const uint8_t *)args, sizeof args, shape, shape, 0), RL_OK);
        for (unsigned j = 0; j < 2; ++j) {
            uint8_t *bytes = nvn_vk_read_rgba8(&r, images[j]);
            CHECK(bytes);
            CHECK_EQ(rl_ld32(bytes, 0), rl_ld32(texels[j <= i ? j : 2], 0));
            free(bytes);
        }
    }
    CHECK(nvn_vk_flush(&r));
    nvn_unlock();
    snprintf(path, sizeof path, "%s/diff-trigger", fixture);
    CHECK_EQ(setenv("RELIFT_TRIGGER_FILE", path, 1), 0);
    FILE *trigger = fopen(path, "wb");
    CHECK(trigger);
    CHECK_EQ(fclose(trigger), 0);
    CHECK_EQ(nvn_present(c, mem, 0, tex[3], (const int32_t[]){0, 0, 1, 1}, 0), RL_OK);
    snprintf(path, sizeof path, "%s/diff-000000/capture.json", fixture);
    FILE *capture = fopen(path, "r");
    CHECK(capture);
    char json[8192] = { 0 };
    CHECK(fread(json, 1, sizeof json - 1, capture) > 0);
    CHECK_EQ(fclose(capture), 0);
    const char *first = strstr(json, key);
    CHECK(first);
    CHECK(strstr(first + strlen(key), key));
}
