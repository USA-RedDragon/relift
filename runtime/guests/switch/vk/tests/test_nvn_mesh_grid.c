#include "arm64.h"
#include "hos.h"
#include "nvn_priv.h"
#include "nvn_vk.h"
#include "runner.h"
#include "mesh_grid_fixture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void write_u32(uint8_t *data, uint32_t value)
{
    for (unsigned byte = 0; byte < 4; byte++)
        data[byte] = (uint8_t)(value >> (byte * 8));
}

static bool grid_program(replay *r, const char *directory, unsigned stage, const uint32_t *words, uint32_t bytes)
{
    uint64_t code = 0x100 + 32 * stage, length;
    uint8_t *memory = (uint8_t *)r->mem;
    memory[code] = (uint8_t)stage;
    memcpy(memory + code + 16, (uint8_t[]){ 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 }, 12);
    char key[65];
    if (!nvn_shader_key(memory, code, key, &length) || length != 32)
        return false;
    uint8_t spv[60] = "RLSPV002", spi[68] = "RLSPI006", frame[13] = { 0x28, 0xb5, 0x2f, 0xfd, 0xa0 };
    spv[8] = spi[8] = 1;
    for (unsigned i = 0; i < 32; i++) {
        if (sscanf(key + 2 * i, "%2hhx", &spv[12 + i]) != 1)
            return false;
        spi[12 + i] = spv[12 + i];
    }
    write_u32(frame + 5, bytes);
    write_u32(frame + 9, (bytes << 3) | 1u);
    write_u32(spv + 44, sizeof spv);
    write_u32(spv + 52, bytes + 12);
    write_u32(spv + 56, bytes / 4);
    if (stage != 1) {
        spi[48] = 1;
        write_u32(spi + 52, NVN_IFACE_MESH);
        write_u32(spi + 56, stage | 0x100u);
    }
    char vp[560], ip[560];
    snprintf(vp, sizeof vp, "%s/table.rlspv", directory);
    snprintf(ip, sizeof ip, "%s/table.rlspi", directory);
    FILE *v = fopen(vp, "wb"), *i = fopen(ip, "wb");
    bool ok = v && i && fwrite(spv, sizeof spv, 1, v) && fwrite(frame, 12, 1, v) &&
              fwrite(words, bytes, 1, v) && fwrite(spi, stage == 1 ? 52 : 68, 1, i);
    if (v && fclose(v))
        ok = false;
    if (i && fclose(i))
        ok = false;
    ok = ok && nvn_shader_added_read(directory) == 1;
    unlink(vp);
    unlink(ip);
    r->st->code[stage] = code;
    return ok;
}

static unsigned dispatched;
static void intercept_grid(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    (void)cb;
    (void)x;
    (void)y;
    (void)z;
    dispatched++;
}

