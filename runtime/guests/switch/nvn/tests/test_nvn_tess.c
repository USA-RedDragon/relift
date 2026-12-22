#include "arm64.h"
#include "hos.h"
#include "nvn_module.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"
#include "tess_fixture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool add_tess_stage(replay *r, unsigned sph, const uint32_t *spirv, unsigned bytes)
{
    uint64_t code = 0x1000 + 0x100 * sph, length;
    uint32_t header = (sph == 5 ? 2u : 1u) | (4u << 5) | (sph << 10);
    uint8_t *mem = (uint8_t *)r->mem;
    memcpy(mem + code, &header, sizeof header);
    memcpy(mem + code + 128, (uint8_t[]){ 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 }, 12);
    char key[65];
    if (!nvn_shader_key(r->mem, code, key, &length))
        return false;
    int stage = nvn_shader_stage(r->mem, code);
    uint64_t prog = 0x2000 + 0x100 * sph;
    if (stage < 0 || stage >= 5 || !nvn_program_test_make(prog, code))
        return false;
    nvn_cmd bind = { .op = NVN_CMD_BIND_PROGRAM, .x = { 0, prog, 1u << stage } };
    if (nvn_draw_cmd(r, &bind) != RL_OK || r->st->code[stage] != code)
        return false;
    uint8_t table[70] = "RLSPV002";
    table[8] = 1;
    for (unsigned j = 0; j < 32; j++)
        if (sscanf(key + 2 * j, "%2hhx", &table[12 + j]) != 1)
            return false;
    table[44] = 60;
    uint32_t stored = bytes + 10, words = bytes / 4, frame_size = bytes - 256, block = (bytes << 3) | 1;
    memcpy(table + 52, &stored, 4);
    memcpy(table + 56, &words, 4);
    memcpy(table + 60, (uint8_t[]){ 0x28, 0xb5, 0x2f, 0xfd, 0x60 }, 5);
    memcpy(table + 65, &frame_size, 2);
    memcpy(table + 67, &block, 3);
    char dir[512], spv_path[560], spi_path[560];
    const char *tmp = getenv("TMPDIR");
    if (!tmp || snprintf(dir, sizeof dir, "%s/nvn-tess-XXXXXX", tmp) >= (int)sizeof dir || !mkdtemp(dir))
        return false;
    snprintf(spv_path, sizeof spv_path, "%s/table.rlspv", dir);
    snprintf(spi_path, sizeof spi_path, "%s/table.rlspi", dir);
    FILE *spv = fopen(spv_path, "wb"), *spi = fopen(spi_path, "wb");
    bool ok = spv && spi && fwrite(table, sizeof table, 1, spv) && fwrite(spirv, bytes, 1, spv) &&
              fwrite("RLSPI006\0\0\0\0", 12, 1, spi);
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

static void stage_layout(rl_ctx *c, uint8_t *memory, uint64_t prog, uint64_t code, uint64_t control)
{
    memcpy(memory + 0x2800, (uint64_t[]){ code, control }, 16);
    c->x[0] = prog;
    c->x[1] = 1;
    c->x[2] = 0x2800;
    nvnh_nvnProgramSetShaders(c, memory);
    CHECK_EQ(c->x[0], 1u);
}

static void check_layout_changes(replay *r, vimg *v, nvn_cmd *draw, const uint32_t *quad)
{
    const uint64_t program = 0x2700, ctl = 0x3000;
    uint8_t *memory = (uint8_t *)r->mem;
    uint64_t eval = r->st->code[4];
    r->c->x[0] = program;
    nvnh_nvnProgramInitialize(r->c, memory);
    CHECK_EQ(r->c->x[0], 1u);
    memcpy(memory + ctl, (uint32_t[]){ 0x98761234, 201, 17 }, 12);
    memory[ctl + 0x56] = 4;
    const unsigned domains[] = { 4, 7, 4, 4, 4 };
    uint32_t triangle[32 * 32] = { 0 };
    for (unsigned i = 0; i < sizeof domains / sizeof *domains; i++) {
        if (i == 3) {
            r->st->have_polygon = true;
            r->st->gen_polygon = 1;
            const uint32_t polygon[] = { VK_CULL_MODE_BACK_BIT, nvn_device_origin_mode() == NVN_ORIGIN_UPPER_LEFT, 2, 0 };
            for (unsigned j = 0; j < 4; j++) {
                r->st->dec.poly[j].ret = polygon[j];
                rl_gen_memo_set(&r->st->dec.poly[j].m, r->st->gen_polygon);
            }
        }
        uint32_t winding = i == 3 ? 0x900 : 0x901;
        memcpy(memory + ctl + 0x58, (uint32_t[]){ domains[i], 0x202, 0, winding, 1, 1, 1, 1 }, 32);
        stage_layout(r->c, memory, program, eval, ctl);
        uint32_t overwritten_domain = 7;
        memcpy(memory + ctl + 0x58, &overwritten_domain, sizeof overwritten_domain);
        nvn_cmd bind = { .op = NVN_CMD_BIND_PROGRAM, .x = { 0, program, 1u << 4 } };
        CHECK_EQ(nvn_draw_cmd(r, &bind), RL_OK);
        CHECK_EQ(r->st->code[4], eval);
        CHECK(nvn_vk_begin(r));
        VkClearColorValue black = { 0 };
        VkImageSubresourceRange range = nvn_vk_image_range(v);
        VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &range);
        nvn_vk_barrier(g.cb);
        CHECK_EQ(nvn_draw_cmd(r, draw), RL_OK);
        nvn_vk_end_rendering();
        uint32_t *pixels = (uint32_t *)nvn_vk_read_rgba8(r, v);
        CHECK(pixels != NULL);
        if (!pixels)
            return;
        unsigned mismatches = 0;
        for (unsigned y = 0; y < 32; y++)
            for (unsigned x = 0; x < 32; x++) {
                int u = (int)x * 2 - 31, vy = (int)y * 2 + 1;
                int bend = u < 16 ? u : 32 - u;
                bool covered = u > 0 && 2 * vy >= 2 * u + bend && 2 * vy < 64 + bend;
                unsigned index = 32 * y + x;
                if (!i)
                    triangle[index] = covered ? UINT32_MAX : 0;
                mismatches += pixels[index] != (i == 1 ? quad[index] : i == 3 ? 0 : triangle[index]);
            }
        CHECK_EQ(mismatches, 0u);
        free(pixels);
    }
}

