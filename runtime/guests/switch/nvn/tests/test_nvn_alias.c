#include "nvn_priv.h"
#include "hos.h"
#include "nvn_test_draw.h"
#include "nvn_test_vm.h"
#include "nvn_vk.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BASE = 0x8000, GOB = 512, WHOLE = 0, A, B, C, D, SHORT, FLOAT_VIEW, BYTE_VIEW, HALF_VIEW, SHIFT, END };

typedef struct {
    unsigned w, h, fmt, bytes, off;
} shape;

static const shape shapes[] = {
    {16, 8, 37, 4, 0}, {4, 2, 37, 4, 0}, {4, 3, 37, 4, 0}, {4, 4, 37, 4, 0}, {4, 5, 37, 4, 0},
    {4, 1, 37, 4, 0}, {4, 6, 10, 4, 0}, {8, 3, 1, 1, 32}, {6, 4, 6, 2, 16}, {4, 2, 37, 4, 64}
};

static unsigned address(shape d, unsigned x, unsigned y)
{
    unsigned b = x * d.bytes;
    return d.off + (b / 32) * 256 + (y / 4) * 128 + (b / 16 % 2) * 64 + (y % 4) * 16 + b % 16;
}

typedef struct {
    replay r;
    rl_ctx c;
    nvn_gfx st;
    uint8_t mem[0x10000], shadow[0x10000 - BASE];
    vimg *image[END];
    staging read;
    unsigned seed, step;
    nvn_cmdset set;
} trial;

static uint64_t handle(unsigned i) { return 0x200 + i * 0x100; }

static bool bind_view(trial *m, unsigned i)
{
    shape d = shapes[i];
    uint64_t tex = handle(i);
    if (!m->image[i]) {
        nvn_tex_desc desc = { .target = 1, .format = d.fmt, .width = d.w, .height = d.h, .depth = 1,
                              .levels = 1, .swizzle = { 2, 3, 4, 5 }, .pool = 0x100, .offset = BASE + d.off };
        if (!nvn_tex_layout(&desc) || !nvn_texture_record(tex, &desc, NULL))
            return false;
    }
    m->set = (nvn_cmdset){ .bytes = (uint8_t *)&tex, .nbytes = sizeof tex };
    nvn_cmd bind = { .op = NVN_CMD_SET_RENDER_TARGETS, .x = { 0, 1, NVN_SNAP } };
    if (nvn_vk_cmd(&m->r, &bind) != RL_OK || !m->st.color[0].v)
        return false;
    m->image[i] = m->st.color[0].v;
    return true;
}

static bool paint(trial *m, unsigned i, unsigned bits, unsigned x, unsigned y, unsigned w, unsigned h, unsigned mask)
{
    shape d = shapes[i];
    if (!bind_view(m, i))
        return false;
    float color[4];
    uint8_t pixel[4];
    for (unsigned k = 0; k < 4; k++) {
        color[k] = (bits >> k) & 1;
        pixel[k] = color[k] ? 255 : 0;
    }
    if (d.fmt == 10) {
        color[0] = (bits & 7) * 0.125f;
        memcpy(pixel, color, 4);
    } else if (d.fmt == 6) {
        pixel[1] = pixel[0];
    }
    m->st.scissor_set = w != d.w || h != d.h;
    unsigned sy = nvn_device_origin_mode() == NVN_ORIGIN_UPPER_LEFT ? y : d.h - y - h;
    m->st.scissor = (VkRect2D){ { x, sy }, { w, h } };
    m->set = (nvn_cmdset){ .bytes = (uint8_t *)color, .nbytes = sizeof color };
    nvn_cmd clear = { .op = NVN_CMD_CLEAR_COLOR, .x = { 0, 0, NVN_SNAP, mask ? mask : 15 } };
    if (nvn_vk_cmd(&m->r, &clear) != RL_OK)
        return false;
    nvn_vk_end_rendering();
    for (unsigned row = y; row < y + h; row++)
        for (unsigned col = x; col < x + w; col++)
            for (unsigned k = 0; k < d.bytes; k++)
                if (!mask || d.fmt != 37 || (mask & (1u << k)))
                    m->shadow[address(d, col, row) + k] = pixel[k];
    return true;
}

