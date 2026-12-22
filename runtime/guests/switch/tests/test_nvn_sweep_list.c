#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "nvn/nvn_watch.h"
#include "tc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NTEX 24u

#define ID0 3000u

static struct {
    rl_ctx *c;
    uint8_t *m;
    uint64_t heap, at, hp;
    uint64_t tex[2 * NTEX];
    uint32_t reg[NTEX];
    nvn_gfx st;
    replay r;
    bool ok;
} f;

static uint64_t storage_of(uint32_t k) { return (uint64_t)k * 16 * f.hp; }

static void reg(uint32_t k, uint32_t o)
{
    f.c->x[3] = 0;
    f.c->x[1] = ID0 + k;
    f.c->x[2] = f.tex[o];
    nvnh_nvnTexturePoolRegisterTexture(f.c, f.m);
    f.reg[k] = o;
}

static void setup(void)
{
    f.ok = false;
    f.c = t_boot(NULL);
    if (!T_NEED_NVN_READY() || !T_CHECK_SETUP(nvn_texset_layout() != NULL))
        return;
    f.heap = t_heap(f.c, 0x2000000);
    f.hp = hos.vm.host_page;
    f.at = (f.heap + 0x80000 + 16 * f.hp - 1) / (16 * f.hp) * (16 * f.hp);
    f.m = t_mem();
    uint64_t pool = f.heap + 0x300;
    CHECK(nvn_pool_make(pool, f.at, 16 * NTEX * f.hp, 0));
    for (uint32_t o = 0; o < 2 * NTEX; o++) {
        nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1,
                           .flags = 1u << 4, .stride = 256, .pool = pool, .offset = storage_of(o < NTEX ? o : (o + 1) % NTEX) };
        CHECK(nvn_tex_layout(&d));
        f.tex[o] = f.heap + 0x400 + 0x100 * o;
        CHECK(nvn_texture_record(f.tex[o], &d, NULL));
    }
    memset(&f.st, 0, sizeof f.st);
    memset(&f.r, 0, sizeof f.r);
    f.r.c = f.c;
    f.r.mem = f.m;
    f.r.st = &f.st;
    nvn_texset_narrow_force(0);
    nvn_texset_sweep_dirty_force(1);
    nvn_texset_sweep_list_force(1);
    nvn_texset_sweep_list_check_force(true);
    for (uint32_t k = 0; k < NTEX; k++)
        reg(k, k);
    f.ok = true;
}

static void teardown(void)
{
    CHECK(nvn_vk_flush(&f.r));
    nvn_texset_sweep_list_check_force(false);
    nvn_texset_sweep_list_force(-1);
    nvn_texset_sweep_dirty_force(0);
    nvn_texset_narrow_force(-1);
}

static void sweep(void)
{
    g.presents++;
    CHECK_EQ(nvn_texset_sync_registered(&f.r), RL_OK);
    CHECK(nvn_vk_flush(&f.r));
}

static void cpu_write(uint32_t k, uint32_t at) { f.m[f.at + storage_of(k) + at % (16 * 1024)] ^= 0x5a; }

static void elsewhere(void) { nvn_watch_touch(f.heap + 0x10000, f.hp); }

static void list_counts(uint64_t out[6]) { nvn_texset_sweep_list_counts(out); }

TEST(nvn_sweep_list_visits_exactly_the_marked_and_unquiet_ids)
{
    setup();
    if (!T_FIXTURE(f.ok))
        return;
    sweep();
    sweep();
    uint64_t l0[6], l1[6], v0, s0, d0, v1, s1, d1;
    list_counts(l0);
    cpu_write(5, 100);
    uint64_t u0 = nvn_vk_uploads();
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    sweep();
    nvn_texset_sweep_counts(&v1, &s1, &d1);
    list_counts(l1);
    CHECK_EQ(l1[0] - l0[0], 1u);
    CHECK_EQ(v1 - v0, 1u);
    CHECK(nvn_vk_uploads() > u0);
    CHECK_EQ(l1[4], l0[4]);
    list_counts(l0);
    reg(9, NTEX + 9);
    cpu_write(17, 4000);
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    sweep();
    nvn_texset_sweep_counts(&v1, &s1, &d1);
    list_counts(l1);
    CHECK_EQ(l1[0] - l0[0], 1u);
    CHECK_EQ(v1 - v0, 2u);
    CHECK_EQ(l1[4], l0[4]);
    CHECK(l1[3] - l0[3] < NTEX);
    elsewhere();
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    sweep();
    nvn_texset_sweep_counts(&v1, &s1, &d1);
    CHECK_EQ(v1 - v0, 0u);
    vimg *v = nvn_vk_image(&f.r, f.tex[f.reg[3]]);
    CHECK(v != NULL);
    if (v) {
        list_counts(l0);
        bool was = v->sync_pending;
        v->sync_pending = true;
        elsewhere();
        sweep();
        v->sync_pending = was;
        list_counts(l1);
        CHECK(l1[4] > l0[4]);
        nvn_valid_touch_by(1);
        elsewhere();
        sweep();
    }
    teardown();
}