static void run_quad_patch(unsigned mode, bool control, bool evaluation, unsigned patch_size, bool accepted,
                           bool layout_changes)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("host tessellation shaders", g.tessellation_shader))
        return;
    static const rl_guest_desc guest = { .name = "tess-test", .page_size = 4096, .address_bits = 36, .tick_hz = 19200000 };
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
    CHECK(add_tess_stage(&r, 1, tess_vert, sizeof tess_vert));
    CHECK(add_tess_stage(&r, 5, tess_frag, sizeof tess_frag));
    if (control)
        CHECK(add_tess_stage(&r, 2, tess_tesc, sizeof tess_tesc));
    if (evaluation)
        CHECK(add_tess_stage(&r, 3, tess_tese, sizeof tess_tese));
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
    CHECK(nvn_vk_begin(&r));
    VkClearColorValue black = { 0 };
    VkImageSubresourceRange range = nvn_vk_image_range(v);
    VK(vkCmdClearColorImage)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &range);
    nvn_vk_barrier(g.cb);
    nvn_cmd size = { .op = NVN_CMD_SET_PATCH_SIZE, .x = { 0, patch_size } };
    nvn_cmd draw = { .op = NVN_CMD_DRAW_ARRAYS, .x = { 0, mode, 0, accepted ? 3 : 4 } };
    CHECK_EQ(nvn_draw_cmd(&r, &size), RL_OK);
    int rc = nvn_draw_cmd(&r, &draw);
    CHECK_EQ(rc, accepted ? RL_OK : RL_PENDING);
    if (!accepted)
        CHECK_EQ(rl_common(&c)->pend.kind, RL_PEND_EXIT_PROCESS);
    nvn_vk_end_rendering();
    uint8_t *pixels = nvn_vk_read_rgba8(&r, v);
    CHECK(pixels && !memcmp(pixels, (uint8_t[32 * 32 * 4]){ 0 }, 32 * 32 * 4));
    free(pixels);
    if (!accepted || rc != RL_OK)
        return;
    draw.x[3] = 4;
    rc = nvn_draw_cmd(&r, &draw);
    CHECK_EQ(rc, RL_OK);
    if (rc != RL_OK)
        return;
    nvn_vk_end_rendering();
    uint32_t *rgba = (uint32_t *)nvn_vk_read_rgba8(&r, v);
    CHECK(rgba != NULL);
    if (!rgba)
        return;
    unsigned mismatches = 0;
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++) {
            unsigned bend = x < 16 ? 0 : x < 24 ? (x - 15) / 2 : (32 - x) / 2;
            uint32_t expected = x >= 16 && y >= bend && y < bend + 16 ? UINT32_MAX : 0;
            mismatches += rgba[32 * y + x] != expected;
        }
    CHECK_EQ(mismatches, 0u);
    if (layout_changes)
        check_layout_changes(&r, v, &draw, rgba);
    free(rgba);
    nvn_shader_added_reset();
}