static bool transfer(trial *m, unsigned i, unsigned bits, bool upload)
{
    nvn_region box[2] = { {0, 0, 0, 1, 1, 1}, {bits % 4, 0, 0, 1, 1, 1} };
    m->set = (nvn_cmdset){ .bytes = (uint8_t *)box, .nbytes = sizeof box };
    memcpy(m->mem + 0x4000, &bits, 4);
    nvn_cmd copy = { .op = NVN_CMD_COPY_TEXTURE_TO_TEXTURE,
                     .x = { 0, handle(WHOLE), 0, NVN_SNAP, handle(i), 0, NVN_SNAP | sizeof box[0] } };
    if (upload)
        copy = (nvn_cmd){ .op = NVN_CMD_COPY_BUFFER_TO_TEXTURE,
                          .x = { 0, 0x4000, handle(i), 0, NVN_SNAP | sizeof box[0] } };
    if (nvn_vk_cmd(&m->r, &copy) != RL_OK)
        return false;
    memmove(m->shadow + address(shapes[i], bits % 4, 0), upload ? (uint8_t *)&bits : m->shadow, 4);
    return true;
}

static bool compare(trial *m, unsigned i, bool refresh, bool buffer)
{
    shape d = shapes[i];
    vimg *v = m->image[i];
    if (buffer) {
        if (nvn_vk_reading_buffer(&m->r, BASE, GOB) != RL_OK)
            return false;
    } else {
        if (!(refresh ? nvn_vk_refresh(&m->r, v) : nvn_vk_image_sync(&m->r, v) == v) || !nvn_vk_begin(&m->r))
            return false;
        VkBufferImageCopy cp = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { d.w, d.h, 1 } };
        nvn_vk_barrier(g.cb);
        VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, m->read.buf, 1, &cp);
        nvn_vk_barrier(g.cb);
    }
    if (!nvn_vk_flush(&m->r) || VK(vkQueueWaitIdle)(g.queue) != VK_SUCCESS)
        return false;
    for (unsigned y = 0; y < d.h; y++)
        for (unsigned x = 0; x < d.w; x++)
            for (unsigned k = 0; k < d.bytes; k++) {
                unsigned a = address(d, x, y) + k;
                uint8_t got = buffer ? m->mem[BASE + a] : ((uint8_t *)m->read.map)[(y * d.w + x) * d.bytes + k];
                if (got != m->shadow[a]) {
                    t_note("seed=%u step=%u view=%u %s byte=%u got=%02x expected=%02x\n", m->seed,
                            m->step, i, buffer ? "buffer" : refresh ? "refresh" : "sample", a, got, m->shadow[a]);
                    return false;
                }
            }
    return true;
}

static unsigned roll(unsigned *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

typedef struct {
    unsigned width, height, levels, layer, level, pitch, offset;
} layout;

static unsigned subresource(layout d)
{
    unsigned bytes = 0, at = 0;
    for (unsigned l = 0; l < d.levels; l++) {
        if (l == d.level)
            at = bytes;
        bytes += ((d.width >> l) + 15) / 16 * GOB;
    }
    return d.offset + bytes * d.layer + at;
}

static unsigned location(layout d, unsigned x, unsigned y)
{
    if (d.pitch)
        return d.offset + y * d.pitch + x * 4;
    shape tile = { .bytes = 4, .off = subresource(d) + x / 16 * GOB };
    return address(tile, x % 16, y);
}

static vimg *make_layout(trial *m, layout d, unsigned layers, unsigned slot)
{
    nvn_tex_desc desc = { .target = layers > 1 ? 4 : 1, .format = 37, .width = d.width, .height = d.height,
                          .depth = layers, .levels = d.levels, .pool = 0x100, .offset = BASE + d.offset,
                          .flags = d.pitch ? 1u << 4 : 0, .stride = d.pitch };
    if (!nvn_tex_layout(&desc) || !nvn_texture_record(handle(slot), &desc, NULL))
        return NULL;
    return nvn_vk_image(&m->r, handle(slot));
}

static bool random_clear(trial *m, vimg *v, layout d, unsigned *rng)
{
    unsigned width = d.width >> d.level, height = d.height >> d.level;
    unsigned x = roll(rng) % width, y = roll(rng) % height;
    unsigned w = 1 + roll(rng) % (width - x), h = 1 + roll(rng) % (height - y);
    float color[4];
    for (unsigned k = 0; k < 4; k++)
        color[k] = roll(rng) & 1;
    if (nvn_vk_clear_image(&m->r, v, d.level, d.layer, 1, (VkRect2D){ { x, y }, { w, h } },
                           (const uint8_t *)color, "oracle") != RL_OK)
        return false;
    for (unsigned j = y; j < y + h; j++)
        for (unsigned i = x; i < x + w; i++)
            for (unsigned k = 0; k < 4; k++)
                m->shadow[location(d, i, j) + k] = color[k] ? 255 : 0;
    return true;
}

static bool check_layout(trial *m, vimg *v, layout d)
{
    unsigned w = d.width >> d.level, h = d.height >> d.level;
    if (!nvn_vk_refresh(&m->r, v) || !nvn_vk_begin(&m->r))
        return false;
    VkBufferImageCopy cp = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, d.level, d.layer, 1 },
                             .imageExtent = { w, h, 1 } };
    nvn_vk_barrier(g.cb);
    VK(vkCmdCopyImageToBuffer)(g.cb, v->image, VK_IMAGE_LAYOUT_GENERAL, m->read.buf, 1, &cp);
    nvn_vk_barrier(g.cb);
    if (!nvn_vk_flush(&m->r) || VK(vkQueueWaitIdle)(g.queue) != VK_SUCCESS)
        return false;
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++)
            for (unsigned k = 0; k < 4; k++) {
                unsigned a = location(d, x, y) + k;
                uint8_t got = ((uint8_t *)m->read.map)[(y * w + x) * 4 + k];
                if (got != m->shadow[a]) {
                    t_note("layout %ux%u mip=%u layer=%u pitch=%u offset=%u byte=%u got=%02x expected=%02x\n",
                            w, h, d.level, d.layer, d.pitch, d.offset, a, got, m->shadow[a]);
                    return false;
                }
            }
    return true;
}

