#include "arm64.h"
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_test_vm.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint32_t quad_frag[] = {
    0x07230203, 0x00010000, 0x0008000b, 0x0000000c, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0006000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x00030010, 0x00000004,
    0x00000007, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021,
    0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
    0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009,
    0x00000003, 0x0004002b, 0x00000006, 0x0000000a, 0x3f800000, 0x0007002c, 0x00000007, 0x0000000b,
    0x0000000a, 0x0000000a, 0x0000000a, 0x0000000a, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
    0x00000003, 0x000200f8, 0x00000005, 0x0003003e, 0x00000009, 0x0000000b, 0x000100fd, 0x00010038,
};

static const uint32_t grid[] = {
    0x07230203, 0x00010600, 0x000d000b, 0x0000002d, 0x00000000, 0x00020011, 0x000014a3, 0x0006000a,
    0x5f565053, 0x5f545845, 0x6873656d, 0x6168735f, 0x00726564, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x000014f5,
    0x00000004, 0x6e69616d, 0x00000000, 0x00000010, 0x00000025, 0x0006014b, 0x00000004, 0x00000026,
    0x00000007, 0x00000007, 0x00000007, 0x00040010, 0x00000004, 0x0000001a, 0x00000004, 0x00040010,
    0x00000004, 0x00001496, 0x00000002, 0x00030010, 0x00000004, 0x000014b2, 0x00030047, 0x0000000d,
    0x00000002, 0x00050048, 0x0000000d, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000d,
    0x00000001, 0x0000000b, 0x00000001, 0x00050048, 0x0000000d, 0x00000002, 0x0000000b, 0x00000003,
    0x00050048, 0x0000000d, 0x00000003, 0x0000000b, 0x00000004, 0x00040047, 0x00000025, 0x0000000b,
    0x000014b0, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015, 0x00000006,
    0x00000020, 0x00000000, 0x0004002b, 0x00000006, 0x00000007, 0x00000001, 0x0004002b, 0x00000006,
    0x00000008, 0x00000004, 0x0004002b, 0x00000006, 0x00000009, 0x00000002, 0x00030016, 0x0000000a,
    0x00000020, 0x00040017, 0x0000000b, 0x0000000a, 0x00000004, 0x0004001c, 0x0000000c, 0x0000000a,
    0x00000007, 0x0006001e, 0x0000000d, 0x0000000b, 0x0000000a, 0x0000000c, 0x0000000c, 0x0004001c,
    0x0000000e, 0x0000000d, 0x00000008, 0x00040020, 0x0000000f, 0x00000003, 0x0000000e, 0x0004003b,
    0x0000000f, 0x00000010, 0x00000003, 0x00040015, 0x00000011, 0x00000020, 0x00000001, 0x0004002b,
    0x00000011, 0x00000012, 0x00000000, 0x0004002b, 0x0000000a, 0x00000013, 0xbf800000, 0x0004002b,
    0x0000000a, 0x00000014, 0x00000000, 0x0004002b, 0x0000000a, 0x00000015, 0x3f800000, 0x0007002c,
    0x0000000b, 0x00000016, 0x00000013, 0x00000013, 0x00000014, 0x00000015, 0x00040020, 0x00000017,
    0x00000003, 0x0000000b, 0x0004002b, 0x00000011, 0x00000019, 0x00000001, 0x0007002c, 0x0000000b,
    0x0000001a, 0x00000015, 0x00000013, 0x00000014, 0x00000015, 0x0004002b, 0x00000011, 0x0000001c,
    0x00000002, 0x0007002c, 0x0000000b, 0x0000001d, 0x00000013, 0x00000015, 0x00000014, 0x00000015,
    0x0004002b, 0x00000011, 0x0000001f, 0x00000003, 0x0007002c, 0x0000000b, 0x00000020, 0x00000015,
    0x00000015, 0x00000014, 0x00000015, 0x00040017, 0x00000022, 0x00000006, 0x00000003, 0x0004001c,
    0x00000023, 0x00000022, 0x00000009, 0x00040020, 0x00000024, 0x00000003, 0x00000023, 0x0004003b,
    0x00000024, 0x00000025, 0x00000003, 0x0004002b, 0x00000006, 0x00000026, 0x00000000, 0x0006002c,
    0x00000022, 0x00000027, 0x00000026, 0x00000007, 0x00000009, 0x00040020, 0x00000028, 0x00000003,
    0x00000022, 0x0004002b, 0x00000006, 0x0000002a, 0x00000003, 0x0006002c, 0x00000022, 0x0000002b,
    0x00000007, 0x0000002a, 0x00000009, 0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003,
    0x000200f8, 0x00000005, 0x000314af, 0x00000008, 0x00000009, 0x00060041, 0x00000017, 0x00000018,
    0x00000010, 0x00000012, 0x00000012, 0x0003003e, 0x00000018, 0x00000016, 0x00060041, 0x00000017,
    0x0000001b, 0x00000010, 0x00000019, 0x00000012, 0x0003003e, 0x0000001b, 0x0000001a, 0x00060041,
    0x00000017, 0x0000001e, 0x00000010, 0x0000001c, 0x00000012, 0x0003003e, 0x0000001e, 0x0000001d,
    0x00060041, 0x00000017, 0x00000021, 0x00000010, 0x0000001f, 0x00000012, 0x0003003e, 0x00000021,
    0x00000020, 0x00050041, 0x00000028, 0x00000029, 0x00000025, 0x00000012, 0x0003003e, 0x00000029,
    0x00000027, 0x00050041, 0x00000028, 0x0000002c, 0x00000025, 0x00000019, 0x0003003e, 0x0000002c,
    0x0000002b, 0x000100fd, 0x00010038,
};

