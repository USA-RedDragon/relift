/**
 * @file test_nvn_xfb.c
 * @brief Transform feedback: what the replay keeps of the buffer binds, and the memory path's packing of the records a
 * capturing program wrote (nvn_xfb_pack) as the hardware streams the vertices out.
 */
#include "nvn/nvn.h"
#include "nvn/nvn_capture.h"
#include "nvn/nvn_gs_table.h"
#include "nvn/nvn_module.h"
#include "nvn/nvn_pipe.h"
#include "tc.h"

#include <stdlib.h>
#include <string.h>

/** A legacy pack can supply working shader code but omit the NVN1 control section's capture layout. */
TEST(nvn_xfb_draw_rejects_a_table_missing_the_bound_programs_capture)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t ctl = t_heap(c, 0x200000);
    uint8_t *mem = t_mem();
    rl_st32(mem, ctl, 0x98761234u);
    rl_st32(mem, ctl + 4, 1);
    mem[ctl + 0xdc] = 0x20;
    mem[ctl + 0x4dc] = 3;
    mem[ctl + 0x6dc] = 12;
    mem[ctl + 0x6e8] = 1;
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    st.control[NVN_STAGE_VERTEX] = ctl;
    replay r = { .c = c, .mem = mem, .st = &st };
    static const nvn_module last = { .stage = NVN_STAGE_VERTEX, .key = "no-capture" };
    nvn_xfb_draw x;
    st.xfb.on = true;
    mem[ctl + 0x6ec] = 0;
    st.consts[NVN_STAGE_VERTEX] = nvn_v1_consts(mem, 0, ctl);
    CHECK_EQ(nvn_xfb_draw_prepare(&r, &last, 0, 3, &x), RL_OK);
    mem[ctl + 0x6ec] = 1;
    st.consts[NVN_STAGE_VERTEX] = nvn_v1_consts(mem, 0, ctl);
    memset(mem + ctl, 0, 0x800); /* The application reused its control section after SetShaders. */
    st.xfb.on = false;
    CHECK_EQ(nvn_xfb_draw_prepare(&r, &last, 0, 3, &x), RL_OK);
    st.xfb.on = true;
    CHECK_EQ(nvn_xfb_draw_prepare(&r, &last, 0, 3, &x), RL_PENDING);
}

TEST(nvn_xfb_capacity_stops_one_stream_without_stopping_the_next)
{
    /* A point for buffers 0 and 1 of one stream, a point for buffer 2 of another, then repeat. */
    static const nvn_module m = { .xfb_mask = 7, .xfb_stride = { 4, 4, 4 }, .xfb_record = 24, .xfb_topology = 1 };
    const uint32_t records[][6] = {
        { 11, 1, 21, 1, 0, 0 }, { 0, 0, 0, 0, 31, 1 }, { 12, 1, 22, 1, 0, 0 }, { 0, 0, 0, 0, 32, 1 },
    };
    uint8_t out[3][8] = { 0 };
    uint8_t *dst[4] = { out[0], out[1], out[2] };
    uint64_t size[4] = { 8, 4, 8 };
    uint32_t count[4] = { 0 };
    nvn_xfb_pack(&m, (const uint8_t *)records, 4, dst, size, count);
    CHECK_EQ(count[0], 4u);
    CHECK_EQ(count[1], 4u);
    CHECK_EQ(count[2], 8u);
    CHECK_EQ(rl_ld32(out[0], 4), 0u);
    CHECK_EQ(rl_ld32(out[2], 4), 32u);
}

TEST(nvn_xfb_tracked_strip_keeps_all_expanded_vertices_and_gaps)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000);
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    static const nvn_module m = { .xfb_mask = 1, .xfb_stride = { 8 }, .xfb_record = 12, .xfb_topology = 7,
                                  .xfb_select = { { 0, 0xff } } };
    nvn_xfb_draw draw = { .mem = &m, .slots = 5, .instances = 2 };
    uint8_t counters[16] = { 0 }, scratch[120] = { 0 };
    for (uint32_t i = 0; i < 10; i++) {
        rl_st32(scratch, 12 * i, i);
        rl_st32(scratch, 12 * i + 8, i % 5 + 1);
    }
    st.xfb.counters.map = counters;
    st.xfb.scratch.map = scratch;
    st.xfb.addr[0] = heap;
    st.xfb.size[0] = 256;
    memset(t_mem() + heap, 0xee, 256);
    nvn_capture_force(1);
    nvn_replay_writes_force(1);
    CHECK(nvn_replay_writes_on());
    nvn_lock();
    bool ok = nvn_vk_begin(&r) && nvn_xfb_draw_finish(&r, &draw) == RL_OK && nvn_vk_flush(&r);
    nvn_unlock();
    nvn_replay_writes_force(-1);
    nvn_capture_force(-1);
    CHECK(ok);
    const uint32_t want[] = { 0, 1, 2, 1, 3, 2, 2, 3, 4 };
    CHECK_EQ(rl_ld32(counters, 0), 144u);
    for (uint32_t i = 0; i < 18; i++) {
        CHECK_EQ(rl_ld32(t_mem(), heap + 8 * i), want[i % 9] + 5 * (i / 9));
        CHECK_EQ(rl_ld32(t_mem(), heap + 8 * i + 4), 0xeeeeeeeeu);
    }
}

