#include "nvn_vk.h"
#include "nvn_module.h"
#include "nvn_test_vm.h"
#include "relift/settings.h"
#include "runner.h"

#include <stdlib.h>

static vimg *make_target(replay *r, uint64_t tex, uint64_t offset, uint32_t height, uint32_t format)
{
    nvn_tex_desc d = { .target = 1, .format = format, .width = 8, .height = height, .depth = 1, .levels = 1,
                       .pool = 0x100, .offset = offset, .swizzle = { 2, 3, 4, 5 } };
    if (!nvn_tex_layout(&d) || !nvn_texture_record(tex, &d, NULL))
        return NULL;
    return nvn_vk_image(r, tex);
}

typedef enum { DIRECT, ALIAS, FRAG_COORD, COLOR_ONLY, OVER_BUDGET } stripe_case;

static PFN_vkGetImageMemoryRequirements real_requirements;
static unsigned oversized;

static void oversized_requirements(VkDevice dev, VkImage image, VkMemoryRequirements *out)
{
    real_requirements(dev, image, out);
    out->size = (2ull << 30) + 1;
    oversized++;
}

static void stripe(const char *mode, stripe_case which, unsigned expected)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static rl_ctx c;
    static uint8_t mem[0x10000];
    static nvn_gfx st;
    replay r = { .c = &c, .mem = mem, .st = &st };
    nvn_test_guest_memory(mem, sizeof mem);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("picture.aa", mode), RL_SETTING_OK);
    CHECK(nvn_pool_make(0x100, 0, sizeof mem, 0x2a1));
    vimg *color = make_target(&r, 0x200, 0x4000, 8, 37);
    vimg *depth = make_target(&r, 0x300, 0x8000, 8, 52);
    vimg *other = make_target(&r, 0x400, 0x4000, 4, 37);
    CHECK(color && depth && other && color != other);
    st.ncolor = 1;
    st.color[0] = (rt){ .v = color, .view = color->view, .format = color->format, .layers = 1 };
    if (which != COLOR_ONLY)
        st.depth = (rt){ .v = depth, .view = depth->view, .format = depth->format, .layers = 1 };
    nvn_module fs = { .reads_frag_coord = which == FRAG_COORD };
    VkRect2D area;
    nvn_vk_pass_next_writes(1);
    if (which == OVER_BUDGET) {
        real_requirements = (PFN_vkGetImageMemoryRequirements)g.fns.f[VKG_vkGetImageMemoryRequirements];
        g.fns.f[VKG_vkGetImageMemoryRequirements] = (void (*)(void))oversized_requirements;
    }
    bool opened = nvn_vk_begin_geometry(&r, &area, false, &fs);
    if (which == OVER_BUDGET) {
        g.fns.f[VKG_vkGetImageMemoryRequirements] = (void (*)(void))real_requirements;
        CHECK_EQ(oversized, 1u);
    }
    CHECK(opened);
    CHECK_EQ(area.extent.width, 8u);
    VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
    VkClearRect rect = { .rect = area, .layerCount = 1 };
    VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &rect);
    rect.rect.extent.width = 1;
    clear.clearValue.color.float32[0] = 1;
    VK(vkCmdClearAttachments)(g.cb, 1, &clear, 1, &rect);
    nvn_vk_written(color);
    if (which == ALIAS)
        CHECK(nvn_vk_image(&r, 0x400) == other);
    uint8_t *pixels = nvn_vk_read_rgba8(&r, which == ALIAS ? other : color);
    CHECK(pixels);
    unsigned first = pixels[0], second = pixels[4];
    free(pixels);
    CHECK_EQ(abs((int)first - (int)expected) <= 1 ? expected : first, expected);
    CHECK_EQ(second, 0u);
}

TEST(nvn_ssaa_resolves_guest_pixels) { stripe("ssaa2", DIRECT, 128); }
TEST(nvn_ssaa_fractional_scale_resolves_guest_pixels) { stripe("ssaa15", DIRECT, 191); }
TEST(nvn_ssaa_double_halving_resolves_guest_pixels) { stripe("ssaa4", DIRECT, 64); }
TEST(nvn_ssaa_alias_reads_resolved_pixels) { stripe("ssaa2", ALIAS, 128); }
TEST(nvn_ssaa_frag_coord_pass_uses_native_pixels) { stripe("ssaa2", FRAG_COORD, 255); }
TEST(nvn_ssaa_color_only_pass_uses_native_pixels) { stripe("ssaa2", COLOR_ONLY, 255); }
TEST(nvn_ssaa_pass_over_budget_uses_native_pixels) { stripe("ssaa2", OVER_BUDGET, 255); }
TEST(nvn_ssaa_off_uses_native_pixels) { stripe("off", DIRECT, 255); }
