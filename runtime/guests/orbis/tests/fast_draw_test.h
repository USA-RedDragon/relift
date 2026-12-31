#ifdef RL_ORBIS_TEST_FAST_DRAW
#include "draw.h"
#include "fast_draw_internal.h"

enum { FAST_W = 16, FAST_H = 8, FAST_AREA = FAST_W * FAST_H };

static struct {
    rlvk_handle output, reader;
    PFN_vkCmdDrawIndexedIndirect indirect;
    PFN_vkCmdBindIndexBuffer bind;
    unsigned draws, binds, barriers, poisoned;
    bool bad, poison, fail_wait, change;
} trace_draw;

static void RLVK_CALL trace_sets(rlvk_handle dev, uint32_t n, const rlvk_write_descriptor_set *w,
                                 uint32_t copies, const void *copy)
{
    for (unsigned i = 0; i < n; ++i) {
        if (w[i].dstBinding == 2) {
            if (fast_vk.waits == 2 * trace_draw.draws)
                trace_draw.output = w[i].pBufferInfo->buffer;
            else
                trace_draw.reader = w[i].pBufferInfo->buffer;
        }
    }
    fast_vk.real->vkUpdateDescriptorSets(dev, n, w, copies, copy);
}

static void RLVK_CALL trace_bind(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkIndexType type)
{
    ++trace_draw.binds;
    trace_draw.bad |= (rlvk_handle)buffer != trace_draw.output || offset != 512 * 4 || type != VK_INDEX_TYPE_UINT32;
    trace_draw.bind(cmd, buffer, offset, type);
}

static void RLVK_CALL trace_indirect(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset,
                                     uint32_t count, uint32_t stride)
{
    ++trace_draw.draws;
    trace_draw.bad |= !trace_draw.output || trace_draw.reader != trace_draw.output ||
                      (rlvk_handle)buffer != trace_draw.output || offset != 896 * 4 || count != 1 || stride != 20 ||
                      trace_draw.binds != trace_draw.draws || trace_draw.barriers != trace_draw.draws;
    trace_draw.indirect(cmd, buffer, offset, count, stride);
}

static rlvk_proc RLVK_CALL trace_resolve(rlvk_handle dev, const char *name)
{
    if (!strcmp(name, "vkCmdDrawIndexedIndirect"))
        return (rlvk_proc)trace_indirect;
    if (!strcmp(name, "vkCmdBindIndexBuffer"))
        return (rlvk_proc)trace_bind;
    return fast_vk.real->vkGetDeviceProcAddr(dev, name);
}

static void RLVK_CALL trace_barrier(rlvk_handle cmd, rlvk_flags src, rlvk_flags dst, rlvk_flags deps,
                                    uint32_t n, const rlvk_memory_barrier *m, uint32_t buffers, const void *b,
                                    uint32_t images, const void *im)
{
    if (src == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && dst != VK_PIPELINE_STAGE_HOST_BIT) {
        ++trace_draw.barriers;
        trace_draw.bad |= dst != (VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                                  VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) || n != 1 ||
                          m->srcAccessMask != VK_ACCESS_SHADER_WRITE_BIT ||
                          m->dstAccessMask != (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                                               VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    }
    fast_vk.real->vkCmdPipelineBarrier(cmd, src, dst, deps, n, m, buffers, b, images, im);
}

static void RLVK_CALL trace_fill(rlvk_handle cmd, rlvk_handle buf, uint64_t offset, uint64_t bytes, uint32_t value)
{
    if (trace_draw.poison && bytes == 36 * 4) {
        ++trace_draw.poisoned;
        fast_vk.real->vkCmdFillBuffer(cmd, buf, offset, 33 * 4, 0);
        fast_vk.real->vkCmdFillBuffer(cmd, buf, offset + 33 * 4, 4, 1);
        fast_vk.real->vkCmdFillBuffer(cmd, buf, offset + 34 * 4, 8, 0);
    } else {
        fast_vk.real->vkCmdFillBuffer(cmd, buf, offset, bytes, value);
    }
}

static rlvk_result RLVK_CALL trace_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                        uint32_t all, uint64_t timeout)
{
    bool raster = trace_draw.draws == fast_vk.calls;
    fast_vk.failed = raster && trace_draw.fail_wait;
    fast_vk.change = raster && trace_draw.change;
    return fast_wait(dev, n, fences, all, timeout);
}

