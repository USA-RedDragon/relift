#ifndef RELIFT_ORBIS_TEST_CHECKED_SAMPLER_BIND_H
#define RELIFT_ORBIS_TEST_CHECKED_SAMPLER_BIND_H

#include "checked_sampler_bind.h"
#include <time.h>

#ifdef RL_TEST_SAMPLER_CALLBACKS
#include "sampler_bind_pair.h"
#define sampler_fixture_edge checked_sampler20
#define sampler_fixture_eval checked_sampler21
#else
static bool sampler_fixture_eval(const void *data, bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t out[4])
{
    for (unsigned i = 0; i < 4; ++i)
        if (!read_word(data, 33 + 16 + i, out + i))
            return false;
    out[0] |= (1u << 27) | 4u;
    return true;
}

static bool sampler_fixture_edge(const void *data, bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t out[4])
{
    if (!sampler_fixture_eval(data, read_word, out))
        return false;
    out[0] &= ~4u;
    return true;
}

#endif

typedef struct sampler_fixture {
    desc_fixture draw;
    rl_ps_site sites[2];
    rl_ps_answer answers[2];
    rl_ps_sampler_recipe recipes[2];
    rl_ps_sampler_program program;
    rl_ps_sampler_frame frame;
    rl_ps_sampler_table table;
    rl_ps_desc_image images[2];
    rl_ps_request demand[2];
} sampler_fixture;

static void sampler_fixture_init(sampler_fixture *f)
{
    memset(f, 0, sizeof *f);
    desc_init(&f->draw);
    for (unsigned i = 0; i < 2; ++i) {
        f->sites[i] = (rl_ps_site){ .base = 65536, .offset = 64 * i, .extent = 4096, .version = 7, .words = i ? 4 : 8 };
        f->answers[i].request = (rl_ps_request){ .claimed = 1, .kind = 1, .epoch_lo = 11, .site = i,
            .version = 7, .offset = 64 * i, .lo = 65536 + 64 * i, .words = f->sites[i].words };
        f->recipes[i] = (rl_ps_sampler_recipe){ .node = 6 + 2 * i, .binding = 3 + i, .op = RL_PS_SAMPLE_2D,
            .eval = i ? sampler_fixture_eval : sampler_fixture_edge };
        f->demand[i] = (rl_ps_request){ .claimed = 1, .kind = 2, .epoch_lo = 11, .site = 6 + 2 * i, .attempt = i + 1 };
    }
    memcpy(f->answers[0].data, f->draw.bytes.entries[0].data, 32);
    f->answers[1].data[0] = 22;
    f->program = (rl_ps_sampler_program){ .sites = f->sites, .site_count = 2, .recipes = f->recipes, .count = 2 };
    f->frame = (rl_ps_sampler_frame){ .program = &f->program, .answers = f->answers, .answered.bits = { 3 },
        .epoch = 11, .attempt = 2, .version = 7, .capacity = 2 };
}

static const char *sampler_fixture_prepare(sampler_fixture *f, unsigned i)
{
    desc_fixture *d = &f->draw;
    return rl_ps_sampler_prepare(&f->table, &f->frame, i, &f->demand[i], d->p, &d->packet, &d->draw, &f->images[i]);
}

static bool sampler_stopped(sampler_fixture *f, unsigned i, const char *expected)
{
    const char *stop = sampler_fixture_prepare(f, i);
    if (stop && strstr(stop, expected))
        return true;
    fprintf(stderr, "sampler: expected %s, got %s\n", expected, stop ? stop : "ready");
    return false;
}