TEST(nvn_tess_subdivides_a_complete_quad_patch) { run_quad_patch(NVN_DRAW_PATCHES, true, true, 4, true, false); }
TEST(nvn_tess_rejects_patch_without_control) { run_quad_patch(NVN_DRAW_PATCHES, false, true, 4, false, false); }
TEST(nvn_tess_rejects_patch_without_evaluation) { run_quad_patch(NVN_DRAW_PATCHES, true, false, 4, false, false); }
TEST(nvn_tess_rejects_tessellation_on_triangles) { run_quad_patch(NVN_DRAW_TRIANGLES, true, true, 4, false, false); }
TEST(nvn_tess_rejects_invalid_patch_size) { run_quad_patch(NVN_DRAW_PATCHES, true, true, 33, false, false); }
TEST(nvn_tess_admission_snapshots_layout_for_the_same_shader) { run_quad_patch(NVN_DRAW_PATCHES, true, true, 4, true, true); }

TEST(nvn_tess_nvn1_minor16_inherits_tcs_and_overrides_tes_fields)
{
    uint8_t control[0x868] = { 0 }, evaluation[0x878] = { 0 };
    const uint32_t prefix[] = { 0x98761234, 1, 16 };
    memcpy(control, prefix, sizeof prefix);
    memcpy(evaluation, prefix, sizeof prefix);
    memcpy(control + 0x848, (uint32_t[]){ 7, 0x8e7c, 1, 0x901, 1, 1, 1, 1 }, 32);
    memcpy(evaluation + 0x738, (uint32_t[]){ 0xdead, 0xdead, 0, 0x900 }, 16);
    memcpy(evaluation + 0x868, (uint32_t[]){ 0, 0, 1, 1 }, 16);
    nvn_tess_layout tcs = nvn_tess_decode(true, false, control, sizeof control);
    nvn_tess_layout tes = nvn_tess_decode(true, true, evaluation, sizeof evaluation);
    CHECK_EQ(nvn_tess_parameters(tcs, tes), 0x322u);
    CHECK(nvn_tess_decode(true, true, evaluation, sizeof evaluation - 1).invalid);
    evaluation[0x868] = 2;
    CHECK(nvn_tess_decode(true, true, evaluation, sizeof evaluation).invalid);
}

TEST(nvn_tess_rewrites_winding_and_preserves_single_layout)
{
    const uint32_t layouts[] = { 0x201, 0x312, 0x120, 0x002 };
    const unsigned modes[][4] = { { 22, 1, 4, 0 }, { 24, 3, 5, 0 }, { 25, 2, 5, 0 }, { 24, 1, 5, 10 } };
    for (unsigned i = 0; i < sizeof layouts / sizeof *layouts; i++) {
        size_t count = 0;
        uint32_t *words = nvn_spirv_tess_modes(tess_tese, sizeof tess_tese / 4, layouts[i], &count);
        CHECK(words);
        if (!words)
            continue;
        unsigned seen[26] = { 0 };
        for (size_t j = 5; j < count; j += words[j] >> 16) {
            if (words[j] == 0x30010 && words[j + 2] < 26)
                seen[words[j + 2]]++;
        }
        for (unsigned mode = 1; mode < 26; mode++)
            CHECK_EQ(seen[mode], mode == modes[i][0] || mode == modes[i][1] || mode == modes[i][2] || mode == modes[i][3]);
        free(words);
    }
}