static bool layouts(trial *m, unsigned *rng)
{
    unsigned layers = 2 + roll(rng) % 3;
    layout array = { .width = 8 + roll(rng) % 25, .height = 4 + roll(rng) % 5,
                     .levels = 2 + roll(rng) % 2, .offset = 16 * (roll(rng) % 32) };
    array.layer = roll(rng) % layers;
    array.level = roll(rng) % array.levels;
    layout linear = { .width = 4 + roll(rng) % 5, .height = 2 + roll(rng) % 5, .levels = 1,
                      .pitch = 32 * (1 + roll(rng) % 5), .offset = subresource(array) + 16 * (roll(rng) % 4) };
    vimg *a = make_layout(m, array, layers, END), *b = make_layout(m, linear, 1, END + 1);
    if (!a || !b || a == b)
        return false;
    layout other = array;
    other.level = (array.level + 1) % array.levels;
    other.layer = (array.layer + 1) % layers;
    for (m->step = 1; m->step <= 6; m->step++) {
        unsigned op = roll(rng) % 4;
        if (!random_clear(m, op < 2 ? b : a, op < 2 ? linear : op == 2 ? array : other, rng))
            return false;
    }
    return check_layout(m, a, array) && check_layout(m, b, linear) && check_layout(m, a, other);
}

static bool lifecycle(trial *m, unsigned *rng)
{
    unsigned src = A + roll(rng) % 3, dst = src + 1;
    unsigned bits = roll(rng), age = 1 + roll(rng) % 180, idle = 1 + roll(rng) % 120;
    if (!bind_view(m, src))
        return false;
    g.presents++;
    if (!paint(m, dst, bits, 0, 0, 4, shapes[dst].h, 0) ||
        !paint(m, src, ~bits, 0, 0, 4, shapes[src].h, 0) || !bind_view(m, dst) || !compare(m, WHOLE, false, true))
        return false;
    g.presents += age;
    if (!bind_view(m, dst))
        return false;
    uint64_t budget = roll(rng) % 3 == 0 ? 1u << 20 : roll(rng) % 2;
    nvn_vk_supersede_keep_set(budget);
    unsigned retired = nvn_vk_retire_superseded(&m->r, idle);
    nvn_vk_supersede_keep_set(UINT64_MAX);
    if (retired != (age >= idle && budget < m->image[src]->memory_size))
        return false;
    return compare(m, dst, roll(rng) & 1, false);
}