TEST(ps_sampler_bind_stops)
{
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    sampler_fixture f;
    sampler_fixture_init(&f);
    static uint32_t before[WORDS];
    memcpy(before, g_mem, sizeof before);
    CHECK(!sampler_fixture_prepare(&f, 0));
    ++f.frame.attempt;
    ++f.frame.version;
    CHECK(sampler_stopped(&f, 0, "PS sampler stale frame"));
    --f.frame.version;
    ++f.answers[1].request.epoch_hi;
    CHECK(sampler_stopped(&f, 0, "PS sampler stale answer"));
    --f.answers[1].request.epoch_hi;
    ++f.answers[1].request.version;
    CHECK(sampler_stopped(&f, 0, "PS sampler stale answer"));
    --f.answers[1].request.version;
    f.answers[1].request.attempt = 1;
    CHECK(sampler_stopped(&f, 0, "PS sampler missing word"));
    f.answers[1].request.attempt = 0;
    f.frame.answered.bits[0] = 1;
    CHECK(sampler_stopped(&f, 0, "PS sampler missing word"));
    f.frame.answered.bits[0] = 3;
    f.frame.capacity = 1;
    CHECK(sampler_stopped(&f, 1, "PS sampler table full"));
    f.frame.capacity = 2;
    ++f.demand[0].site;
    CHECK(sampler_stopped(&f, 0, "PS sampler demand"));
    --f.demand[0].site;
    f.answers[1].data[0] = 16;
    CHECK(sampler_stopped(&f, 0, "PS sampler changed result"));
    f.answers[1].data[0] = 23;
    CHECK(sampler_stopped(&f, 1, "CLAMP_X"));
    CHECK(!memcmp(before, g_mem, sizeof before));
    rl_orbis_pm4_free(f.draw.p);
}

static sampler_fixture *sampler_active;
static unsigned sampler_slot, sampler_writes;
static uint64_t sampler_wait_ns, sampler_wait_cpu;

static uint64_t sampler_clock(bool cpu)
{
#if defined(__linux__)
    struct timespec t;
    if (!clock_gettime(cpu ? CLOCK_THREAD_CPUTIME_ID : CLOCK_MONOTONIC, &t))
        return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
#else
    (void)cpu;
#endif
    return 0;
}

static rlvk_result RLVK_CALL sampler_wait(rlvk_handle device, uint32_t count, const rlvk_handle *fences,
                                         uint32_t all, uint64_t timeout)
{
    uint64_t start = sampler_clock(false);
    uint64_t cpu = sampler_clock(true);
    rlvk_result result = rl_vkdev()->checked_WaitForFences(device, count, fences, all, timeout);
    sampler_wait_cpu += sampler_clock(true) - cpu;
    sampler_wait_ns += sampler_clock(false) - start;
    return result;
}

static void RLVK_CALL sampler_update(rlvk_handle device, uint32_t count, const rlvk_write_descriptor_set *writes,
                                     uint32_t copies, const void *copy)
{
    sampler_fixture *f = sampler_active;
    if (!f || count != 1 || writes->dstBinding != 3 + sampler_slot || !writes->pImageInfo) {
        rl_vkdev()->vkUpdateDescriptorSets(device, count, writes, copies, copy);
        return;
    }
    rl_ps_desc_image *image = &f->images[sampler_slot];
    rl_ps_desc_pin pin = image->source;
    pin.image = image;
    const rlvk_descriptor_image_info *info = writes->pImageInfo;
    pin.pair.view = info->imageView;
    rl_ps_desc_row row = { 0 };
    if (f->frame.attempt == 2) {
        --pin.attempt;
        const char *stale = rl_ps_sampler_bind(&f->table, &f->frame, sampler_slot, &pin, rl_vkdev(), writes->dstSet, &row);
        CHECK(stale && !strcmp(stale, "PS sampler stale view"));
        CHECK_EQ(row.record[0], 0);
        ++pin.attempt;
    }
    const char *stop = rl_ps_sampler_bind(&f->table, &f->frame, sampler_slot, &pin, rl_vkdev(), writes->dstSet, &row);
    if (stop)
        fprintf(stderr, "sampler bind: %s\n", stop);
    CHECK(!stop);
    CHECK_EQ(row.record[0], RL_PS_DESC_READY);
    CHECK_EQ(row.record[1], 11);
    CHECK_EQ(row.record[3], f->frame.attempt);
    CHECK_EQ(row.record[4], 6 + 2 * sampler_slot);
    CHECK_EQ(row.record[5], 7);
    CHECK(!memcmp(row.record + 6, pin.words, sizeof pin.words));
    CHECK_EQ(row.pair.view, pin.pair.view);
    CHECK(row.pair.sampler);
    ++sampler_writes;
}

