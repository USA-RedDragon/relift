/**
 * @file test_nvn_interlock_draw.c
 * @brief NVN draws of a fragment program whose interface record says it holds an ordered pixel lock and whose
 * translation has no PixelInterlockOrderedEXT: the runtime splits each into one render pass per primitive, instance by
 * instance (nvn_draw_interlock_counts), and the target holds the same pixels, bit for bit, as the same draw of the same
 * program without the record, for strips (each odd triangle in the host's order, flat colors from the same provoking
 * vertex), fans and instanced lists.
 */
#include "arm64.h"
#include "hos.h"
#include "nvn_module.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/**
 * @brief split.vert by `glslc --target-env=vulkan1.0 -O`:
 *
 * #version 450
 * layout(location = 0) flat out vec4 color;
 * const vec2 pos[8] = vec2[8](vec2(-0.9, -0.9), vec2(-0.9, 0.9), vec2(-0.3, -0.7), vec2(-0.1, 0.8),
 *                             vec2(0.2, -0.9), vec2(0.4, 0.6), vec2(0.9, -0.5), vec2(0.8, 0.9));
 * const vec4 pal[8] = vec4[8](vec4(1, 0, 0, 1), vec4(0, 1, 0, 1), vec4(0, 0, 1, 1), vec4(1, 1, 0, 1),
 *                             vec4(1, 0, 1, 1), vec4(0, 1, 1, 1), vec4(1, 1, 1, 1), vec4(0.5, 0.25, 0, 1));
 * void main() { int i = gl_VertexIndex & 7; gl_Position = vec4(pos[i].x * 0.5 + 0.5 * float(gl_InstanceIndex) - 0.25, pos[i].y, 0.0, 1.0); color = pal[i]; }
 */