static bool viewport_draw(trial *m, unsigned *rng)
{
    unsigned x = roll(rng) % 3, y = roll(rng) % 3;
    VkViewport vp = { x, y, 1 + roll(rng) % (3 - x), 1 + roll(rng) % (3 - y), 0, 1 };
    float color[4];
    for (unsigned k = 0; k < 4; k++)
        color[k] = roll(rng) & 1;
    if (!bind_view(m, C) || !nvn_test_draw_color(&m->r, m->image[C], color, &vp))
        return false;
    for (unsigned j = y; j < y + vp.height; j++)
        for (unsigned i = x; i < x + vp.width; i++)
            for (unsigned k = 0; k < 4; k++)
                m->shadow[address(shapes[C], i, j) + k] = color[k] ? 255 : 0;
    return compare(m, WHOLE, false, false);
}

static bool descriptor_read(trial *m, unsigned *rng)
{
    unsigned slot = 45, view = A + roll(rng) % 4;
    if (!nvn_texset_layout() || !bind_view(m, view))
        return false;
    m->c.x[0] = 0;
    m->c.x[1] = slot;
    m->c.x[2] = handle(view);
    m->c.x[3] = 0;
    nvnh_nvnTexturePoolRegisterTexture(&m->c, m->mem);
    if (nvn_texset_sync_registered(&m->r) != RL_OK || !nvn_vk_flush(&m->r))
        return false;
    uint32_t result[2] = { 0 };
    nvn_test_read_handle(slot, result);
    return result[1] == slot && !memcmp(result, m->shadow + address(shapes[view], 1, 0), 4);
}

static bool sequence(trial *m, unsigned seed, bool fixed)
{
    unsigned rng = seed;
    m->seed = seed;
    m->step = 0;
    unsigned family = roll(&rng) % 256;
    if (!fixed) {
        nvn_obj_free(nvn_obj_get(0x100, NVN_POOL));
        nvn_vk_retire_images();
        memset(m->image, 0, sizeof m->image);
        memset(&m->st, 0, sizeof m->st);
        memset(m->shadow, seed & 255, sizeof m->shadow);
        memcpy(m->mem + BASE, m->shadow, sizeof m->shadow);
        if (!nvn_pool_make(0x100, 0, sizeof m->mem, 0x2a1))
            return false;
        if (family < 48)
            return layouts(m, &rng);
        if (family < 80)
            return lifecycle(m, &rng);
    }
    unsigned order = seed % 8;
    if (!fixed && !paint(m, WHOLE, roll(&rng), 0, 0, 16, 8, false))
        return false;
    if (!paint(m, A, 11, 0, 0, 4, 2, false))
        return false;
    if (order == 1 || order == 2) {
        bool small = order == 2;
        if (!paint(m, small ? SHORT : B, 12, 0, 0, small ? 4 : 1, small ? 1 : 2, false) ||
            !bind_view(m, C) || !bind_view(m, D) || (!small && !bind_view(m, B)) || !compare(m, D, false, false))
            return false;
    } else if (order >= 3 && order <= 6) {
        if (!bind_view(m, B) || !bind_view(m, C))
            return false;
        if (order != 6 && !compare(m, order == 5 ? WHOLE : B, order == 3, order == 5))
            return false;
        if (!compare(m, C, false, false))
            return false;
    }
    if (fixed)
        return true;
    if (family == 80 && !descriptor_read(m, &rng))
        return false;
    if (family >= 81 && family < 85 && !viewport_draw(m, &rng))
        return false;
    for (m->step = 1; m->step <= 12; m->step++) {
        unsigned op = roll(&rng) % 14, i = A + roll(&rng) % (END - A), bits = roll(&rng);
        if (op == 2 || op == 3)
            i = FLOAT_VIEW;
        if (op == 4 || op == 5)
            i = A + roll(&rng) % 4;
        shape d = shapes[i];
        if (op == 12) {
            unsigned mask = 1 + roll(&rng) % 14;
            unsigned view = A + roll(&rng) % 4, width = 1 + roll(&rng) % 4;
            if (!paint(m, view, bits, 0, 0, width, 2, mask))
                return false;
        } else if (op == 13) {
            uint64_t since = g.write_stamp;
            if (!bind_view(m, B) || !bind_view(m, C) || !paint(m, A, bits, 0, 0, 4, 2, 0))
                return false;
            m->image[B]->synced = true;
            if (!nvn_vk_sync_aliases(&m->r, since) || !compare(m, C, false, false) || !compare(m, B, true, false))
                return false;
        } else if (op < 4) {
            bool part = op & 1;
            unsigned x = part ? roll(&rng) % d.w : 0, y = part ? roll(&rng) % d.h : 0;
            unsigned w = part ? 1 + roll(&rng) % (d.w - x) : d.w;
            unsigned h = part ? 1 + roll(&rng) % (d.h - y) : d.h;
            if (!paint(m, i, bits, x, y, w, h, op >= 2))
                return false;
        } else if (op == 6) {
            if (!compare(m, WHOLE, false, true))
                return false;
        } else {
            if ((!m->image[i] || op >= 9) && !bind_view(m, i))
                return false;
            if (op <= 5 && !transfer(m, i, bits, op == 5))
                return false;
            if ((op == 7 || op == 8) && !compare(m, i, op == 8, false))
                return false;
        }
    }
    return compare(m, WHOLE, false, false);
}