TEST(nvn_xfb_records_pack_in_slot_order_with_only_the_selected_words)
{
    static nvn_module m;
    memset(&m, 0, sizeof m);
    memset(m.xfb_select, 0xff, sizeof m.xfb_select);
    m.xfb_mask = 1;
    m.xfb_stride[0] = 12;
    m.xfb_record = 16;
    m.xfb_select[0][0] = 0x20;
    m.xfb_select[0][2] = 0x22;
    uint8_t scratch[4 * 16];
    memset(scratch, 0, sizeof scratch);
    for (uint32_t s = 0; s < 4; s++) {
        for (uint32_t w = 0; w < 3; w++)
            rl_st32(scratch, 16 * s + 4 * w, 100 * s + w);
        rl_st32(scratch, 16 * s + 12, s != 1);
    }
    uint8_t buf[64];
    memset(buf, 0xee, sizeof buf);
    uint8_t *dst[4] = { buf, NULL, NULL, NULL };
    uint64_t size[4] = { 32, 0, 0, 0 };
    uint32_t count[4] = { 4, 0, 0, 0 };
    nvn_xfb_pack(&m, scratch, 4, dst, size, count);
    CHECK_EQ(count[0], 28u);
    CHECK_EQ(rl_ld32(buf, 0), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(buf, 4), 0u);
    CHECK_EQ(rl_ld32(buf, 8), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(buf, 12), 2u);
    CHECK_EQ(rl_ld32(buf, 16), 200u);
    CHECK_EQ(rl_ld32(buf, 20), 0xeeeeeeeeu);
    CHECK_EQ(rl_ld32(buf, 24), 202u);
    CHECK_EQ(rl_ld32(buf, 28), 0xeeeeeeeeu);
}

/** Packs five slots of one strip, whose words hold the vertex number and the last word its position plus one. */
static uint32_t pack_strip(uint32_t topology, const uint32_t pos[5], uint32_t out[16])
{
    static nvn_module m;
    memset(&m, 0, sizeof m);
    memset(m.xfb_select, 0xff, sizeof m.xfb_select);
    m.xfb_mask = 1;
    m.xfb_stride[0] = 4;
    m.xfb_record = 8;
    m.xfb_topology = topology;
    m.xfb_select[0][0] = 0x20;
    uint8_t scratch[5 * 8];
    for (uint32_t s = 0; s < 5; s++) {
        rl_st32(scratch, 8 * s, s);
        rl_st32(scratch, 8 * s + 4, pos[s]);
    }
    uint8_t buf[64];
    uint8_t *dst[4] = { buf, NULL, NULL, NULL };
    uint64_t size[4] = { sizeof buf, 0, 0, 0 };
    uint32_t count[4] = { 0, 0, 0, 0 };
    nvn_xfb_pack(&m, scratch, 5, dst, size, count);
    for (uint32_t i = 0; i < count[0] / 4; i++)
        out[i] = rl_ld32(buf, 4 * i);
    return count[0] / 4;
}

TEST(nvn_xfb_line_strips_capture_a_line_from_each_vertex_past_the_first)
{
    const uint32_t pos[5] = { 1, 2, 3, 1, 2 };
    uint32_t v[16];
    CHECK_EQ(pack_strip(6, pos, v), 6u);
    const uint32_t want[6] = { 0, 1, 1, 2, 3, 4 };
    for (uint32_t i = 0; i < 6; i++)
        CHECK_EQ(v[i], want[i]);
}

TEST(nvn_xfb_triangle_strips_capture_odd_triangles_with_their_last_two_vertices_swapped)
{
    const uint32_t pos[5] = { 1, 2, 3, 4, 5 };
    uint32_t v[16];
    CHECK_EQ(pack_strip(7, pos, v), 9u);
    const uint32_t want[9] = { 0, 1, 2, 1, 3, 2, 2, 3, 4 };
    for (uint32_t i = 0; i < 9; i++)
        CHECK_EQ(v[i], want[i]);
}