TEST(ps_sampler_bind_pixels)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    if (!T_NEED_VK(rl_vkdev_probe()))
        return;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(DESC_TEX, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    sampler_fixture f;
    sampler_fixture_init(&f);
    desc_fixture *d = &f.draw;
    g_mem[(DESC_TEX - BASE) / 4] = 0xff332211;
    uint32_t *out = g_mem + (DESC_OUT - BASE) / 4;
    static rlvk_dev device;
    device = *rl_vkdev();
    device.vkUpdateDescriptorSets = sampler_update;
    device.checked_WaitForFences = sampler_wait;
    uint64_t cpu[2] = { 0 }, fence_wall[2] = { 0 };
    uint32_t frag[192], abi[2][36] = { { 0x3f800000 } }, shadow[128] = { 0 };
    rl_orbis_texture textures[2];
    for (unsigned pair = 0; pair < 14; ++pair) {
        unsigned slot = pair != 0;
        sampler_slot = slot;
        f.frame.attempt = pair + 2;
        d->bytes.entries[0].data[8] = (1u << 27) | (slot ? 22u : 18u);
        uint32_t pixels[2][64];
        for (unsigned order = 0; order < 2; ++order) {
            unsigned checked = order ^ (pair & 1);
            sampler_active = checked ? &f : NULL;
            sampler_writes = 0;
            sampler_wait_ns = sampler_wait_cpu = 0;
            memset(out, 0x55, 256);
            uint64_t start = sampler_clock(true);
            if (checked) {
                CHECK(!sampler_fixture_prepare(&f, slot));
                textures[slot] = f.images[slot].texture;
            } else {
                CHECK(desc_prepare(d, 0));
                textures[slot] = d->images[0].texture;
            }
            size_t size = desc_fragment(frag, &textures[slot], RL_PS_SAMPLE_2D, 3 + slot, true);
            rl_orbis_draw_programs programs = { mip_diagonal_vert, frag, sizeof mip_diagonal_vert, size, &device,
                .abi = abi, .texture = textures, .texture_count = slot + 1, .texture_version = 7, .fragment_shadow = shadow };
            CHECK(rl_orbis_draw_execute(&programs, d->p, &d->packet, &d->draw));
            uint64_t elapsed = sampler_clock(true) - start;
            if (pair >= 2) {
                CHECK(elapsed >= sampler_wait_cpu);
                cpu[checked] += elapsed - sampler_wait_cpu;
                fence_wall[checked] += sampler_wait_ns;
            }
            CHECK_EQ(sampler_writes, checked);
            memcpy(pixels[checked], out, 256);
        }
        CHECK(!memcmp(pixels[0], pixels[1], sizeof pixels[0]));
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x)
                CHECK_EQ(out[8 * y + x], x >= 2 && x < 6 && y >= 2 && y < 6 ? (slot ? 0 : 0xff332211u) : 0x55555555u);
    }
    sampler_active = NULL;
    CHECK_EQ(f.table.created, 2);
    fprintf(stderr, "sampler pairs=12 direct/checked cpu_ns=%llu/%llu fence_wall_ns=%llu/%llu driver=%s\n",
            (unsigned long long)cpu[0], (unsigned long long)cpu[1], (unsigned long long)fence_wall[0],
            (unsigned long long)fence_wall[1], device.name);
    rl_ps_sampler_end(&f.table);
    rl_orbis_pm4_free(d->p);
}

#endif