TEST(orbis_fast_draw_command)
{
    uint32_t data[901] = { [896] = 384, [897] = 1 };
    rl_fast_words record = { data, 901 };
    data[895] = 127;
    CHECK(!rl_fast_check_command(record, 128, 128, 128));
    CHECK(same_reason(rl_fast_check_command(record, 128, 128, 64), "FAST allocation counts"));
    CHECK(same_reason(rl_fast_check_command(record, 128, 129, 128), "FAST allocation counts"));
    CHECK(same_reason(rl_fast_check_command(record, 127, 128, 128), "FAST index"));
    for (unsigned i = 896; i <= 900; ++i) {
        data[i] ^= 1;
        CHECK(same_reason(rl_fast_check_command(record, 128, 128, 128), "FAST indirect record"));
        data[i] ^= 1;
    }
    --record.count;
    CHECK(same_reason(rl_fast_check_command(record, 128, 128, 128), "FAST indirect record"));
}

#include "fast_publish_test.inc"

#ifdef RL_FAST_PAIR_VERSION
#include "fast_pair/bind.inc"
#endif

static void fast_draw_fixture(unsigned publish_waves, const char *linked)
{
    CHECK(rl_orbis_draw_require() && fast_init());
    const rlvk_dev *v = fast_vk.real;
    trace_draw.indirect = (PFN_vkCmdDrawIndexedIndirect)v->vkGetDeviceProcAddr(v->device, "vkCmdDrawIndexedIndirect");
    trace_draw.bind = (PFN_vkCmdBindIndexBuffer)v->vkGetDeviceProcAddr(v->device, "vkCmdBindIndexBuffer");
    CHECK(trace_draw.indirect && trace_draw.bind);
    fast_vk.device.vkGetDeviceProcAddr = trace_resolve;
    fast_vk.device.vkUpdateDescriptorSets = trace_sets;
    fast_vk.device.vkCmdPipelineBarrier = trace_barrier;
    fast_vk.device.vkCmdFillBuffer = trace_fill;
    fast_vk.device.checked_WaitForFences = trace_wait;
    size_t vc = 0, pc = 0, cc = 0;
    char file[64];
    snprintf(file, sizeof file, "%s.vert", linked ? linked : "pos");
    uint32_t *vert = fast_file(file, &vc);
    CHECK(vert);
    uint32_t before[8], after[8], seed[FAST_AREA];
    CHECK(rl_orbis_agc_read(ps_gpu, before, sizeof before));
    for (unsigned i = 0; i < FAST_AREA; ++i)
        seed[i] = 0x76345200u + i;
    for (unsigned waves = 1; waves <= 2; ++waves) {
        if (publish_waves && waves != publish_waves)
            continue;
        fast_fixture f = { 0 };
        CHECK(linked ? fast_load_named(&f, waves, linked) : fast_load(&f, waves));
        unsigned params = f.c.link_key[2], clip = f.c.link_key[1], inputs = f.c.link_key[5], flat = f.c.link_key[6];
        bool native = inputs > 1 || (inputs && !flat);
        const char *pixel = native ? (inputs == 1 ? "smooth" : linked) : inputs ? "flat" : "pos";
        const char *module = "frag", *source = "code";
#ifdef RL_FAST_PAIR_VERSION
        pair_fixture binding;
        if (!native) {
            module = "bound";
            source = "bind";
        }
#endif
        snprintf(file, sizeof file, "%s.%s", pixel, module);
        uint32_t *frag = fast_file(file, &pc);
        snprintf(file, sizeof file, "%s.%s", pixel, source);
        uint32_t *code = native ? NULL : fast_file(file, &cc);
        CHECK(frag && (native || code));
        rl_orbis_graphics ps = { .spv = frag, .spv_bytes = pc * 4,
            .stage = 1, .wave_size = 64, .rsrc1_mode = 0xc0000, .color_format = 9 };
        rl_orbis_fast_launch *l = &f.match.launch;
        l->primitive = RL_ORBIS_PRIM_POINTS;
        l->stages = 0x82030;
        l->idx_format = f.c.idx_format = 1;
        l->pos_format = f.c.pos_format = clip ? 0x44 : 4;
        f.c.vs_out_cntl = clip ? 0x400000 | clip : 0;
        l->out_config = f.c.out_config = params ? 2 * (params - 1) : 128;
        l->out_primitive = 2;
        f.c.reader = (rl_fast_words){ vert, vc };
        rl_fast_pair_input d = { .match = &f.match, .candidate = &f.c, .variant = f.match.variant, .pixel = &ps,
            .reader = f.c.reader, .fragment = { frag, pc }, .version = 1, .complete = 1,
            .clip = clip, .clip_distance = 1, .max_clip = 8, .max_combined = 8,
            .profile = RL_FAST_PS_CATALOG, .pixel_count = 1, .rsrc1 = ps.rsrc1_mode, .topology = RL_ORBIS_PRIM_TRIANGLES,
            .samples = 1, .sample_mask = 1, .colors = 1, .color_format = 9, .target_mask = 15, .shader_mask = 15,
            .unorm8 = 1, .width = FAST_W, .height = FAST_H, .private_abi = 1, .fragment_atomics = 1, .int64 = 1,
            .raster = { .viewport_enabled = true, .w0_format = true, .dx_clip = true, .width = FAST_W,
                        .height = FAST_H, .max_depth = 1, .right = FAST_W, .bottom = FAST_H } };
        d.input_count = inputs;
        CHECK(inputs <= 32);
        d.input_written = inputs == 32 ? UINT32_MAX : (1u << inputs) - 1;
        for (unsigned i = 0; i < inputs; ++i)
            d.controls[i] = i | (((flat >> i) & 1) << 10);
#ifdef RL_FAST_PAIR_VERSION
        d.version = RL_FAST_PAIR_VERSION;
#endif
        if (native) {
            d.profile = RL_FAST_PS_AUTHORED;
            d.input_addr = d.input_ena = ps.ps_input_addr = 2;
            ps.requirements = RL_ORBIS_PS_PERSP_PARAM0;
            ps.shader_mask = 15;
            ps.flat_params = flat;
            for (unsigned i = 0; i < inputs; ++i)
                ps.param_channels[i / 8] |= 1u << (4 * (i % 8));
        } else {
#ifdef RL_FAST_PAIR_VERSION
            CHECK(bind_fixture(&d, &ps, &binding, code, cc));
#else
            ps.requirements = inputs ? RL_ORBIS_PS_FLAT_PARAM0 : RL_ORBIS_PS_NO_LIVE_INPUTS;
            ps.code = code;
            ps.code_bytes = cc * 4;
            d.original = (rl_fast_words){ code, cc };
#endif
        }
        d.max_outputs = 4 + 4 * inputs + (clip == 15 ? 4 : clip);
        d.max_inputs = 4 * inputs;
        rl_fast_pair_input short_draw = d;
        --short_draw.max_outputs;
        rl_fast_pair rejected;
        const char *reason = rl_orbis_fast_pair(&f.match, &short_draw, &rejected);
        bool counted_position = same_reason(reason, "FAST maxVertexOutputComponents");
        CHECK(counted_position);
        if (linked) {
            rl_fast_pair pair;
            const char *why = rl_orbis_fast_pair(&f.match, &d, &pair);
            if (why)
                fprintf(stderr, "FAST linked pair %s: %s\n", linked, why);
            CHECK(!why);
            CHECK_EQ(pair.count, inputs);
            CHECK_EQ(f.c.publication_abi, params > 9 ? 3 : 2);
            CHECK_EQ(f.c.publication_words, (params > 9 ? 914 : 910) + 512 * (params + !!clip));
        }
        if (publish_waves) {
            publish_cases(&f, &d, waves);
            free(f.program);
            free(f.bank);
            free(frag);
            free(code);
            break;
        }
        rl_fast_target target = { .seed = (const uint8_t *)seed, .bytes = sizeof seed };
        rl_fast_pixels result = { 0 };
        unsigned calls = fast_vk.calls;
        CHECK(same_reason(rl_fast_draw(&d, &f.in, &target, &result), "FAST wave to group mapping"));
        target.authored_group = true;
        CHECK(same_reason(rl_fast_draw(&d, &f.in, &target, &result), "FAST start vectors"));
        target.authored_vectors = true;
        d.blend = 1;
        CHECK(same_reason(rl_fast_draw(&d, &f.in, &target, &result), "FAST blend"));
        d.blend = 0;
        d.clip = 1;
        CHECK(same_reason(rl_fast_draw(&d, &f.in, &target, &result), "clip"));
        d.clip = 0;
        CHECK(!result.pixels && fast_vk.calls == calls);
        for (unsigned pass = 0; pass < 4; ++pass) {
            unsigned draws = trace_draw.draws, waits = fast_vk.waits;
            if (pass == 1) {
                for (unsigned i = 0; i < f.c.row_count; ++i)
                    if (f.rows[i].reg == 7)
                        f.vectors[0][i].value[1] = 2 | 1 << 10;
            }
            if (pass >= 2) {
                for (unsigned i = 0; i < f.c.user_count; ++i) {
                    unsigned reg = f.c.users[i];
                    if (reg == 0 || reg == 2 || reg == 8 || reg == 9) {
                        uint32_t active = reg == 0 ? 15 : reg == 2 ? 4 : reg == 8 ? 2 << 12 : 3;
                        l->user[i] = pass == 2 ? 0 : active;
                    }
                }
                f.wave[0].vcc_hi = pass == 2 ? 0 : 1;
            }
            trace_draw.poison = pass == 3;
            const char *why = rl_fast_draw(&d, &f.in, &target, &result);
            if (why)
                fprintf(stderr, "FAST draw %u/%u: %s\n", waves, pass, why);
            CHECK(!trace_draw.bad && trace_draw.draws == draws + 1 && fast_vk.waits == waits + 2);
            CHECK(rl_orbis_agc_read(ps_gpu, after, sizeof after) && !memcmp(before, after, sizeof before));
            if (pass == 3) {
                CHECK_EQ(trace_draw.poisoned, waves);
                bool refused_fault = same_reason(why, "FAST fragment fault") && !result.pixels && !result.bytes;
                CHECK(refused_fault);
                continue;
            }
            CHECK(!why && result.pixels && result.bytes == sizeof seed);
            for (unsigned i = 0; i < FAST_AREA; ++i) {
                unsigned x = i % FAST_W, y = i / FAST_W;
                bool red = pass == 0 ? x < FAST_W / 2 : pass == 1 && x + y < FAST_H - 1;
                uint32_t value;
                memcpy(&value, result.pixels + 4 * i, 4);
                CHECK_EQ(value, red ? 0xff0000ffu : seed[i]);
                CHECK_EQ(seed[i], 0x76345200u + i);
            }
            free(result.pixels);
            result = (rl_fast_pixels){ 0 };
        }
        trace_draw.poison = false;
        if (waves == 2) {
            trace_draw.fail_wait = true;
            CHECK(same_reason(rl_fast_draw(&d, &f.in, &target, &result), "FAST draw fence"));
            CHECK(!result.pixels && !result.bytes);
            trace_draw.fail_wait = false;
            rl_vkdev_reap();
            trace_draw.change = true;
            CHECK(same_reason(rl_fast_draw(&d, &f.in, &target, &result), "FAST input changed"));
            CHECK(fast_vk.changed && !result.pixels && !result.bytes);
            trace_draw.change = false;
            CHECK(fast_seed(before[0]));
            unsigned draws = trace_draw.draws;
            CHECK_EQ(f.rows[0].reg, 0);
            for (unsigned i = 0; i < 64; ++i)
                f.vectors[1][0].value[i] = 4;
            CHECK(same_reason(rl_fast_draw(&d, &f.in, &target, &result), "FAST worker 1 fault"));
            CHECK(trace_draw.draws == draws && !result.pixels);
        }
        CHECK(rl_orbis_agc_read(ps_gpu, after, sizeof after) && !memcmp(before, after, sizeof before));
        free(f.program);
        free(frag);
        free(code);
    }
    free(vert);
    fast_finish();
}

TEST(orbis_fast_draw_private)
{
    fast_draw_fixture(0, NULL);
}

TEST(orbis_fast_publish_single)
{
    fast_draw_fixture(1, NULL);
}

TEST(orbis_fast_publish_peer)
{
    fast_draw_fixture(2, NULL);
}

TEST(orbis_fast_linked_single)
{
    fast_draw_fixture(2, "linked_single");
}

TEST(orbis_fast_linked_three)
{
    fast_draw_fixture(2, "linked_three");
}

TEST(orbis_fast_linked_ten)
{
    fast_draw_fixture(2, "linked_ten");
}

TEST(orbis_fast_linked_edge)
{
    fast_draw_fixture(2, "linked_edge");
}

TEST(orbis_fast_linked_four)
{
    fast_draw_fixture(2, "linked_four");
}

TEST(orbis_fast_linked_many)
{
    fast_draw_fixture(2, "linked_many");
}

TEST(orbis_fast_linked_mixed)
{
    fast_draw_fixture(2, "linked_mixed");
}

TEST(orbis_fast_linked_smooth)
{
    fast_draw_fixture(2, "linked_smooth");
}
#endif