/* Check both the allocation-sensitive tracked path and the ordering of strip expansion. */
TEST(nvn_xfb_tracked_strip_count_and_order)
{
    const uint32_t lengths[] = { 0, 1, 2, 3, 4, 1000 };
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    static nvn_module m;
    memset(&m, 0, sizeof m);
    m.xfb_mask = 1;
    m.xfb_stride[0] = 4;
    m.xfb_record = 8;
    uint8_t scratch[1000 * 8] = { 0 }, counters[16] = { 0 };
    st.xfb.scratch.map = scratch;
    st.xfb.scratch.size = sizeof scratch;
    st.xfb.counters.map = counters;
    st.xfb.addr[0] = heap;
    st.xfb.size[0] = 3000 * 4;
    for (uint32_t s = 0; s < 1000; s++) {
        rl_st32(scratch, s * 8, s);
        rl_st32(scratch, s * 8 + 4, s + 1);
    }
    nvn_lock();
    for (uint32_t topology = 6; topology <= 7; topology++) {
        m.xfb_topology = topology;
        uint32_t corners = topology == 6 ? 2 : 3;
        for (unsigned j = 0; j < sizeof lengths / sizeof lengths[0]; j++) {
            uint32_t n = lengths[j], expected = n < corners ? 0 : corners * (n - corners + 1);
            nvn_xfb_draw x = { .mem = &m, .slots = n };
            rl_st32(counters, 0, 0);
            CHECK(nvn_vk_begin(&r));
            CHECK_EQ(nvn_xfb_draw_finish(&r, &x), RL_OK);
            CHECK_EQ(rl_ld32(counters, 0), expected * 4);
            uint32_t out = 0;
            for (uint32_t p = 0; p + corners <= n; p++) {
                uint32_t v[3] = { p, p + 1, p + 2 };
                if (corners == 3 && (p & 1)) {
                    v[1] = p + 2;
                    v[2] = p + 1;
                }
                for (uint32_t k = 0; k < corners; k++)
                    CHECK_EQ(rl_ld32(t_mem(), heap + 4 * out++), v[k]);
            }
        }
    }
    nvn_unlock();
}

/* Draw-mode fan conversion is a separate input topology from geometry-output strips. */
TEST(nvn_gs_input_strip_fan_count_and_order)
{
    const uint32_t modes[] = { 3, 5, 6 }, lengths[] = { 0, 1, 2, 3, 4, 1000 };
    for (unsigned t = 0; t < 3; t++)
        for (unsigned j = 0; j < sizeof lengths / sizeof lengths[0]; j++) {
            uint32_t n = lengths[j], corners = t ? 3 : 2, prims = 0;
            uint32_t expected = n < corners ? 0 : corners * (n - corners + 1);
            CHECK(nvn_xfb_primitives(modes[t], n, &prims));
            CHECK_EQ(prims * corners, expected);
            for (uint32_t p = 0; p < prims; p++) {
                uint32_t v[3] = { p, p + 1, p + 2 };
                if (t == 1 && (p & 1)) { v[1] = p + 2; v[2] = p + 1; }
                if (t == 2) { v[0] = p + 1; v[1] = p + 2; v[2] = 0; }
                for (uint32_t k = 0; k < corners; k++)
                    CHECK_EQ(nvn_gs_vertex_at(modes[t], p, k, n), v[k]);
            }
        }
}

/** Drive the common memory-capture finish with the records a geometry shader would emit. */
static void finish_strips(replay *r, uint64_t heap, uint32_t corners, uint32_t length, uint32_t strips, bool tight)
{
    enum { STRIDE = 12, RECORD = STRIDE + 4, GUARD = 16 };
    nvn_gfx *st = r->st;
    nvn_module m = { .xfb_mask = 1, .xfb_stride = { STRIDE }, .xfb_record = RECORD,
                     .xfb_topology = corners == 2 ? 6 : 7 };
    memset(m.xfb_select, 0xff, sizeof m.xfb_select);
    m.xfb_select[0][0] = 0x20;
    m.xfb_select[0][2] = 0x22;
    const uint32_t slots = length * strips;
    uint8_t *scratch = calloc(slots ? slots : 1, RECORD);
    CHECK(scratch != NULL);
    for (uint32_t i = 0; i < slots; i++) {
        rl_st32(scratch, RECORD * i, 0x10203000u + i);
        rl_st32(scratch, RECORD * i + 8, 0x80706000u + i);
        rl_st32(scratch, RECORD * i + STRIDE, i % length + 1);
    }
    const uint32_t prims = length >= corners ? (length - corners + 1) * strips : 0;
    uint32_t verts = prims * corners;
    uint32_t room = (verts + 3) * STRIDE;
    if (tight) {
        verts /= 2;
        room = verts * STRIDE + 5;
        verts -= verts % corners;
    }
    uint8_t counters[16] = { 0 };
    rl_st32(counters, 0, STRIDE);
    st->xfb.scratch.map = scratch;
    st->xfb.scratch.size = (uint64_t)slots * RECORD;
    st->xfb.counters.map = counters;
    st->xfb.addr[0] = heap + GUARD;
    st->xfb.size[0] = STRIDE + room;
    uint8_t *begin = t_mem() + heap;
    const size_t span = GUARD + STRIDE + room + GUARD;
    uint8_t *want = malloc(span);
    CHECK(want != NULL);
    memset(begin, 0xa5, span);
    memset(want, 0xa5, span);
    for (uint32_t v = 0; v < verts; v++) {
        const uint32_t p = v / corners, c = v % corners;
        const uint32_t per_strip = length - corners + 1;
        const uint32_t local = p % per_strip;
        const uint32_t corner = corners == 3 && (local & 1) && c != 0 ? 3 - c : c;
        const uint32_t i = (p / per_strip) * length + local + corner;
        rl_st32(want, GUARD + STRIDE * (v + 1), 0x10203000u + i);
        rl_st32(want, GUARD + STRIDE * (v + 1) + 8, 0x80706000u + i);
    }
    nvn_xfb_draw draw = { .mem = &m, .slots = slots };
    st->counter_valid |= 1u << 14;
    st->counter_acc[14] = 0;
    nvn_lock();
    bool ok = nvn_vk_begin(r) && nvn_xfb_draw_finish(r, &draw) == RL_OK && nvn_vk_flush(r);
    nvn_unlock();
    const bool bytes_match = !memcmp(begin, want, span);
    free(want);
    free(scratch);
    CHECK(ok);
    CHECK_EQ(rl_ld32(counters, 0), (verts + 1) * STRIDE);
    CHECK_EQ(st->counter_acc[14], verts / corners);
    CHECK(bytes_match);
}