static void run_grid(nvn_cmd cmd, const uint32_t records[][3], unsigned supplied, unsigned active, uint32_t count,
                     unsigned rejected, bool disable_mesh, bool stop)
{
    static const rl_guest_desc guest = { .name = "grid-test", .page_size = 4096, .address_bits = 36, .tick_hz = 19200000 };
    CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("task and mesh shaders", g.mesh_shader))
        return;
    bool counted = cmd.op == NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT_COUNT;
    bool multi = counted || cmd.op == NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT;
    if ((counted && !T_NEED_FEATURE("draw indirect count", g.draw_indirect_count)) ||
        (multi && !T_NEED_FEATURE("multi-draw indirect", g.multi_draw_indirect)))
        return;
    static _Alignas(65536) uint8_t memory[0x10000];
    static nvn_gfx state;
    rl_ctx c = { 0 };
    replay r = { .mem = memory, .c = &c, .st = &state };
    rl_set_mem_base(memory);
    hos.vm.base = memory;
    hos.vm.host_page = (uint64_t)sysconf(_SC_PAGESIZE);
    hos.vm.size = sizeof memory;
    nvn_gfx_init(&state);
    state.geometry_mode = 1;
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    CHECK(tmp && snprintf(dir, sizeof dir, "%s/nvn-grid-XXXXXX", tmp) < (int)sizeof dir && mkdtemp(dir));
    CHECK(grid_program(&r, dir, NVN_STAGE_TASK, grid_task_spv, sizeof grid_task_spv));
    CHECK(grid_program(&r, dir, NVN_STAGE_MESH, grid_mesh_spv, sizeof grid_mesh_spv));
    CHECK(grid_program(&r, dir, 1, grid_frag_spv, sizeof grid_frag_spv));
    rmdir(dir);
    const uint64_t pool = 0x110, texture = 0x210;
    CHECK(nvn_pool_make(pool, 0, sizeof memory, 0x24));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 16, .height = 16, .depth = 1, .levels = 1,
                       .pool = pool, .offset = 0x4000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(texture, &d, NULL));
    vimg *v = nvn_vk_image(&r, texture);
    if (!T_CHECK_SETUP(v && v->view))
        return;
    state.ncolor = 1;
    state.color[0] = (rt){ .v = v, .view = v->view, .format = v->format, .layers = 1 };
    CHECK_EQ(nvn_vk_clear_image(&r, v, 0, 0, 1, (VkRect2D){ { 0, 0 }, { 16, 16 } }, (uint8_t[16]){ 0 }, "grid"), RL_OK);
    if (cmd.op != NVN_CMD_DRAW_MESH_TASKS_3D) {
        uint64_t base = nvn_pool_gpu(pool);
        cmd.x[1] += base;
        VkDeviceSize offset;
        VkBuffer buf = nvn_draw_pool_span(cmd.x[1], 12, 4, &offset);
        CHECK(buf);
        CHECK(nvn_vk_begin(&r));
        uint32_t stride = (uint32_t)cmd.x[counted ? 4 : 3];
        if (!stride)
            stride = 12;
        for (unsigned i = 0; i < supplied; i++)
            VK(vkCmdUpdateBuffer)(g.cb, buf, offset + i * stride, 12, records[i]);
        if (counted) {
            cmd.x[2] += base;
            VkBuffer count_buffer = nvn_draw_pool_span(cmd.x[2], 4, 4, &offset);
            CHECK(count_buffer);
            VK(vkCmdUpdateBuffer)(g.cb, count_buffer, offset, 4, &count);
        }
    }
    if (disable_mesh)
        g.mesh_shader = false;
    if (stop && !disable_mesh) {
        memcpy(g.task_limits, (uint32_t[]){ 4194304, 65536, 65536, 65536 }, sizeof g.task_limits);
        g.draw_mesh_tasks = intercept_grid;
    }
    if (cmd.op == NVN_CMD_DRAW_MESH_TASKS_3D_INDIRECT && rejected)
        g.task_limits[2] = 1;
    int rc = nvn_draw_cmd(&r, &cmd);
    if (stop)
        CHECK_EQ(dispatched, 0u);
    if (disable_mesh)
        g.mesh_shader = true;
    CHECK_EQ(rc, stop ? RL_PENDING : RL_OK);
    if (rc != RL_OK && !stop)
        return;
    nvn_vk_end_rendering();
    const uint8_t *p = nvn_vk_read_rgba8(&r, v);
    CHECK(p);
    if (!p)
        return;
    unsigned mismatches = 0;
    const uint8_t hit[] = { 255, 0, 255, 255 }, blank[] = { 0, 0, 0, 0 };
    for (unsigned y = 0; y < 16; y++)
        for (unsigned x = 0; x < 16; x++) {
            unsigned i = y / 4;
            bool visible = i < active && !(rejected & (1u << i)) &&
                           x % 4 < records[i][0] && y % 4 < records[i][1] && x / 4 < records[i][2];
            mismatches += memcmp(p + 4 * ((15 - y) * 16 + x), visible ? hit : blank, 4) != 0;
        }
    CHECK_EQ(mismatches, 0u);
    free((void *)p);
}

TEST(nvn_mesh_xyz_direct_coordinates)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_DRAW_MESH_TASKS_3D, .x = { 0, 3, 2, 2 } },
             (const uint32_t[][3]){ { 3, 2, 2 } }, 1, 1, 0, 0, false, false);
}

TEST(nvn_mesh_xyz_zero_axis_is_noop)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_DRAW_MESH_TASKS_3D, .x = { 0, 3, 2, 0 } },
             (const uint32_t[][3]){ { 3, 2, 0 } }, 1, 0, 0, 0, false, false);
}

TEST(nvn_mesh_xyz_direct_rejects_device_limit)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_DRAW_MESH_TASKS_3D, .x = { 0, UINT32_MAX, 2, 2 } },
             (const uint32_t[][3]){ { UINT32_MAX, 2, 2 } }, 1, 0, 0, 0, false, true);
}

TEST(nvn_mesh_xyz_native_requires_host_capability)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_DRAW_MESH_TASKS_3D, .x = { 0, 3, 2, 2 } },
             (const uint32_t[][3]){ { 3, 2, 2 } }, 1, 0, 0, 0, true, true);
}