static const uint32_t split_vert[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x00000058, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0009000f, 0x00000000, 0x00000004, 0x6e69616d, 0x00000000, 0x0000000a, 0x00000015, 0x00000036,
    0x00000046, 0x00040047, 0x0000000a, 0x0000000b, 0x0000002a, 0x00030047, 0x00000013, 0x00000002,
    0x00050048, 0x00000013, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x00000013, 0x00000001,
    0x0000000b, 0x00000001, 0x00050048, 0x00000013, 0x00000002, 0x0000000b, 0x00000003, 0x00050048,
    0x00000013, 0x00000003, 0x0000000b, 0x00000004, 0x00040047, 0x00000036, 0x0000000b, 0x0000002b,
    0x00030047, 0x00000046, 0x0000000e, 0x00040047, 0x00000046, 0x0000001e, 0x00000000, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006, 0x00000020, 0x00000001,
    0x00040020, 0x00000009, 0x00000001, 0x00000006, 0x0004003b, 0x00000009, 0x0000000a, 0x00000001,
    0x0004002b, 0x00000006, 0x0000000c, 0x00000007, 0x00030016, 0x0000000e, 0x00000020, 0x00040017,
    0x0000000f, 0x0000000e, 0x00000004, 0x00040015, 0x00000010, 0x00000020, 0x00000000, 0x0004002b,
    0x00000010, 0x00000011, 0x00000001, 0x0004001c, 0x00000012, 0x0000000e, 0x00000011, 0x0006001e,
    0x00000013, 0x0000000f, 0x0000000e, 0x00000012, 0x00000012, 0x00040020, 0x00000014, 0x00000003,
    0x00000013, 0x0004003b, 0x00000014, 0x00000015, 0x00000003, 0x0004002b, 0x00000006, 0x00000016,
    0x00000000, 0x00040017, 0x00000017, 0x0000000e, 0x00000002, 0x0004002b, 0x00000010, 0x00000018,
    0x00000008, 0x0004001c, 0x00000019, 0x00000017, 0x00000018, 0x0004002b, 0x0000000e, 0x0000001a,
    0xbf666666, 0x0005002c, 0x00000017, 0x0000001b, 0x0000001a, 0x0000001a, 0x0004002b, 0x0000000e,
    0x0000001c, 0x3f666666, 0x0005002c, 0x00000017, 0x0000001d, 0x0000001a, 0x0000001c, 0x0004002b,
    0x0000000e, 0x0000001e, 0xbe99999a, 0x0004002b, 0x0000000e, 0x0000001f, 0xbf333333, 0x0005002c,
    0x00000017, 0x00000020, 0x0000001e, 0x0000001f, 0x0004002b, 0x0000000e, 0x00000021, 0xbdcccccd,
    0x0004002b, 0x0000000e, 0x00000022, 0x3f4ccccd, 0x0005002c, 0x00000017, 0x00000023, 0x00000021,
    0x00000022, 0x0004002b, 0x0000000e, 0x00000024, 0x3e4ccccd, 0x0005002c, 0x00000017, 0x00000025,
    0x00000024, 0x0000001a, 0x0004002b, 0x0000000e, 0x00000026, 0x3ecccccd, 0x0004002b, 0x0000000e,
    0x00000027, 0x3f19999a, 0x0005002c, 0x00000017, 0x00000028, 0x00000026, 0x00000027, 0x0004002b,
    0x0000000e, 0x00000029, 0xbf000000, 0x0005002c, 0x00000017, 0x0000002a, 0x0000001c, 0x00000029,
    0x0005002c, 0x00000017, 0x0000002b, 0x00000022, 0x0000001c, 0x000b002c, 0x00000019, 0x0000002c,
    0x0000001b, 0x0000001d, 0x00000020, 0x00000023, 0x00000025, 0x00000028, 0x0000002a, 0x0000002b,
    0x0004002b, 0x00000010, 0x0000002e, 0x00000000, 0x00040020, 0x0000002f, 0x00000007, 0x00000019,
    0x00040020, 0x00000031, 0x00000007, 0x0000000e, 0x0004002b, 0x0000000e, 0x00000034, 0x3f000000,
    0x0004003b, 0x00000009, 0x00000036, 0x00000001, 0x0004002b, 0x0000000e, 0x0000003b, 0x3e800000,
    0x0004002b, 0x0000000e, 0x00000041, 0x00000000, 0x0004002b, 0x0000000e, 0x00000042, 0x3f800000,
    0x00040020, 0x00000044, 0x00000003, 0x0000000f, 0x0004003b, 0x00000044, 0x00000046, 0x00000003,
    0x0004001c, 0x00000047, 0x0000000f, 0x00000018, 0x0007002c, 0x0000000f, 0x00000048, 0x00000042,
    0x00000041, 0x00000041, 0x00000042, 0x0007002c, 0x0000000f, 0x00000049, 0x00000041, 0x00000042,
    0x00000041, 0x00000042, 0x0007002c, 0x0000000f, 0x0000004a, 0x00000041, 0x00000041, 0x00000042,
    0x00000042, 0x0007002c, 0x0000000f, 0x0000004b, 0x00000042, 0x00000042, 0x00000041, 0x00000042,
    0x0007002c, 0x0000000f, 0x0000004c, 0x00000042, 0x00000041, 0x00000042, 0x00000042, 0x0007002c,
    0x0000000f, 0x0000004d, 0x00000041, 0x00000042, 0x00000042, 0x00000042, 0x0007002c, 0x0000000f,
    0x0000004e, 0x00000042, 0x00000042, 0x00000042, 0x00000042, 0x0007002c, 0x0000000f, 0x0000004f,
    0x00000034, 0x0000003b, 0x00000041, 0x00000042, 0x000b002c, 0x00000047, 0x00000050, 0x00000048,
    0x00000049, 0x0000004a, 0x0000004b, 0x0000004c, 0x0000004d, 0x0000004e, 0x0000004f, 0x00040020,
    0x00000052, 0x00000007, 0x00000047, 0x00040020, 0x00000054, 0x00000007, 0x0000000f, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003b, 0x0000002f,
    0x00000030, 0x00000007, 0x0004003b, 0x0000002f, 0x0000003e, 0x00000007, 0x0004003b, 0x00000052,
    0x00000053, 0x00000007, 0x0004003d, 0x00000006, 0x0000000b, 0x0000000a, 0x000500c7, 0x00000006,
    0x0000000d, 0x0000000b, 0x0000000c, 0x0003003e, 0x00000030, 0x0000002c, 0x00060041, 0x00000031,
    0x00000032, 0x00000030, 0x0000000d, 0x0000002e, 0x0004003d, 0x0000000e, 0x00000033, 0x00000032,
    0x0004003d, 0x00000006, 0x00000037, 0x00000036, 0x0004006f, 0x0000000e, 0x00000038, 0x00000037,
    0x00050081, 0x0000000e, 0x00000057, 0x00000033, 0x00000038, 0x00050085, 0x0000000e, 0x0000003a,
    0x00000034, 0x00000057, 0x00050083, 0x0000000e, 0x0000003c, 0x0000003a, 0x0000003b, 0x0003003e,
    0x0000003e, 0x0000002c, 0x00060041, 0x00000031, 0x0000003f, 0x0000003e, 0x0000000d, 0x00000011,
    0x0004003d, 0x0000000e, 0x00000040, 0x0000003f, 0x00070050, 0x0000000f, 0x00000043, 0x0000003c,
    0x00000040, 0x00000041, 0x00000042, 0x00050041, 0x00000044, 0x00000045, 0x00000015, 0x00000016,
    0x0003003e, 0x00000045, 0x00000043, 0x0003003e, 0x00000053, 0x00000050, 0x00050041, 0x00000054,
    0x00000055, 0x00000053, 0x0000000d, 0x0004003d, 0x0000000f, 0x00000056, 0x00000055, 0x0003003e,
    0x00000046, 0x00000056, 0x000100fd, 0x00010038,
};