TEST(nvn_xfb_capture_expands_line_and_triangle_strip_records)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    rl_ctx *c = t_boot(NULL);
    const uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    const uint32_t lengths[] = { 0, 1, 2, 3, 4, 4097 };
    nvn_capture_force(1);
    for (uint32_t tracked = 0; tracked <= 1; tracked++) {
        nvn_replay_writes_force(tracked);
        CHECK_EQ(nvn_replay_writes_on(), tracked);
        for (uint32_t corners = 2; corners <= 3; corners++)
            for (uint32_t k = 0; k < sizeof lengths / sizeof lengths[0]; k++) {
                finish_strips(&r, heap, corners, lengths[k], 1, false);
                finish_strips(&r, heap, corners, lengths[k], 1, true);
            }
    }
    nvn_replay_writes_force(-1);
    nvn_capture_force(-1);
}

TEST(nvn_xfb_capture_expands_gs_strips_from_fans_and_adjacency)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p))
        return;
    rl_ctx *c = t_boot(NULL);
    const uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    const uint32_t lengths[] = { 0, 1, 2, 3, 4, 5, 6, 7, 4097 };
    const struct {
        uint32_t mode, corners, prims[9];
    } cases[] = {
        { 3, 2, { 0, 0, 1, 2, 3, 4, 5, 6, 4096 } },
        { 5, 3, { 0, 0, 0, 1, 2, 3, 4, 5, 4095 } },
        { 6, 3, { 0, 0, 0, 1, 2, 3, 4, 5, 4095 } },
        { 11, 2, { 0, 0, 0, 0, 1, 2, 3, 4, 4094 } },
        { 13, 3, { 0, 0, 0, 0, 0, 0, 1, 1, 2046 } },
    };
    nvn_capture_force(1);
    nvn_replay_writes_force(1);
    CHECK(nvn_replay_writes_on());
    for (uint32_t t = 0; t < sizeof cases / sizeof cases[0]; t++)
        for (uint32_t k = 0; k < sizeof lengths / sizeof lengths[0]; k++) {
            uint32_t prims = 0;
            CHECK(nvn_xfb_primitives(cases[t].mode, lengths[k], &prims));
            CHECK_EQ(prims, cases[t].prims[k]);
            finish_strips(&r, heap, cases[t].corners, 4, prims, false);
        }
    nvn_replay_writes_force(-1);
    nvn_capture_force(-1);
}

TEST(nvn_gs_table_orders_the_vertices_of_each_input_primitive)
{
    CHECK_EQ(nvn_gs_vertex_at(5, 1, 1, 8), 3u);
    CHECK_EQ(nvn_gs_vertex_at(5, 1, 2, 8), 2u);
    CHECK_EQ(nvn_gs_vertex_at(6, 2, 2, 8), 0u);
    /* measured on the RTX 3090 for a strip of 12 vertices: primitive 0 (0,1,2,6,4,3), 1 (2,5,6,8,4,0), 3 (6,9,10,11,8,4) */
    const uint32_t p0[6] = { 0, 1, 2, 6, 4, 3 }, p1[6] = { 2, 5, 6, 8, 4, 0 }, p3[6] = { 6, 9, 10, 11, 8, 4 };
    for (uint32_t k = 0; k < 6; k++) {
        CHECK_EQ(nvn_gs_vertex_at(13, 0, k, 12), p0[k]);
        CHECK_EQ(nvn_gs_vertex_at(13, 1, k, 12), p1[k]);
        CHECK_EQ(nvn_gs_vertex_at(13, 3, k, 12), p3[k]);
    }
}

