/** @file test.h
 * @brief Compare one ordinary indexed draw to the authored FAST snapshot. */
#include "draw.h"
#include "draw_input.h"
#include "fast_reader.h"

enum { READER_W = 16, READER_H = 4, READER_N = READER_W * READER_H };

static bool reader_render(rl_fast_words vs, rl_fast_words ps, const rl_fast_reader *src, rl_ps_inputs *inputs,
                          uint32_t user, uint32_t *pixels)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!p)
        return false;
    rl_draw_capture capture = { .inputs = inputs, .replay = true, .color = pixels, .bytes = READER_N * 4 };
    p->isolated_draw = &capture;
    p->ordered_memory = true;
    unsigned offset = 0xA1C5 - p->profile->ranges[RL_PM4_CONTEXT].first;
    p->regs[RL_PM4_CONTEXT][offset] = 9;
    p->written[RL_PM4_CONTEXT][offset] = 1;
    const uint32_t abi[2][36] = { [1] = { user } };
    rl_orbis_draw_programs programs = { .vertex = vs.data, .vertex_bytes = vs.count * 4,
        .pixel = ps.data, .pixel_bytes = ps.count * 4, .device = rl_vkdev(), .abi = abi,
        .raw_bytes = src->raw_bytes, .index_snapshot = src->indices };
    rl_orbis_pm4_packet k = { 0 };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_2, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .count = src->count, .index_max = src->count, .instances = 1, .index_stride = 2,
        .raster = { .viewport_enabled = true, .w0_format = true, .dx_clip = true, .width = READER_W,
                    .height = READER_H, .max_depth = 1, .right = READER_W, .bottom = READER_H },
        .color[0] = { .image = { 0, READER_W, READER_H, READER_W * 4, 4, 0, 0, READER_H },
                      .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    bool ok = rl_orbis_draw_execute(&programs, p, &k, &d) && !capture.stop;
    if (!ok)
        fprintf(stderr, "reader draw: %s (%s)\n", p->error, capture.stop ? capture.stop : "no capture error");
    p->isolated_draw = NULL;
    rl_orbis_pm4_free(p);
    return ok;
}

TEST(orbis_fast_reader_ordinary)
{
    const char *fixtures = getenv("READER_FIXTURES");
    CHECK(fixtures && !setenv("RELIFT_BODY_FIXTURES", fixtures, 1));
    CHECK(rl_orbis_draw_require() && fast_init());
    fast_fixture f = { 0 };
    CHECK(fast_load(&f, 1));
    rl_fast_words direct, linked, ps;
    direct.data = fast_file("direct.vert", &direct.count);
    linked.data = fast_file("linked.vert", &linked.count);
    ps.data = fast_file("user.frag", &ps.count);
    CHECK(direct.data && linked.data && ps.data);
    rl_fast_token token = { 0 };
    rl_fast_geometry geometry = { 0 };
    const char *stop = rl_fast_compute(&f.match, &f.in, &token, &geometry);
    if (stop)
        fprintf(stderr, "reader compute: %s\n", stop);
    CHECK(!stop && token.data && geometry.vertices == 4 && geometry.triangles == 2);
    CHECK(fast_vk.calls == 1 && fast_vk.waits == 1);
    rl_ps_inputs *inputs = rl_ps_inputs_new();
    CHECK(inputs);
    const uint32_t key[] = { 2, 0, 1, 1, 0, 1, 1, 1, 0 };
    rl_fast_reader src;
    rl_fast_geometry empty = geometry;
    empty.triangles = 0;
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &empty, key, inputs, &src), "reader source"));
    uint32_t clip[9];
    memcpy(clip, key, sizeof clip);
    clip[1] = 1;
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &geometry, clip, inputs, &src), "reader profile"));
    --token.words;
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &geometry, key, inputs, &src), "reader extent"));
    ++token.words;
    token.data[907] ^= 1;
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &geometry, key, inputs, &src), "reader link"));
    token.data[907] ^= 1;
    f.c.link_key[7] ^= 2;
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &geometry, key, inputs, &src), "reader link"));
    f.c.link_key[7] ^= 2;
    token.data[896]++;
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &geometry, key, inputs, &src), "FAST indirect record"));
    token.data[896]--;
    token.data[517] = 65539;
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &geometry, key, inputs, &src), "FAST index"));
    token.data[517] = 3;
    CHECK(!src.count && !src.raw_bytes);
    CHECK(!rl_fast_reader_stage(&f.match, &token, &geometry, key, inputs, &src));
    CHECK(src.count == 6 && src.raw_bytes == token.words * 4);
    uint32_t seed[READER_N], reference[READER_N], output[READER_N];
    for (unsigned i = 0; i < READER_N; ++i)
        seed[i] = 0x76540000u + i;
    for (unsigned y = 0; y < READER_H; ++y) {
        rl_ps_input row = { RL_PS_COLOR, y * READER_W * 4, READER_W * 4 };
        CHECK(!rl_ps_inputs_add(inputs, row, seed + y * READER_W));
    }
    CHECK(!rl_ps_inputs_seal(inputs));
    const rl_fast_reader ordinary = { .count = 6, .indices = { 0, 1, 2, 2, 1, 3 } };
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint32_t user = pass ? 0x3f800000 : 0;
        CHECK(reader_render(direct, ps, &ordinary, inputs, user, reference));
        for (unsigned i = 0; i < READER_N; ++i) {
            unsigned x = i % READER_W, y = i / READER_W;
            uint32_t red = x + 2 * y >= 7 ? 255 : 0;
            uint32_t expected = x < 8 ? (0xffff0000u | (pass * 255 << 8) | red) : seed[i];
            CHECK_EQ(reference[i], expected);
        }
        CHECK(reader_render(linked, ps, &src, inputs, user, output));
        bool exact_linked_pixels = !memcmp(reference, output, sizeof output);
        CHECK(exact_linked_pixels);
        CHECK(!rl_fast_recheck(&f.in, &token));
    }
    CHECK(fast_vk.waits == 5 && fast_vk.calls == 1);
    CHECK(same_reason(rl_fast_reader_stage(&f.match, &token, &geometry, key, inputs, &src), "PS inputs sealed"));
    CHECK(!src.count && !src.raw_bytes);
    rl_ps_inputs_free(inputs);
    rl_vkdev_buf_free(geometry.device, &geometry.buffer);
    free(token.data);
    free((void *)direct.data);
    free((void *)linked.data);
    free((void *)ps.data);
    free(f.program);
    fast_finish();
}