TEST(nvn_sweep_list_walks_every_id_when_marked_all_overflowed_lost_or_checking)
{
    setup();
    if (!T_FIXTURE(f.ok))
        return;
    sweep();
    sweep();
    uint64_t a[6], b[6], v0, s0, d0, v1, s1, d1;
    list_counts(a);
    nvn_valid_touch_by(1);
    elsewhere();
    nvn_texset_sweep_counts(&v0, &s0, &d0);
    sweep();
    nvn_texset_sweep_counts(&v1, &s1, &d1);
    list_counts(b);
    CHECK_EQ(b[0], a[0]);
    CHECK_EQ(b[5] - a[5], 1u);
    CHECK(v1 - v0 >= NTEX);
    vimg *v = nvn_vk_image(&f.r, f.tex[f.reg[0]]);
    CHECK(v != NULL);
    list_counts(a);
    for (uint32_t i = 0; v && i < 1100; i++)
        nvn_texset_image_event(v);
    elsewhere();
    sweep();
    list_counts(b);
    CHECK_EQ(b[0], a[0]);
    CHECK_EQ(b[1] - a[1], 1u);
    CHECK_EQ(b[5] - a[5], 1u);
    list_counts(a);
    for (uint32_t i = 0; i < 2100; i++)
        nvn_watch_touch(f.heap + 0x10000 + (i % 16) * f.hp, f.hp);
    sweep();
    list_counts(b);
    CHECK_EQ(b[0], a[0]);
    CHECK_EQ(b[1] - a[1], 1u);
    list_counts(a);
    nvn_texset_sweep_dirty_force(2);
    elsewhere();
    sweep();
    nvn_texset_sweep_dirty_force(1);
    list_counts(b);
    CHECK_EQ(b[0], a[0]);
    CHECK_EQ(b[5], a[5]);
    elsewhere();
    sweep();
    list_counts(a);
    CHECK_EQ(a[0], b[0]);
    CHECK_EQ(a[5] - b[5], 1u);
    cpu_write(2, 7);
    sweep();
    list_counts(b);
    CHECK_EQ(b[0] - a[0], 1u);
    CHECK_EQ(b[4], a[4]);
    teardown();
}

static uint32_t rnd(uint64_t *s)
{
    *s = *s * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(*s >> 33);
}

TEST(nvn_sweep_list_matches_the_full_walk_over_random_changes)
{
    setup();
    if (!T_FIXTURE(f.ok))
        return;
    sweep();
    uint64_t a[6], b[6], s = 0x5eed;
    list_counts(a);
    for (uint32_t it = 0; it < 2000; it++) {
        uint32_t ops = 1 + rnd(&s) % 3;
        for (uint32_t o = 0; o < ops; o++) {
            uint32_t k = rnd(&s) % NTEX, what = rnd(&s) % 100;
            if (what < 30) {
                cpu_write(k, rnd(&s));
            } else if (what < 45) {
                reg(k, rnd(&s) % 2 ? k : NTEX + k);
            } else if (what < 55) {
                nvn_watch_touch(f.at + storage_of(k) + (rnd(&s) % 4) * f.hp, f.hp);
            } else if (what < 62) {
                vimg *v = nvn_vk_image(&f.r, f.tex[f.reg[k]]);
                if (v)
                    nvn_vk_written(v);
            } else if (what < 66) {
                elsewhere();
            } else if (what < 68) {
                nvn_valid_touch_by(1);
            } else if (what < 70) {
                nvn_texset_sweep_dirty_force(2);
            } else if (what < 73) {
                nvn_texset_narrow_force(1);
            } else if (what < 76) {
                nvn_texset_narrow_force(0);
            }
        }
        sweep();
        nvn_texset_sweep_dirty_force(1);
    }
    list_counts(b);
    t_note("  %llu sweeps by the list (%llu ids weighed), %llu full walks instead, %llu partway, %llu rebuilds\n",
           (unsigned long long)(b[0] - a[0]), (unsigned long long)(b[3] - a[3]), (unsigned long long)(b[1] - a[1]),
           (unsigned long long)(b[2] - a[2]), (unsigned long long)(b[5] - a[5]));
    CHECK(b[0] - a[0] >= 100);
    CHECK_EQ(b[4], a[4]);
    teardown();
}