/** The expanded lists are the stream-out indices measured by runtime/tools/prim_gl, not flat-shading rotations. */
TEST(nvn_xfb_uses_the_streamed_primitives_for_each_input_mode)
{
    const uint32_t eight[] = { 8, 4, 8, 7, 2, 6, 6, 4, 6, 6, 2, 5, 1, 2 };
    for (uint32_t mode = 0; mode < 14; mode++) {
        uint32_t n = 0;
        CHECK(nvn_xfb_primitives(mode, 8, &n));
        CHECK_EQ(n, eight[mode]);
        CHECK(nvn_xfb_primitives(mode, 0, &n));
        CHECK_EQ(n, 0u);
    }
    uint32_t n;
    CHECK(!nvn_xfb_primitives(NVN_DRAW_PATCHES, 8, &n)); /* depends on tessellation, not the input count */
    CHECK(!nvn_xfb_primitives(15, 8, &n));
    static const uint32_t modes[] = { 2, 7, 8, 9 };
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t mode = modes[i], corners = mode == 2 ? 2 : 3;
        CHECK_EQ(nvn_gs_corners(mode), corners);
        for (uint32_t count = 0; count <= 11; count++) {
            uint32_t list[33];
            CHECK(nvn_xfb_primitives(mode, count, &n));
            CHECK_EQ(nvn_prim_expand(mode, NULL, 0, count, false, false, false, list), n * corners);
            for (uint32_t p = 0; p < n; p++)
                for (uint32_t k = 0; k < corners; k++)
                    CHECK_EQ(nvn_gs_vertex_at(mode, p, k, count), list[p * corners + k]);
        }
    }
}

TEST(nvn_xfb_counter_reports_only_complete_primitives_across_submits)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p) || !T_NEED_FEATURE("counter queries", p.counter_queries))
        return;
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK(heap != 0);
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    static const nvn_module m = { .xfb_mask = 1, .xfb_stride = { 4 }, .xfb_record = 8, .xfb_topology = 7 };
    nvn_xfb_draw draw = { .mem = &m, .slots = 5 };
    uint8_t counters[16] = { 0 }, scratch[40] = { 0 };
    for (uint32_t i = 0; i < draw.slots; i++) {
        rl_st32(scratch, i * 8, 100 + i);
        rl_st32(scratch, i * 8 + 4, i + 1);
    }
    st.xfb.counters.map = counters;
    st.xfb.scratch.map = scratch;
    st.xfb.addr[0] = heap;
    /* Three triangles emitted; room for one and a fraction, then two on a fresh capture. */
    nvn_lock();
    bool ok = nvn_vk_begin(&r) && nvn_counters_reset(&r, 14) == RL_OK && nvn_vk_submit(&r);
    for (uint32_t i = 0; ok && i < 2; i++) {
        rl_st32(counters, 0, 0);
        st.xfb.size[0] = i ? 24 : 16;
        ok = nvn_vk_begin(&r) && nvn_xfb_draw_finish(&r, &draw) == RL_OK && nvn_vk_begin(&r) &&
             nvn_counters_report(&r, 14, heap + 64 + 16 * i) == RL_OK && nvn_vk_submit(&r);
    }
    ok = ok && nvn_vk_begin(&r) && nvn_counters_reset(&r, 14) == RL_OK &&
         nvn_counters_report(&r, 14, heap + 96) == RL_OK;
    ok = nvn_vk_flush(&r) && ok;
    nvn_unlock();
    CHECK(ok);
    CHECK_EQ(rl_ld32(t_mem(), heap), 100u);
    CHECK_EQ(rl_ld64(t_mem(), heap + 64), 1u);
    CHECK_EQ(rl_ld64(t_mem(), heap + 80), 3u);
    CHECK_EQ(rl_ld64(t_mem(), heap + 96), 0u);
}

TEST(nvn_zcull_counter_orders_earlier_receipts_and_writes_only_four_zero_words)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), dst = heap + 16;
    nvn_gfx st = { .drew_uncounted = true };
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    memset(t_mem() + heap, 0xcb, 64);
    nvn_lock();
    bool recorded = nvn_counters_report_value(&r, 0x9876, dst) == RL_OK;
    bool reset = recorded && nvn_counters_reset(&r, 15) == RL_OK;
    int report = recorded ? nvn_counters_report(&r, 15, dst) : -1;
    bool flushed = nvn_vk_flush(&r);
    nvn_unlock();
    CHECK(recorded && flushed);
    CHECK_EQ(report, RL_OK);
    CHECK(reset && !st.counting);
    for (unsigned i = 0; i < 64; i++)
        CHECK_EQ(t_mem()[heap + i], i >= 16 && i < 32 ? 0 : 0xcb);
}

static void record_queue_zcull(rl_ctx *c, uint64_t cb, const char *name, uint64_t addr, uint64_t size,
                               const nvn_cmdset **out)
{
    uint64_t handle = 0;
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferBeginRecording", &cb, 1, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(c, t_mem(), name, (uint64_t[]){ cb, addr, size }, 3, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferEndRecording", &cb, 1, &handle), RL_OK);
    *out = nvn_cmdset_of(handle);
}