TEST(nvn_mesh_xyz_device_written_single)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_DRAW_MESH_TASKS_3D_INDIRECT, .x = { 0, 0x1004 } },
             (const uint32_t[][3]){ { 3, 2, 2 } }, 1, 1, 0, 0, false, false);
}

TEST(nvn_mesh_xyz_padded_and_zero_draw_id)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT, .x = { 0, 0x1004, 3, 20 } },
             (const uint32_t[][3]){ { 3, 1, 2 }, { 1, 0, 2 }, { 2, 3, 1 } }, 3, 3, 0, 0, false, false);
}

TEST(nvn_mesh_xyz_packed_records)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT, .x = { 0, 0x1004, 2, 0 } },
             (const uint32_t[][3]){ { 3, 1, 2 }, { 2, 3, 1 } }, 2, 2, 0, 0, false, false);
}

static void run_count(uint32_t count, unsigned active)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_MULTI_DRAW_MESH_TASKS_3D_INDIRECT_COUNT, .x = { 0, 0x1004, 0x1184, 3, 16 } },
             (const uint32_t[][3]){ { 3, 1, 2 }, { UINT32_MAX, 1, 1 }, { 2, 3, 1 }, { -1u, 1, 1 } },
             4, active, count, 2, false, false);
}

TEST(nvn_mesh_xyz_device_written_count) { run_count(2, 2); }
TEST(nvn_mesh_xyz_device_written_count_zero) { run_count(0, 0); }
TEST(nvn_mesh_xyz_device_written_count_clamped) { run_count(UINT32_MAX, 3); }

static void reject_grid(uint32_t x, uint32_t y)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_DRAW_MESH_TASKS_3D, .x = { 0, x, y, 1 } },
             (const uint32_t[][3]){ { x, y, 1 } }, 1, 0, 0, 0, false, true);
}

TEST(nvn_mesh_grid_direct_over_total) { reject_grid(2048, 2049); }
TEST(nvn_mesh_grid_direct_over_axis) { reject_grid(1, 65537); }
TEST(nvn_mesh_grid_direct_count_wrap) { reject_grid(65536, 65536); }

TEST(nvn_mesh_grid_indirect_uses_task_axis_limits)
{
    run_grid((nvn_cmd){ .op = NVN_CMD_DRAW_MESH_TASKS_3D_INDIRECT, .x = { 0, 0x1004 } },
             (const uint32_t[][3]){ { 1, 2, 1 } }, 1, 1, 0, 1, false, false);
}

TEST(nvn_mesh_grid_indirect_device_limits)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes) || !T_NEED_FEATURE("mesh shaders", g.mesh_shader))
        return;
    memcpy(g.mesh_limits, (uint32_t[]){ 4194304, 65536, 65536, 65536 }, sizeof g.mesh_limits);
    replay r = { 0 };
    const uint32_t records[][4] = { { 2048, 2049, 1 }, { 2048, 2048, 1 }, { 65536, 65536, 1 },
                                    { 1, 1, UINT32_MAX }, { 1, 2, 3 }, { UINT32_MAX, 1, 1 } };
    staging src, dst;
    CHECK(nvn_vk_staging_new(&src, sizeof records + 4));
    CHECK(nvn_vk_readback_new(&dst, sizeof records));
    CHECK(nvn_vk_begin(&r));
    VK(vkCmdUpdateBuffer)(g.cb, src.buf, 0, sizeof records, records);
    VK(vkCmdFillBuffer)(g.cb, src.buf, sizeof records, 4, 5);
    nvn_mesh_ind ind = { .grid = true, .src = src.buf, .max = 6, .stride = 16, .cnt = src.buf,
                         .cnt_off = sizeof records };
    uint64_t firsts, count;
    VkBuffer buf = nvn_mesh_ind_device(&firsts, &count);
    CHECK(buf);
    CHECK(nvn_mesh_ind_convert(g.cb, &ind));
    VK(vkCmdCopyBuffer)(g.cb, buf, dst.buf, 1, &(VkBufferCopy){ 0, 0, 72 });
    CHECK(nvn_vk_flush(&r));
    const uint32_t expected[][3] = { { 0 }, { 2048, 2048, 1 }, { 0 }, { 0 }, { 1, 2, 3 }, { UINT32_MAX, 1, 1 } };
    CHECK(!memcmp(dst.map, expected, sizeof expected));
#if defined(RL_DEBUG_STUB)
    char log[4096];
    rl_log_tail(log, sizeof log, 8);
    CHECK(strstr(log, "rejected 3 indirect mesh grid") != NULL);
#endif
    nvn_vk_staging_free(&src);
    nvn_vk_staging_free(&dst);
}