/**
 * @brief split.frag by `glslc --target-env=vulkan1.0 -O`:
 *
 * #version 450
 * layout(location = 0) flat in vec4 color;
 * layout(location = 0) out vec4 o;
 * void main() { o = color; }
 */
static const uint32_t split_frag[] = {
    0x07230203, 0x00010000, 0x000d000b, 0x0000000d, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0007000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000b, 0x00030010,
    0x00000004, 0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00030047, 0x0000000b,
    0x0000000e, 0x00040047, 0x0000000b, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
    0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009,
    0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000007, 0x0004003b, 0x0000000a, 0x0000000b,
    0x00000001, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005,
    0x0004003d, 0x00000007, 0x0000000c, 0x0000000b, 0x0003003e, 0x00000009, 0x0000000c, 0x000100fd,
    0x00010038,
};

/** @brief Writes a one-entry table for the program at code (its key) and its interface table with recs, and reads them. */
static bool add_table(replay *r, uint64_t code, const uint32_t *spirv, unsigned bytes, const uint32_t (*recs)[4],
                      uint32_t nrec)
{
    char key[65];
    uint64_t length;
    if (!nvn_shader_key(r->mem, code, key, &length))
        return false;
    uint8_t table[70] = "RLSPV002", head[52] = "RLSPI006";
    table[8] = 1;
    head[8] = 1;
    for (unsigned j = 0; j < 32; j++)
        if (sscanf(key + 2 * j, "%2hhx", &table[12 + j]) != 1)
            return false;
    memcpy(head + 12, table + 12, 32);
    memcpy(head + 48, &nrec, 4);
    table[44] = 60;
    uint32_t stored = bytes + 10, words = bytes / 4, frame_size = bytes - 256, block = (bytes << 3) | 1;
    memcpy(table + 52, &stored, 4);
    memcpy(table + 56, &words, 4);
    memcpy(table + 60, (uint8_t[]){ 0x28, 0xb5, 0x2f, 0xfd, 0x60 }, 5);
    memcpy(table + 65, &frame_size, 2);
    memcpy(table + 67, &block, 3);
    char dir[512], spv_path[560], spi_path[560];
    const char *tmp = getenv("TMPDIR");
    if (!tmp || snprintf(dir, sizeof dir, "%s/nvn-lock-XXXXXX", tmp) >= (int)sizeof dir || !mkdtemp(dir))
        return false;
    snprintf(spv_path, sizeof spv_path, "%s/table.rlspv", dir);
    snprintf(spi_path, sizeof spi_path, "%s/table.rlspi", dir);
    FILE *spv = fopen(spv_path, "wb"), *spi = fopen(spi_path, "wb");
    bool ok = spv && spi && fwrite(table, sizeof table, 1, spv) && fwrite(spirv, bytes, 1, spv) &&
              fwrite(head, sizeof head, 1, spi) && (!nrec || fwrite(recs, 16, nrec, spi) == nrec);
    if (spv && fclose(spv))
        ok = false;
    if (spi && fclose(spi))
        ok = false;
    ok = ok && nvn_shader_added_read(dir) == 1;
    unlink(spv_path);
    unlink(spi_path);
    rmdir(dir);
    return ok;
}

/** @brief Makes a program of the SPH stage sph at a code address of its own (variant changes its key) and binds it. */
static bool add_stage(replay *r, unsigned sph, unsigned variant, const uint32_t *spirv, unsigned bytes, bool lock)
{
    uint64_t code = 0x1000 + 0x100 * (sph + 8 * variant);
    uint32_t header = (sph == 5 ? 2u : 1u) | (4u << 5) | (sph << 10);
    uint8_t *mem = (uint8_t *)r->mem;
    memcpy(mem + code, &header, sizeof header);
    mem[code + 4] = (uint8_t)variant;
    memcpy(mem + code + 128, (uint8_t[]){ 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 }, 12);
    static const uint32_t interlock[1][4] = { { NVN_IFACE_INTERLOCK, 0, 0, 0 } };
    if (!add_table(r, code, spirv, bytes, interlock, lock ? 1 : 0))
        return false;
    int stage = nvn_shader_stage(r->mem, code);
    uint64_t prog = 0x2000 + 0x100 * (sph + 8 * variant);
    return stage >= 0 && stage < 5 && nvn_program_test_make(prog, code);
}