TEST(nvn_zcull_queue_snapshot_is_opaque_isolated_and_cleared_on_finalize)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), src = heap + 0x1800, dst = heap + 0x1a00, cb = heap + 0x400;
    uint64_t queue = heap + 0x800, other = heap + 0x1000, code = 0x9000000ull;
    const rl_switch_hook *h = rl_nvn_switch_hook();
    CHECK_EQ(h->start(h->user, &code), 0);
    rl_dispatch_view(c);
    CHECK(nvn_obj_publish(nvn_obj_new(queue, NVN_QUEUE, sizeof(nvn_obj))));
    CHECK(nvn_obj_publish(nvn_obj_new(other, NVN_QUEUE, sizeof(nvn_obj))));
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnCommandBufferInitialize", (uint64_t[]){cb, heap}, 2, NULL), RL_OK);
    const nvn_cmdset *restore = NULL, *save = NULL;
    enum { RESTORED = 113, SAVED = 257 };
    record_queue_zcull(c, cb, "nvnCommandBufferRestoreZCullData", src, RESTORED, &restore);
    record_queue_zcull(c, cb, "nvnCommandBufferSaveZCullData", dst, SAVED, &save);
    CHECK(restore && save);
    uint8_t *mem = t_mem();
    for (unsigned i = 0; i < RESTORED; i++)
        mem[src + i] = (uint8_t)(i * 11 + 37);
    memset(mem + dst - 1, 0xcb, SAVED + 2);
    CHECK_EQ(nvn_vk_run(c, mem, queue, restore), RL_OK);
    memset(mem + src, 0xee, RESTORED);
    CHECK_EQ(nvn_vk_run(c, mem, queue, save), RL_OK);
    for (unsigned i = 0; i < SAVED; i++)
        CHECK_EQ(mem[dst + i], i < RESTORED ? (uint8_t)(i * 11 + 37) : 0);
    CHECK_EQ(mem[dst - 1], 0xcb);
    CHECK_EQ(mem[dst + SAVED], 0xcb);
    CHECK_EQ(nvn_vk_run(c, mem, other, save), RL_OK);
    for (unsigned i = 0; i < SAVED; i++)
        CHECK_EQ(mem[dst + i], 0);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnQueueFinalize", &queue, 1, NULL), RL_OK);
    CHECK(nvn_obj_publish(nvn_obj_new(queue, NVN_QUEUE, sizeof(nvn_obj))));
    memset(mem + dst, 0xcb, SAVED);
    CHECK_EQ(nvn_vk_run(c, mem, queue, save), RL_OK);
    for (unsigned i = 0; i < SAVED; i++)
        CHECK_EQ(mem[dst + i], 0);
}

TEST(nvn_xfb_stream_queries_split_at_capture_boundaries)
{
    nvn_probes p;
    if (!T_NEED_NVN(&p) || !T_NEED_FEATURE("counter queries", p.counter_queries) || !T_NEED_FEATURE("transform feedback", p.transform_feedback))
        return;
    rl_ctx *c = t_boot(NULL);
    nvn_gfx st = { 0 };
    replay r = { .c = c, .mem = t_mem(), .st = &st };
    CHECK(nvn_vk_begin(&r));
    CHECK_EQ(nvn_counters_reset(&r, 14), RL_OK);
    uint32_t plain = nvn_counters_begin(&st, false, false);
    uint32_t first = nvn_counters_begin_draw(&st, 0, false, true);
    uint32_t next = nvn_counters_begin_draw(&st, 0, false, true);
    uint32_t paused = nvn_counters_begin(&st, false, false);
    nvn_counters_close_query();
    CHECK(nvn_vk_flush(&r));
    CHECK_EQ(first, next);
    if (!(st.counter_inexact & (1u << 14))) {
        CHECK(first != plain);
        CHECK(next != paused);
        CHECK_EQ(st.counter_acc[14], 0u);
    }
}

TEST(nvn_xfb_binds_are_kept_until_a_draw_reads_them)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r = { .st = &st };
    nvn_cmd e = { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 2, 0x10000, 0x400 } };
    CHECK_EQ(nvn_draw_cmd(&r, &e), RL_OK);
    CHECK_EQ(st.xfb.addr[2], 0x10000u);
    CHECK_EQ(st.xfb.size[2], 0x400u);
    nvn_cmd z = { .op = NVN_CMD_BIND_TRANSFORM_FEEDBACK_BUFFER, .x = { 0, 2, 0, 0x400 } };
    CHECK_EQ(nvn_draw_cmd(&r, &z), RL_OK);
    CHECK_EQ(st.xfb.size[2], 0u);
}

/**
 * DrawTransformFeedback's vertex count is the byte count of control word 1 over the stride in word 0. A Begin that
 * wrote word 0 on the device (the shadow stride, in stream order) leaves the CPU's copy stale, so the replay keeps the
 * value it sent per control buffer: a draw whose control buffer has one needs no wait to learn the stride.
 */