static bool install_stage(replay *r, uint32_t sph, const uint32_t *words, uint32_t bytes)
{
    uint64_t code = 0x1000 + 0x100 * sph, len;
    uint32_t first = (sph == 5 ? 2u : 1u) | (4u << 5) | (sph << 10);
    static const uint8_t end[] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    uint8_t *writable = (uint8_t *)r->mem;
    memcpy(writable + code, &first, 4);
    memcpy(writable + code + 128, end, sizeof end);
    char key[65];
    if (!nvn_shader_key(r->mem, code, key, &len))
        return false;
    r->st->code[sph == 1 ? NVN_STAGE_MESH : 1] = code;
    uint8_t header[70] = "RLSPV002";
    header[8] = 1;
    for (unsigned i = 0; i < 32; i++)
        if (sscanf(key + 2 * i, "%2hhx", &header[12 + i]) != 1)
            return false;
    header[44] = 60;
    uint32_t stored = bytes + 10, count = bytes / 4, size = bytes - 256, block = (bytes << 3) | 1;
    memcpy(header + 52, &stored, 4);
    memcpy(header + 56, &count, 4);
    memcpy(header + 60, (uint8_t[]){ 0x28, 0xb5, 0x2f, 0xfd, 0x60 }, 5);
    memcpy(header + 65, &size, 2);
    memcpy(header + 67, &block, 3);
    char dir[512], path[560], iface[560];
    if (!t_mkdtemp(dir, sizeof dir, "nvn-mesh-XXXXXX"))
        return false;
    snprintf(path, sizeof path, "%s/table.rlspv", dir);
    snprintf(iface, sizeof iface, "%s/table.rlspi", dir);
    FILE *v = fopen(path, "wb"), *i = fopen(iface, "wb");
    uint8_t table[52] = "RLSPI006";
    table[8] = 1;
    memcpy(table + 12, header + 12, 32);
    table[48] = sph == 1 ? 3 : 0;
    nvn_iface_rec meta[] = { { NVN_IFACE_MESH, 7 | 1u << 8 | 1u << 10, 0, 3 },
                             { NVN_IFACE_MESH_LIMITS, 4, 2, 0 }, { NVN_IFACE_MESH_RECORD, 0, 0, 1u << 16 } };
    bool ok = v && i && fwrite(header, sizeof header, 1, v) && fwrite(words, bytes, 1, v) &&
              fwrite(table, sizeof table, 1, i) && fwrite(meta, sizeof meta, 1, i);
    if (v)
        fclose(v);
    if (i)
        fclose(i);
    ok = ok && nvn_shader_added_read(dir) == 1;
    unlink(path);
    unlink(iface);
    rmdir(dir);
    return ok;
}

TEST(nvn_mesh_grid_reads_the_imported_guest_pool)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("mesh shaders", g.mesh_shader))
        return;
    static const rl_guest_desc guest = { .name = "mesh-test", .page_size = 4096, .address_bits = 36,
                                         .tick_hz = 19200000 };
    CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
    static _Alignas(65536) uint8_t mem[0x10000];
    static rl_ctx c;
    static nvn_gfx st;
    nvn_test_guest_memory(mem, sizeof mem);
    nvn_gfx_init(&st);
    replay r = { .c = &c, .mem = mem, .st = &st };
    CHECK(install_stage(&r, 1, grid, sizeof grid));
    CHECK(install_stage(&r, 5, quad_frag, sizeof quad_frag));
    const uint64_t pool = 0x100, tex = 0x200;
    CHECK(rl_mem_base() == mem);
    CHECK(nvn_pool_make(pool, 0x3000, 0xd000, 0x18c));
    nvn_tex_desc desc = { .target = 1, .format = 37, .width = 32, .height = 32, .depth = 1, .levels = 1,
                          .flags = 1u << 4, .stride = 128, .swizzle = { 2, 3, 4, 5 }, .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&desc));
    CHECK(nvn_texture_record(tex, &desc, NULL));
    vimg *v = nvn_vk_image(&r, tex);
    CHECK(v);
    st.ncolor = 1;
    st.color[0] = (rt){ .v = v, .layers = 1, .view = v->view, .format = v->format };
    st.geometry_mode = 1;
    uint64_t addr = nvn_pool_gpu(pool);
    CHECK(nvn_vk_begin(&r));
    nvn_cmd draw = { .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_INDIRECT, .x = { 0, addr, 1, 8 } };
    void *buf;
    uint64_t off;
    CHECK(nvn_guest_buffer(0x3000, 8, &buf, &off));
    VK(vkCmdFillBuffer)(g.cb, buf, off, 4, 1);
    nvn_vk_command_note();
    nvn_vk_mark_write_range(0x3000, 4);
    nvn_vk_barrier(g.cb);
    CHECK(nvn_vk_unsettled(0x3000, 4));
    uint64_t before = nvn_vk_submitted();
    CHECK_EQ(nvn_draw_cmd(&r, &draw), RL_OK);
    if (g.bda && g.multi_draw_indirect && g.draw_mesh_indirect)
        CHECK_EQ(nvn_vk_submitted(), before);
    nvn_vk_end_rendering();
    CHECK(nvn_vk_flush(&r));
    uint8_t *pixels = nvn_vk_read_rgba8(&r, v);
    CHECK(pixels);
    for (unsigned j = 0; j < 4096; j++)
        CHECK_EQ(pixels[j], 255);
    free(pixels);
    nvn_shader_added_reset();
}