static void trials(unsigned first, unsigned count, bool fixed)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static trial m;
    nvn_test_guest_memory(m.mem, sizeof m.mem);
    m.r.c = &m.c;
    m.r.mem = m.mem;
    m.r.st = &m.st;
    m.r.s = &m.set;
    CHECK(nvn_pool_make(0x100, 0, sizeof m.mem, 0x2a1));
    CHECK(nvn_vk_readback_new(&m.read, 2 * GOB));
    CHECK(count > 0);
    for (unsigned k = 0; k < count; k++) {
        bool matched = sequence(&m, first + k, fixed);
        if (!matched)
            t_note("alias failure seed=%u step=%u\n", first + k, m.step);
        CHECK(matched);
    }
    nvn_vk_staging_free(&m.read);
    t_note("alias first=%u sequences=%u\n", first, count);
}

TEST(nvn_alias_equal_dimensions_do_not_imply_equal_row_pitch)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static trial m;
    nvn_test_guest_memory(m.mem, sizeof m.mem);
    m.r.c = &m.c;
    m.r.mem = m.mem;
    m.r.st = &m.st;
    CHECK(nvn_pool_make(0x100, 0, sizeof m.mem, 0x2a1));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 2, .depth = 1, .levels = 1,
                       .flags = 1u << 4, .stride = 32, .pool = 0x100, .offset = BASE };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(handle(A), &d, NULL));
    vimg *first = nvn_vk_image(&m.r, handle(A));
    d.stride = 64;
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(handle(B), &d, NULL));
    vimg *second = nvn_vk_image(&m.r, handle(B));
    CHECK(first && second && first != second);
    static const float yellow[4] = { 1, 1, 0, 1 }, blue[4] = { 0, 0, 1, 1 };
    VkRect2D area = { {0, 0}, {4, 2} };
    CHECK_EQ(nvn_vk_clear_image(&m.r, first, 0, 0, 1, area, (const uint8_t *)yellow, "test"), RL_OK);
    CHECK_EQ(nvn_vk_clear_image(&m.r, second, 0, 0, 1, area, (const uint8_t *)blue, "test"), RL_OK);
    CHECK_EQ(nvn_vk_reading_buffer(&m.r, BASE, 80), RL_OK);
    CHECK(nvn_vk_flush(&m.r));
    for (unsigned i = 0; i < 80; i++) {
        bool expected = i < 16 || i >= 64 ? i % 4 >= 2 : i >= 32 && i < 48 && i % 4 != 2;
        CHECK_EQ(m.mem[BASE + i], expected ? 255 : 0);
    }
}