TEST(nvn_xfb_remembers_the_stride_each_begin_wrote_to_its_control_buffer)
{
    uint32_t s = 7;
    CHECK(!nvn_xfb_stride_known(0x40000, &s));
    CHECK_EQ(s, 7u);
    nvn_xfb_stride_note(0x40000, 32);
    nvn_xfb_stride_note(0x50000, 48);
    CHECK(nvn_xfb_stride_known(0x40000, &s));
    CHECK_EQ(s, 32u);
    CHECK(nvn_xfb_stride_known(0x50000, &s));
    CHECK_EQ(s, 48u);
    CHECK(!nvn_xfb_stride_known(0x60000, &s));
    nvn_xfb_stride_note(0x40000, 16);
    CHECK(nvn_xfb_stride_known(0x40000, &s));
    CHECK_EQ(s, 16u);
    /* a stride of 0 is no stride: the draw stops on it, so it is left to the CPU path */
    nvn_xfb_stride_note(0x40000, 0);
    CHECK(!nvn_xfb_stride_known(0x40000, &s));
    nvn_xfb_stride_forget_all();
    CHECK(!nvn_xfb_stride_known(0x50000, &s));
}

/**
 * A DrawTransformFeedback the device does not count waits for the control words; the first gate that refuses it names
 * the reason, in the order the draw checks them (extension, stride, replay writes, buffer), so a log can say which.
 */
TEST(nvn_xfb_auto_names_the_first_gate_that_sends_a_draw_to_the_cpu)
{
    /* A device without transformFeedbackDraw has a usable stride limit of zero. */
    uint32_t limit = 32;
    CHECK_EQ(nvn_xfb_auto_why(0, limit, false, true), NVN_XFB_AUTO_NO_EXT);
    CHECK_EQ(nvn_xfb_auto_why(0, 0, true, false), NVN_XFB_AUTO_NO_EXT);
    CHECK_EQ(nvn_xfb_auto_why(limit, 0, true, false), NVN_XFB_AUTO_NO_STRIDE);
    CHECK_EQ(nvn_xfb_auto_why(limit, limit + 4, false, true), NVN_XFB_AUTO_NO_STRIDE);
    CHECK_EQ(nvn_xfb_auto_why(limit, limit - 1, false, true), NVN_XFB_AUTO_NO_STRIDE);
    CHECK_EQ(nvn_xfb_auto_why(limit, limit, false, true), NVN_XFB_AUTO_DEVICE);
    CHECK_EQ(nvn_xfb_auto_why(limit, limit, true, false), NVN_XFB_AUTO_REPLAY_WRITES);
    CHECK_EQ(nvn_xfb_auto_why(limit, limit, false, false), NVN_XFB_AUTO_NO_BUFFER);
}

TEST(nvn_xfb_demote_names_the_path_that_needs_the_count_on_the_cpu)
{
    CHECK_EQ(nvn_xfb_demote_why(false, false, false, false, false), NVN_XFB_AUTO_DEVICE);
    CHECK_EQ(nvn_xfb_demote_why(true, true, true, true, true), NVN_XFB_AUTO_DEMOTE_INDEXED);
    CHECK_EQ(nvn_xfb_demote_why(false, true, true, true, true), NVN_XFB_AUTO_DEMOTE_GS);
    CHECK_EQ(nvn_xfb_demote_why(false, false, true, true, true), NVN_XFB_AUTO_DEMOTE_TRACE);
    CHECK_EQ(nvn_xfb_demote_why(false, false, false, true, true), NVN_XFB_AUTO_DEMOTE_RECORD);
    CHECK_EQ(nvn_xfb_demote_why(false, false, false, false, true), NVN_XFB_AUTO_DEMOTE_OBJMOTION);
}

TEST(nvn_xfb_expanded_primitives_need_the_vertex_count_before_staging_indices)
{
    nvn_pipe_key key = { 0 };
    CHECK_EQ(nvn_xfb_input_why(NVN_DRAW_LINE_LOOP, &key), NVN_XFB_AUTO_DEMOTE_INDEXED);
    CHECK_EQ(nvn_xfb_input_why(NVN_DRAW_QUADS, &key), NVN_XFB_AUTO_DEMOTE_INDEXED);
    CHECK_EQ(nvn_xfb_input_why(NVN_DRAW_QUAD_STRIP, &key), NVN_XFB_AUTO_DEMOTE_INDEXED);
    CHECK_EQ(nvn_xfb_input_why(NVN_DRAW_POLYGON, &key), NVN_XFB_AUTO_DEMOTE_INDEXED);
}

TEST(nvn_xfb_per_vertex_integer_conversion_needs_the_count_but_per_instance_does_not)
{
    nvn_pipe_key key = { .nint = 1, .ints = { { .per_instance = true } } };
    CHECK_EQ(nvn_xfb_input_why(0, &key), NVN_XFB_AUTO_DEVICE);
    key.nint = 2;
    CHECK_EQ(nvn_xfb_input_why(0, &key), NVN_XFB_AUTO_DEMOTE_INDEXED);
}