/** @brief Binds the program add_stage made for sph and variant. */
static bool bind_stage(replay *r, unsigned sph, unsigned variant)
{
    uint64_t code = 0x1000 + 0x100 * (sph + 8 * variant), prog = 0x2000 + 0x100 * (sph + 8 * variant);
    int stage = nvn_shader_stage(r->mem, code);
    nvn_cmd bind = { .op = NVN_CMD_BIND_PROGRAM, .x = { 0, prog, 1u << stage } };
    return stage >= 0 && nvn_draw_cmd(r, &bind) == RL_OK && r->st->code[stage] == code;
}

static uint32_t *drawn(replay *r, vimg *v, const nvn_cmd *draw)
{
    if (!nvn_vk_begin(r))
        return NULL;
    VkClearColorValue black = { 0 };
    VkImageSubresourceRange range = nvn_vk_image_range(v);
    VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &range);
    nvn_vk_barrier(g.cb);
    if (nvn_draw_cmd(r, draw) != RL_OK)
        return NULL;
    nvn_vk_end_rendering();
    return (uint32_t *)nvn_vk_read_rgba8(r, v);
}

TEST(nvn_interlock_split_draws_match_the_unsplit_draw)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static const rl_guest_desc guest = { .name = "lock-test", .page_size = 4096, .address_bits = 36, .tick_hz = 19200000 };
    CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
    enum { memory_size = 0x10000 };
    CHECK_EQ(rl_vm_init_size(&hos.vm, memory_size, (uint64_t)sysconf(_SC_PAGESIZE)), 0);
    CHECK_EQ(rl_vm_set(&hos.vm, 0, memory_size, RL_VM_RW, MS_NORMAL, RL_VM_DISCARD), 0);
    uint8_t *mem = hos.vm.base;
    rl_set_mem_base(mem);
    static rl_ctx c;
    static nvn_gfx st;
    nvn_gfx_init(&st);
    replay r = { .c = &c, .mem = mem, .st = &st };
    CHECK(add_stage(&r, 1, 0, split_vert, sizeof split_vert, false));
    CHECK(bind_stage(&r, 1, 0));
    CHECK(add_stage(&r, 5, 1, split_frag, sizeof split_frag, false));
    CHECK(add_stage(&r, 5, 2, split_frag, sizeof split_frag, true));
    CHECK(nvn_pool_make(0x100, 0, sizeof mem, 0x2a1));
    nvn_tex_desc desc = { .target = 1, .format = 37, .width = 32, .height = 32, .depth = 1, .levels = 1,
                          .flags = 1u << 4, .stride = 128, .swizzle = { 2, 3, 4, 5 }, .pool = 0x100, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&desc));
    CHECK(nvn_texture_record(0x200, &desc, NULL));
    vimg *v = nvn_vk_image(&r, 0x200);
    CHECK(v != NULL);
    if (!v)
        return;
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    const struct {
        nvn_cmd draw;
        uint64_t passes;
    } cases[] = {
        { { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, NVN_DRAW_TRIANGLE_STRIP, 0, 8 } }, 6 },
        { { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, NVN_DRAW_TRIANGLE_FAN, 1, 7 } }, 5 },
        { { .op = NVN_CMD_DRAW_ARRAYS_INSTANCED, .x = { 0, NVN_DRAW_TRIANGLES, 0, 8, 0, 2 } }, 4 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CHECK(bind_stage(&r, 5, 1));
        uint64_t d0, p0, d1, p1;
        nvn_draw_interlock_counts(&d0, &p0);
        uint32_t *want = drawn(&r, v, &cases[i].draw);
        nvn_draw_interlock_counts(&d1, &p1);
        CHECK(want != NULL);
        CHECK_EQ(p1 - p0, 0u);
        CHECK(bind_stage(&r, 5, 2));
        uint32_t *got = drawn(&r, v, &cases[i].draw);
        nvn_draw_interlock_counts(&d0, &p0);
        CHECK(got != NULL);
        CHECK_EQ(d0 - d1, 1u);
        CHECK_EQ(p0 - p1, cases[i].passes);
        if (want && got) {
            unsigned lit = 0, off = 0;
            for (unsigned p = 0; p < 32 * 32; p++) {
                lit += want[p] != 0;
                off += want[p] != got[p];
            }
            CHECK(lit > 32 * 32 / 8);
            CHECK_EQ(off, 0u);
        }
        free(want);
        free(got);
    }
    nvn_shader_added_reset();
}