TEST(nvn_alias_registered_view_loads_the_selected_mip_and_layer)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static trial m;
    nvn_test_guest_memory(m.mem, sizeof m.mem);
    m.r.c = &m.c;
    m.r.mem = m.mem;
    m.r.st = &m.st;
    m.r.s = &m.set;
    CHECK(nvn_pool_make(0x100, 0, sizeof m.mem, 0x2a1));
    CHECK(nvn_vk_readback_new(&m.read, GOB));
    nvn_tex_desc d = { .target = 4, .format = 37, .width = 8, .height = 4, .depth = 2, .levels = 2,
                       .pool = 0x100, .offset = BASE };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(0x1000, &d, NULL));
    vimg *array = nvn_vk_image(&m.r, 0x1000);
    CHECK(array);
    nvn_tex_desc view = { .target = 1, .format = 37, .width = 4, .height = 2, .depth = 1, .levels = 1,
                          .pool = 0x100, .offset = BASE + d.layer_stride + d.level_offset[1] };
    CHECK(nvn_tex_layout(&view));
    CHECK(nvn_texture_record(handle(A), &view, NULL));
    m.image[A] = nvn_vk_image(&m.r, handle(A));
    CHECK(m.image[A] && m.image[A] != array);
    m.image[A]->synced = true;
    uint64_t since = g.write_stamp;
    static const float yellow[4] = { 1, 1, 0, 1 }, blue[4] = { 0, 0, 1, 1 };
    CHECK_EQ(nvn_vk_clear_image(&m.r, array, 1, 1, 1, (VkRect2D){ {0, 0}, {4, 2} },
                                (const uint8_t *)yellow, "test"), RL_OK);
    CHECK_EQ(nvn_vk_clear_image(&m.r, array, 0, 0, 1, (VkRect2D){ {0, 0}, {8, 4} },
                                (const uint8_t *)blue, "test"), RL_OK);
    CHECK(nvn_vk_sync_aliases(&m.r, since));
    CHECK_EQ(m.image[A]->written, array->drawn);
    for (unsigned i = 0; i < 32; i++)
        m.shadow[i] = i % 4 == 2 ? 0 : 255;
    CHECK(compare(&m, A, false, false));
    nvn_vk_staging_free(&m.read);
}

TEST(nvn_alias_rebind_keeps_blue_column) { trials(1, 1, true); }
TEST(nvn_alias_short_clear_keeps_yellow_row) { trials(2, 1, true); }

static void retire_saved(bool refresh)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes))
        return;
    static trial m;
    nvn_test_guest_memory(m.mem, sizeof m.mem);
    m.r.c = &m.c;
    m.r.mem = m.mem;
    m.r.st = &m.st;
    m.r.s = &m.set;
    CHECK(nvn_pool_make(0x100, 0, sizeof m.mem, 0x2a1));
    CHECK(nvn_vk_readback_new(&m.read, GOB));
    CHECK(bind_view(&m, A));
    g.presents++;
    CHECK(paint(&m, B, 12, 0, 0, 4, 3, false));
    CHECK(paint(&m, A, 11, 0, 0, 4, 2, false));
    CHECK(bind_view(&m, B));
    CHECK(compare(&m, WHOLE, false, true));
    g.presents += 100;
    CHECK(bind_view(&m, B));
    nvn_vk_supersede_keep_set(0);
    CHECK_EQ(nvn_vk_retire_superseded(&m.r, 60), 1);
    CHECK(compare(&m, B, refresh, false));
    nvn_vk_staging_free(&m.read);
}

TEST(nvn_alias_retired_refresh) { retire_saved(true); }
TEST(nvn_alias_retired_sample) { retire_saved(false); }
TEST(nvn_alias_byte_oracle)
{
    const char *seed = getenv("RELIFT_ALIAS_SEED"), *count = getenv("RELIFT_ALIAS_COUNT");
    trials(seed ? strtoul(seed, NULL, 0) : 1, count ? strtoul(count, NULL, 0) : 128, false);
}
TEST(nvn_alias_pool_finalize_preserves_other_pool)
{
    nvn_probes probes;
    if (!T_NEED_NVN(&probes)) return;
    static trial m;
    nvn_test_guest_memory(m.mem, sizeof m.mem);
    m.r.c = &m.c; m.r.mem = m.mem; m.r.st = &m.st; m.r.s = &m.set;
    CHECK(nvn_pool_make(0x100, 0, sizeof m.mem, 0x2a1));
    CHECK(nvn_pool_make(0x101, 0, sizeof m.mem, 0x2a1));
    CHECK(nvn_vk_readback_new(&m.read, GOB));
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 4, .height = 3, .depth = 1,
                       .levels = 1, .swizzle = {2,3,4,5}, .pool = 0x101, .offset = BASE };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(handle(B), &d, NULL));
    m.image[B] = nvn_vk_image(&m.r, handle(B));
    CHECK(m.image[B]);
    CHECK(paint(&m, B, 12, 0, 0, 4, 3, false));
    CHECK(paint(&m, A, 11, 0, 0, 4, 2, false));
    CHECK(nvn_vk_flush(&m.r));
    m.c.x[0] = 0x100;
    nvnh_nvnMemoryPoolFinalize(&m.c, m.mem);
    nvn_vk_retire_images();
    CHECK(nvn_vk_image(&m.r, handle(B)) == m.image[B]);
    CHECK(compare(&m, B, false, false));
    nvn_vk_staging_free(&m.read);
}