TEST(nvn_xfb_counts_every_auto_draw_under_one_reason)
{
    uint64_t was[NVN_XFB_AUTO_KINDS], now[NVN_XFB_AUTO_KINDS];
    nvn_xfb_autos(was);
    nvn_xfb_auto_count(NVN_XFB_AUTO_DEVICE);
    nvn_xfb_auto_count(NVN_XFB_AUTO_DEVICE);
    nvn_xfb_auto_count(NVN_XFB_AUTO_NO_STRIDE);
    nvn_xfb_auto_demoted(NVN_XFB_AUTO_DEMOTE_GS); /* one of the device's two moves to the CPU, for its reason */
    nvn_xfb_autos(now);
    CHECK_EQ(now[NVN_XFB_AUTO_DEVICE] - was[NVN_XFB_AUTO_DEVICE], 1u);
    CHECK_EQ(now[NVN_XFB_AUTO_NO_STRIDE] - was[NVN_XFB_AUTO_NO_STRIDE], 1u);
    CHECK_EQ(now[NVN_XFB_AUTO_DEMOTE_GS] - was[NVN_XFB_AUTO_DEMOTE_GS], 1u);
    CHECK_EQ(now[NVN_XFB_AUTO_NO_EXT] - was[NVN_XFB_AUTO_NO_EXT], 0u);
}
static int ui_decide(replay *r, bool same_resolve, bool *bytecount, uint32_t *count, bool *boundary)
{
    return nvn_motion_ui_decide(r, same_resolve, false, true, false, bytecount, count, boundary);
}

TEST(nvn_xfb_first_blended_ui_boundary_uses_the_control_words)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x200;
    CHECK(nvn_pool_make(pool, at, hp, 0));
    nvn_gfx st = { .ncolor = 1 };
    st.xfb.bc.control = nvn_pool_gpu(pool) + 4;
    uint8_t *mem = t_mem();
    replay r = { .c = c, .mem = mem, .st = &st };
    rl_st32(mem, at + 4, 16);
    const uint32_t sizes[] = { 6, 30, 5 };
    for (uint32_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        rl_st32(mem, at + 8, 16 * sizes[i]);
        bool bytecount = true, boundary = false;
        uint32_t count = 0;
        CHECK_EQ(ui_decide(&r, false, &bytecount, &count, &boundary), RL_OK);
        CHECK(!boundary && bytecount);
        nvn_xfb_auto_count(NVN_XFB_AUTO_DEVICE);
        CHECK_EQ(ui_decide(&r, true, &bytecount, &count, &boundary), RL_OK);
        CHECK_EQ(boundary, i < 2);
        CHECK_EQ(count, sizes[i]);
        CHECK(!bytecount);
    }
    rl_st32(mem, at + 4, 0);
    bool bytecount = true, boundary = false;
    uint32_t count = 0;
    CHECK(ui_decide(&r, true, &bytecount, &count, &boundary) != RL_OK);
    CHECK(!boundary && bytecount);
    CHECK_EQ(count, 0u);
}

TEST(nvn_xfb_memory_path_packs_each_instance_after_the_one_before)
{
    rl_ctx *c = t_boot(NULL);
    if (!T_NEED_NVN_READY())
        return;
    uint64_t heap = t_heap(c, 0x200000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x20000 + hp - 1) / hp * hp, pool = heap + 0x200;
    CHECK(nvn_pool_make(pool, at, 4 * hp, 0));
    uint8_t *mem = t_mem();
    memset(mem + at, 0x5a, 64);
    nvn_gfx st = { 0 };
    nvn_gfx_init(&st);
    st.inst_count = 2;
    st.inst_base = 5;
    st.xfb.on = true;
    st.xfb.addr[0] = nvn_pool_gpu(pool) + 8;
    st.xfb.size[0] = 32;
    replay r = { .c = c, .mem = mem, .st = &st };
    static const nvn_module m = { .key = "ordered-xfb", .xfb_mask = 1, .xfb_stride = { 4 },
                                  .xfb_record = 8, .xfb_slots = 1, .xfb_topology = 1 };
    nvn_xfb_draw draw;
    uint8_t counters[16] = { 0 };
    st.xfb.counters.map = counters;
    nvn_lock();
    CHECK(nvn_vk_begin(&r));
    CHECK_EQ(nvn_xfb_draw_prepare(&r, &m, 0 /* points */, 2, &draw), RL_OK);
    CHECK_EQ(draw.slots, 2u);
    CHECK(st.xfb.scratch.size >= 32);
    static const uint32_t records[] = { 501, 502, 601, 602 };
    for (uint32_t i = 0; i < 4; i++) {
        rl_st32(st.xfb.scratch.map, i * 8, records[i]);
        rl_st32(st.xfb.scratch.map, i * 8 + 4, 1);
    }
    CHECK_EQ(nvn_xfb_draw_finish(&r, &draw), RL_OK);
    CHECK(nvn_vk_flush(&r));
    nvn_unlock();
    CHECK(!memcmp(mem + at + 8, records, sizeof records));
    CHECK_EQ(rl_ld32(counters, 0), sizeof records);
    for (uint32_t i = 0; i < 64; i++)
        if (i < 8 || i >= 8 + sizeof records)
            CHECK_EQ(mem[at + i], 0x5au);
    nvn_vk_staging_free(&st.xfb.scratch);
}
