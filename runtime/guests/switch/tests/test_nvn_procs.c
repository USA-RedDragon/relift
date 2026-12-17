/**
 * @file test_nvn_procs.c
 * @brief nvnDeviceGetProcAddress for names relift does not implement: the game's driver loader decides between NULL
 * (a name no NVN driver has) and a slot that stops when called (a name the driver has and relift does not serve).
 */
#include "nvn/nvn.h"
#include "nvn/nvn_async.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "hos.h"

#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "t.h"
#include "tc.h"

#include <string.h>

#define RET 0x7000000ull

/** @brief A stand-in for the driver's nvnBootstrapLoaderInternal: knows nvnDeviceFakeKnownNVX only. */
static uint64_t fake_loader(rl_ctx *c, uint8_t *mem)
{
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = !strcmp(name, "nvnDeviceFakeKnownNVX") ? 0x9990000ull : 0;
    return c->x[30];
}

static uint64_t proc(rl_ctx *c, uint64_t heap, const char *name)
{
    strcpy((char *)(t_mem() + heap), name);
    c->x[0] = 0;
    c->x[1] = heap;
    c->x[30] = RET;
    return nvnh_nvnDeviceGetProcAddress(c, t_mem()) == RET ? c->x[0] : 0xdead;
}

TEST(nvn_sparse_tile_layout_uses_a_layer_slot_for_an_impure_getter)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), tex = heap + 0x400, out = heap + 0x800;
    static const char *const impure[] = { "nvnTextureGetSparseTileLayout", "step budget",
                                          "nvnTextureGetRawStorageClass", "unknown store", NULL };
    static const struct rl_nvn_driver driver = { .generation = 2, .nimpure = 2, .impure = impure };
    rl_nvn_set_driver(&driver);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    uint64_t addr = proc(c, heap, impure[0]);
    CHECK(addr != 0);
    CHECK_EQ(addr, rl_nvn_proc(impure[0]));
    CHECK(nvn_impure(impure[0]) != NULL);
    CHECK(nvn_impure(impure[2]) != NULL);
    CHECK_EQ(rl_nvn_proc(impure[2]), 0);

    /* Four output words from the NVN2 SDK getter: mip tail, round-up, BC array, ASTC, volumes and MSAA. */
    static const struct {
        uint32_t target, format, w, h, d, levels, flags, samples, words[4];
    } cases[] = {
        { 1, 37, 1024, 512, 1, 10, 32, 0, { 3, 128, 128, 1 } },
        { 1, 37, 127, 128, 1, 6, 32, 0, { 0 } },
        { 1, 37, 255, 255, 1, 8, 32, 0, { 1, 128, 128, 1 } },
        { 1, 37, 255, 255, 1, 8, 0x820, 0, { 2, 128, 128, 1 } },
        { 4, 65, 2048, 1024, 12, 12, 32, 0, { 3, 512, 256, 1 } },
        { 1, 122, 2048, 1024, 1, 11, 32, 0, { 3, 320, 256, 1 } },
        { 2, 37, 256, 128, 64, 9, 32, 0, { 3, 32, 32, 16 } },
        { 2, 1, 128, 128, 63, 7, 32, 0, { 1, 64, 32, 32 } },
        { 2, 46, 128, 128, 128, 8, 32, 0, { 4, 16, 16, 16 } },
        { 5, 37, 512, 512, 1, 1, 32, 4, { 1, 64, 64, 1 } },
        { 1, 37, 512, 512, 1, 5, 0, 0, { 0 } },
        { 1, 37, 512, 512, 1, 5, 34, 0, { 0 } },
        { 1, 34, 512, 512, 1, 4, 32, 0, { 0 } },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        nvn_tex_desc d = { .target = cases[i].target, .format = cases[i].format, .width = cases[i].w,
                           .height = cases[i].h, .depth = cases[i].d, .levels = cases[i].levels,
                           .flags = cases[i].flags, .samples = cases[i].samples };
        CHECK(nvn_texture_record(tex, &d, NULL));
        memset(t_mem() + out - 4, 0xcc, 24);
        c->x[0] = tex;
        c->x[1] = out;
        c->x[30] = RET;
        CHECK_EQ(rl_lookup(c, addr)(c, t_mem()), RET);
        for (unsigned j = 0; j < 4; j++)
            CHECK_EQ(rl_ld32(t_mem(), out + j * 4), cases[i].words[j]);
        CHECK_EQ(rl_ld32(t_mem(), out - 4), 0xccccccccu);
        CHECK_EQ(rl_ld32(t_mem(), out + 16), 0xccccccccu);
    }
    /* A different impure getter still stops rather than executing unchecked driver code. */
    uint64_t unsafe_addr = proc(c, heap, impure[2]);
    CHECK(unsafe_addr != 0 && unsafe_addr != addr);
    CHECK_EQ(rl_lookup(c, unsafe_addr)(c, t_mem()), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    rl_nvn_set_driver(NULL);
}

TEST(nvn_a_proc_the_games_driver_does_not_have_is_null)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    c->sp = heap + 0x100000;
    static rl_fn const fns[1] = { fake_loader };
    uint64_t addrs[1] = { t_code(0) };
    t_guest_fns(addrs, fns, 1);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    CHECK_EQ(proc(c, heap, "nvnCUDAInteropFunction"), 0);
    uint64_t known = proc(c, heap, "nvnDeviceFakeKnownNVX");
    CHECK(known != 0 && known != 0x9990000ull);
    CHECK(proc(c, heap, "nvnQueueSubmitCommands") != 0);
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0);
    CHECK(proc(c, heap, "nvnCUDAInteropFunction") != 0);
}

/* Fake only the title's SDK getters; the relift dispatch and layout code are real. */
static uint64_t offset_layout_getter(rl_ctx *c, uint8_t *mem)
{
    for (unsigned i = 0; i < 6; i++) {
        if (c->pc == t_code(1 + i)) {
            c->x[0] = rl_ld32(mem, c->x[0] + 4 * i);
            return c->x[30];
        }
    }
    if (c->pc == t_code(7) || c->pc == t_code(8)) {
        rl_st32(mem, c->x[1], rl_ld32(mem, c->x[0] + (c->pc == t_code(7) ? 0 : 4)));
        rl_st32(mem, c->x[2], 1);
        c->x[0] = 1;
    } else
        c->x[0] = 0;
    return c->x[30];
}

static uint64_t offset_layout_loader(rl_ctx *c, uint8_t *mem)
{
    static const char *const names[] = {
        "nvnTextureBuilderGetTarget", "nvnTextureBuilderGetFormat", "nvnTextureBuilderGetWidth",
        "nvnTextureBuilderGetHeight", "nvnTextureBuilderGetDepth", "nvnTextureBuilderGetLevels",
        "nvnTextureViewGetLevels", "nvnTextureViewGetLayers",
    };
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = !strncmp(name, "nvnTextureBuilderGet", sizeof("nvnTextureBuilderGet") - 1) ? t_code(9) : 0;
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(name, names[i]))
            c->x[0] = t_code(1 + i);
    return c->x[30];
}

static void offset_layout_driver(rl_ctx *c)
{
    static const struct rl_nvn_driver driver = { .generation = 1 };
    rl_nvn_set_driver(&driver);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull, addrs[10];
    rl_fn fns[10] = { offset_layout_loader };
    for (unsigned i = 0; i < 10; i++) {
        addrs[i] = t_code(i);
        if (i)
            fns[i] = offset_layout_getter;
    }
    t_guest_fns(addrs, fns, 10);
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
}

TEST(nvn_view_offset_uses_selected_subresource_of_retained_layout)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), tex = heap + 0x200, builder = heap + 0x400, view = heap + 0x600;
    uint8_t *mem = t_mem();
    c->sp = heap + 0x80000;
    offset_layout_driver(c);
    const uint32_t bc1[] = { 4, 65, 16, 16, 3, 3 };
    memcpy(mem + builder, bc1, sizeof bc1);
    rl_st32(mem, view, 2);
    rl_st32(mem, view + 4, 2);
    uint64_t offset = 0;
    CHECK_EQ(nvn_proc_call(c, mem, "nvnTextureBuilderGetViewOffset", (uint64_t[]){builder, view}, 2, &offset), RL_OK);
    CHECK_EQ(offset, 4096); /* (Two layers × three levels + two levels) × 512 bytes per GOB. */
    nvn_tex_desc d = { .target = 4, .format = 65, .width = 16, .height = 16, .depth = 3, .levels = 3, .offset = 0x9000 };
    CHECK(nvn_tex_layout(&d));
    CHECK(nvn_texture_record(tex, &d, mem + builder));
    const uint32_t volume[] = { 2, 37, 8, 8, 4, 3 };
    memcpy(mem + builder, volume, sizeof volume);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnTextureGetViewOffset", (uint64_t[]){tex, view}, 2, &offset), RL_OK);
    CHECK_EQ(offset, 4096);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnTextureGetViewOffset", (uint64_t[]){tex, 0}, 2, &offset), RL_OK);
    CHECK_EQ(offset, 0);
    rl_st32(mem, view + 4, 0);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnTextureBuilderGetViewOffset", (uint64_t[]){builder, view}, 2, &offset), RL_OK);
    CHECK_EQ(offset, 3072); /* Four GOB slices at level 0, two at level 1. */
    rl_st32(mem, view, 3);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnTextureGetViewOffset", (uint64_t[]){tex, view}, 2, &offset), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(nvn_sample_locations_pack_and_round_trip_asymmetric_sixteenths)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), state = heap + 0x100, data = heap + 0x200, out = heap + 0x300;
    uint8_t *mem = t_mem();
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    c->sp = heap + 0x80000;
    memset(mem + state, 0xab, 24);
    memset(mem + out - 1, 0xcd, 26);
    const float xy[] = { 0.03125f, 0.09375f, -0.25f, 1.5f, 0.75f, 0.3125f };
    const float expect[] = { 1.f / 16, 2.f / 16, 0, 15.f / 16, 12.f / 16, 5.f / 16 };
    memcpy(mem + data, xy, sizeof xy);
    uint64_t args[] = { state, 7, 3, data };
    CHECK_EQ(nvn_proc_call(c, mem, "nvnMultisampleStateSetSampleLocations", args, 4, NULL), RL_OK);
    for (unsigned i = 0; i < 24; i++)
        CHECK_EQ(mem[state + i], i == 11 ? 0x21 : i == 12 ? 0xf0 : i == 13 ? 0x5c : 0xab);
    args[3] = out;
    CHECK_EQ(nvn_proc_call(c, mem, "nvnMultisampleStateGetSampleLocations", args, 4, NULL), RL_OK);
    CHECK(!memcmp(mem + out, expect, sizeof expect));
    CHECK_EQ(mem[out - 1], 0xcd);
    CHECK_EQ(mem[out + sizeof expect], 0xcd);
    args[1] = 14;
    CHECK_EQ(nvn_proc_call(c, mem, "nvnMultisampleStateGetSampleLocations", args, 4, NULL), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

static uint64_t sampler_loader(rl_ctx *c, uint8_t *mem)
{
    c->x[0] = !strcmp((const char *)(mem + c->x[0]), "nvnSamplerInitialize") ? t_code(4) : 0;
    return c->x[30];
}

static uint64_t sampler_init(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 1;
    return c->x[30];
}

TEST(nvn_sampler_pool_snapshots_a_builder_like_an_initialized_sampler)
{
    rl_ctx *c = t_boot(NULL);
    static const struct rl_nvn_driver nvn1 = { .generation = 1, .api_major = 55, .api_minor = 15, .sdk = "16.2.0" };
    rl_nvn_set_driver(&nvn1);
    uint64_t heap = t_heap(c, 0x400000), pool = heap + 0x100, sampler = heap + 0x200, builder = heap + 0x200000;
    c->sp = heap + 0x100000;
    static rl_fn const fns[] = { sampler_loader, sampler_init };
    uint64_t addrs[] = { t_code(0), t_code(4) };
    t_guest_fns(addrs, fns, 2);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    const char *name = "nvnSamplerPoolRegisterSamplerBuilder";
    CHECK(proc(c, heap, name) != 0);
    nvn_texset_select_pools(0, pool);
    uint8_t *mem = t_mem(), expected[128], direct[128], object[128];
    for (unsigned i = 0; i < sizeof expected; i++)
        expected[i] = (uint8_t)(i + 1);
    memcpy(mem + builder, expected, sizeof expected);
    uint64_t ok = 0;
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolInitialize", (uint64_t[]){ pool, heap + 0x400, 0, 512 }, 4, &ok), RL_OK);
    CHECK(ok);
    CHECK_EQ(nvn_proc_call(c, mem, name, (uint64_t[]){ pool, 300, builder }, 3, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerInitialize", (uint64_t[]){ sampler, builder }, 2, &ok), RL_OK);
    CHECK(ok);
    memset(mem + builder, 0, sizeof expected);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolRegisterSampler", (uint64_t[]){ pool, 301, sampler }, 3, NULL), RL_OK);
    CHECK(nvn_sampler_registered(300, direct));
    CHECK(nvn_sampler_registered(301, object));
    CHECK(!memcmp(direct, expected, sizeof direct));
    CHECK(!memcmp(direct, object, sizeof direct));
    CHECK_EQ(nvn_sampler_address(300), 0);
    CHECK_EQ(nvn_sampler_address(301), sampler);
    CHECK_EQ(nvn_proc_call(c, mem, name, (uint64_t[]){ pool, 300, builder }, 3, NULL), RL_OK);
    CHECK_EQ(t_heap(c, 0x200000), heap); /* Release the builder before replay reads its slot. */
    CHECK(nvn_sampler_registered(300, direct));
    CHECK(!memcmp(direct, (uint8_t[128]){ 0 }, sizeof direct));
    CHECK(nvn_sampler_registered(301, object));
    CHECK(!memcmp(object, expected, sizeof object));
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerFinalize", &sampler, 1, NULL), RL_OK);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerPoolFinalize", &pool, 1, NULL), RL_OK);
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0);
    rl_nvn_set_driver(NULL);
}

typedef struct registration_gate {
    pthread_mutex_t lock;
    pthread_cond_t cv;
    struct timespec deadline;
    bool released;
    int status;
} registration_gate;

#define REGISTRATION_GATE { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER }

static void hold_registration_worker(void *arg)
{
    registration_gate *gate = arg;
    pthread_mutex_lock(&gate->lock);
    while (!gate->released && !gate->status)
        gate->status = pthread_cond_timedwait(&gate->cv, &gate->lock, &gate->deadline);
    pthread_mutex_unlock(&gate->lock);
}

static void release_registration_worker(registration_gate *gate)
{
    pthread_mutex_lock(&gate->lock);
    gate->released = true;
    pthread_cond_signal(&gate->cv);
    pthread_mutex_unlock(&gate->lock);
}

static void registration_gate_start(registration_gate *gate, unsigned ms)
{
    clock_gettime(CLOCK_REALTIME, &gate->deadline);
    gate->deadline.tv_nsec += (long)(ms % 1000) * 1000000;
    gate->deadline.tv_sec += ms / 1000 + gate->deadline.tv_nsec / 1000000000;
    gate->deadline.tv_nsec %= 1000000000;
    alarm(10); /* Also bound synchronous calls that drain the worker. */
}

static void registration_gate_finish(registration_gate *gate)
{
    nvn_async_drain();
    pthread_cond_destroy(&gate->cv);
    pthread_mutex_destroy(&gate->lock);
    alarm(0);
}

TEST(nvn_queued_registrations_own_the_sampler_bytes_and_texture_view)
{
    rl_ctx *c = t_boot(NULL);
    static const struct rl_nvn_driver nvn1 = { .generation = 1, .api_major = 55, .api_minor = 15, .sdk = "16.2.0" };
    rl_nvn_set_driver(&nvn1);
    uint64_t heap = t_heap(c, 0x200000), texture_pool = heap + 0x100, sampler_pool = heap + 0x200;
    uint64_t sampler = heap + 0x300, builder = heap + 0x400, tex = heap + 0x500, view = heap + 0x600;
    c->sp = heap + 0x100000;
    static rl_fn const fns[] = { sampler_loader, sampler_init };
    uint64_t addrs[] = { t_code(0), t_code(4) };
    t_guest_fns(addrs, fns, 2);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    CHECK(proc(c, heap, "nvnSamplerInitialize") != 0);
    uint64_t reg = proc(c, heap, "nvnSamplerPoolRegisterSampler");
    CHECK_EQ(reg, rl_nvn_proc("nvnSamplerPoolRegisterSampler"));
    CHECK(reg != 0);
    uint8_t *mem = t_mem(), expected[128], got[128];
    memset(expected, 0x73, sizeof expected);
    memcpy(mem + builder, expected, sizeof expected);
    uint64_t ok = 0;
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerInitialize", (uint64_t[]){ sampler, builder }, 2, &ok), RL_OK);
    CHECK(ok);
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1 };
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_texset_select_pools(texture_pool, sampler_pool);
    uint8_t view_bytes[16] = { 1, 2, 3, 4 };
    memcpy(mem + view, view_bytes, sizeof view_bytes);
    registration_gate gate = REGISTRATION_GATE;
    registration_gate_start(&gate, 2000);
    nvn_async_drain();
    nvn_rt_ahead_force(1);
    nvn_reg_queued_force(1);
    bool held = nvn_async_post_at("nvnQueueSubmitCommands", hold_registration_worker, &gate);
    c->x[0] = sampler_pool;
    c->x[1] = 701;
    c->x[2] = sampler;
    c->x[30] = RET;
    uint64_t sret = rl_lookup(c, reg)(c, mem);
    unsigned sampler_pending = nvn_async_pending();
    c->x[0] = texture_pool;
    c->x[2] = tex;
    c->x[3] = view;
    uint64_t tret = nvnh_nvnTexturePoolRegisterImage(c, mem);
    unsigned pending = nvn_async_pending();
    bool premature = nvn_sampler_registered(701, got);
    memset(mem + builder, 0, sizeof expected);
    memset(mem + view, 0, sizeof view_bytes);
    /* Remove the object while the consumer is held, to exclude a later lookup by address. */
    nvn_obj_free(nvn_obj_get(sampler, NVN_SAMPLER));
    release_registration_worker(&gate);
    registration_gate_finish(&gate);
    nvn_reg_queued_force(-1);
    nvn_rt_ahead_force(-1);
    CHECK(held);
    CHECK_EQ(sampler_pending, 2u);
    CHECK_EQ(gate.status, 0);
    CHECK_EQ(sret, RET);
    CHECK_EQ(tret, RET);
    CHECK_EQ(pending, 3u);
    CHECK(!premature);
    CHECK(nvn_sampler_registered(701, got));
    CHECK(!memcmp(expected, got, sizeof expected));
    CHECK_EQ(nvn_sampler_address(701), sampler);
    bool have_view = false, image = false;
    CHECK_EQ(nvn_tex_registered(701, got, &have_view, &image), tex);
    CHECK(have_view && image);
    CHECK(!memcmp(view_bytes, got, sizeof view_bytes));
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0);
    rl_nvn_set_driver(NULL);
}

typedef struct reg_observation {
    uint64_t address;
    uint8_t view[16];
    bool has_view, image;
} reg_observation;

static void observe_registered_slot(void *arg)
{
    reg_observation *seen = arg;
    seen->address = nvn_tex_registered(702, seen->view, &seen->has_view, &seen->image);
}

TEST(nvn_queued_pool_slot_overwrite_is_ordered_between_replay_observers)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, old = heap + 0x200, next = heap + 0x300;
    uint64_t view = heap + 0x400;
    uint8_t *mem = t_mem();
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1 };
    CHECK(nvn_texture_record(old, &d, NULL));
    CHECK(nvn_texture_record(next, &d, NULL));
    nvn_texset_select_pools(pool, 0);
    c->x[0] = pool;
    c->x[1] = 702;
    c->x[2] = old;
    c->x[3] = 0;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnTexturePoolRegisterTexture(c, mem), RET);
    const uint8_t bytes[16] = { 0xaa, 0x55 };
    memcpy(mem + view, bytes, sizeof bytes);
    registration_gate gate = REGISTRATION_GATE;
    reg_observation before = { 0 }, after = { 0 };
    registration_gate_start(&gate, 2000);
    nvn_async_drain();
    nvn_rt_ahead_force(1);
    nvn_reg_queued_force(1);
    bool held = nvn_async_post_at("nvnQueueSubmitCommands", hold_registration_worker, &gate);
    bool b = nvn_async_post_at("nvnQueueSubmitCommands", observe_registered_slot, &before);
    c->x[2] = next;
    c->x[3] = view;
    uint64_t ret = nvnh_nvnTexturePoolRegisterImage(c, mem);
    bool a = nvn_async_post_at("nvnQueueSubmitCommands", observe_registered_slot, &after);
    release_registration_worker(&gate);
    registration_gate_finish(&gate);
    nvn_reg_queued_force(-1);
    nvn_rt_ahead_force(-1);
    CHECK(held && b && a);
    CHECK_EQ(gate.status, 0);
    CHECK_EQ(ret, RET);
    CHECK_EQ(before.address, old);
    CHECK(!before.has_view && !before.image);
    CHECK_EQ(after.address, next);
    CHECK(after.has_view && after.image);
    CHECK(!memcmp(after.view, bytes, sizeof bytes));
}

typedef struct drain_observation {
    reg_observation slot;
    bool saw_drain;
} drain_observation;

static void observe_slot_when_registration_drains(void *arg)
{
    drain_observation *seen = arg;
    seen->saw_drain = nvn_async_await_drain_for_test(2000);
    observe_registered_slot(&seen->slot);
}

TEST(nvn_synchronous_registration_drains_before_publishing_the_slot)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, old = heap + 0x200, next = heap + 0x300;
    uint8_t *mem = t_mem();
    nvn_tex_desc d = { .target = 1, .format = 37, .width = 64, .height = 64, .depth = 1, .levels = 1 };
    CHECK(nvn_texture_record(old, &d, NULL));
    CHECK(nvn_texture_record(next, &d, NULL));
    nvn_texset_select_pools(pool, 0);
    c->x[0] = pool;
    c->x[1] = 702;
    c->x[2] = old;
    c->x[3] = 0;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnTexturePoolRegisterTexture(c, mem), RET);

    drain_observation before = { 0 };
    reg_observation after = { 0 };
    alarm(10);
    nvn_async_drain();
    nvn_rt_ahead_force(1);
    nvn_reg_queued_force(0);
    bool observed = nvn_async_post_at("nvnQueueSubmitCommands", observe_slot_when_registration_drains, &before);
    uint64_t posted = nvn_async_posted();
    c->x[2] = next;
    uint64_t ret = nvnh_nvnTexturePoolRegisterImage(c, mem);
    unsigned pending = nvn_async_pending();
    nvn_async_drain();
    alarm(0);
    observe_registered_slot(&after);
    nvn_reg_queued_force(-1);
    nvn_rt_ahead_force(-1);

    CHECK(observed && before.saw_drain);
    CHECK_EQ(ret, RET);
    CHECK_EQ(nvn_async_posted(), posted);
    CHECK_EQ(pending, 0u);
    CHECK_EQ(before.slot.address, old);
    CHECK(!before.slot.image);
    CHECK_EQ(after.address, next);
    CHECK(after.image);
}

typedef struct sampler_drain_observation {
    uint64_t address;
    uint8_t bytes[128];
    bool saw_drain, registered;
} sampler_drain_observation;

static void observe_sampler_when_registration_drains(void *arg)
{
    sampler_drain_observation *seen = arg;
    seen->saw_drain = nvn_async_await_drain_for_test(2000);
    seen->registered = nvn_sampler_registered(703, seen->bytes);
    seen->address = nvn_sampler_address(703);
}

TEST(nvn_synchronous_sampler_registration_drains_before_publishing_the_slot)
{
    rl_ctx *c = t_boot(NULL);
    static const struct rl_nvn_driver nvn1 = { .generation = 1, .api_major = 55, .api_minor = 15, .sdk = "16.2.0" };
    rl_nvn_set_driver(&nvn1);
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100, builder = heap + 0x200;
    uint64_t old = heap + 0x300, next = heap + 0x400;
    c->sp = heap + 0x100000;
    static rl_fn const fns[] = { sampler_loader, sampler_init };
    uint64_t addrs[] = { t_code(0), t_code(4) };
    t_guest_fns(addrs, fns, 2);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    nvn_texset_select_pools(0, pool);

    const char *name = "nvnSamplerPoolRegisterSampler";
    const unsigned id = 703;
    uint8_t *mem = t_mem(), old_bytes[128], new_bytes[128], got[128];
    memset(old_bytes, 0x23, sizeof old_bytes);
    memset(new_bytes, 0x67, sizeof new_bytes);
    uint64_t ok = 0;
    memcpy(mem + builder, old_bytes, sizeof old_bytes);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerInitialize", (uint64_t[]){ old, builder }, 2, &ok), RL_OK);
    CHECK(ok);
    memcpy(mem + builder, new_bytes, sizeof new_bytes);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnSamplerInitialize", (uint64_t[]){ next, builder }, 2, &ok), RL_OK);
    CHECK(ok);
    CHECK_EQ(nvn_proc_call(c, mem, name, (uint64_t[]){ pool, id, old }, 3, NULL), RL_OK);

    sampler_drain_observation before = { 0 };
    alarm(10);
    nvn_async_drain();
    nvn_rt_ahead_force(1);
    nvn_reg_queued_force(0);
    bool observed = nvn_async_post_at("nvnQueueSubmitCommands", observe_sampler_when_registration_drains, &before);
    uint64_t posted = nvn_async_posted();
    int rc = nvn_proc_call(c, mem, name, (uint64_t[]){ pool, id, next }, 3, NULL);
    unsigned pending = nvn_async_pending();
    bool registered = nvn_sampler_registered(id, got);
    uint64_t address = nvn_sampler_address(id);
    nvn_async_drain(); /* Join the observer even on a regression before checking its stack result. */
    alarm(0);
    nvn_reg_queued_force(-1);
    nvn_rt_ahead_force(-1);
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0);
    rl_nvn_set_driver(NULL);

    CHECK_EQ(rc, RL_OK);
    CHECK_EQ(pending, 0u);
    CHECK_EQ(nvn_async_posted(), posted);
    CHECK(observed && before.saw_drain && before.registered);
    CHECK_EQ(before.address, old);
    CHECK(!memcmp(before.bytes, old_bytes, sizeof old_bytes));
    CHECK(registered);
    CHECK_EQ(address, next);
    CHECK(!memcmp(got, new_bytes, sizeof new_bytes));
}

static _Atomic uint32_t registration_exit_code;

static void note_registration_exit(uint32_t code)
{
    atomic_store(&registration_exit_code, code);
}

TEST(nvn_queued_sampler_allocation_failure_stops_the_guest)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), pool = heap + 0x100;
    uint8_t *mem = t_mem();
    c->x[0] = pool;
    c->x[1] = 2048;
    c->x[2] = 0;
    c->x[30] = RET;

    nvn_sampler_grow_fail_force(true);
    nvn_reg_queued_force(0);
    CHECK_EQ(nvnh_nvnSamplerPoolRegisterSampler(c, mem), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    uint32_t synchronous_exit_code = c->pend.code;
    CHECK_EQ(synchronous_exit_code, RL_EXIT_SOFTWARE);
    struct rl_thread *origin = mmap(NULL, sizeof *origin, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK(origin != MAP_FAILED);
    origin->host_tid = 42;
    rl_ctx caller = { .x = { pool, 2048, [30] = RET }, .thread = origin };

    registration_gate gate = REGISTRATION_GATE;
    registration_gate_start(&gate, 2000);
    nvn_rt_ahead_force(1);
    nvn_reg_queued_force(1);
    atomic_store(&registration_exit_code, 0);
    rl_set_exit_hook(note_registration_exit);
    bool held = nvn_async_post_at("nvnQueueSubmitCommands", hold_registration_worker, &gate);
    uint64_t ret = nvnh_nvnSamplerPoolRegisterSampler(&caller, mem);
    unsigned pending = nvn_async_pending();
    uint32_t early_exit_code = atomic_load(&registration_exit_code);
    /* The caller's thread record may be destroyed before the queued job runs. */
    int protected = mprotect(origin, sizeof *origin, PROT_NONE);
    release_registration_worker(&gate);
    registration_gate_finish(&gate);
    int unmapped = munmap(origin, sizeof *origin);
    rl_set_exit_hook(NULL);
    nvn_sampler_grow_fail_force(false);
    nvn_reg_queued_force(-1);
    nvn_rt_ahead_force(-1);

    CHECK(held);
    CHECK_EQ(gate.status, 0);
    CHECK_EQ(ret, RET);
    CHECK_EQ(pending, 2u);
    CHECK_EQ(early_exit_code, 0u);
    CHECK_EQ(protected, 0);
    CHECK_EQ(unmapped, 0);
    CHECK_EQ(atomic_load(&registration_exit_code), synchronous_exit_code);
    CHECK_EQ(caller.pend.kind, 0u);
}

/** A test driver with its own opaque builder. Return a token for the exact input bytes, not a guessed ZCull formula. */
static uint64_t zcull_size(rl_ctx *c, uint8_t *mem)
{
    uint64_t b = c->x[0], token = 0;
    for (unsigned i = 0; i < NVN_TEXTURE_BUILDER_BYTES; i++)
        token = token * 31 + mem[b + i];
    c->x[0] = rl_ld32(mem, b + 8) == 37 ? 0 : token;
    return c->x[30];
}

static uint64_t zcull_loader(rl_ctx *c, uint8_t *mem)
{
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = !strcmp(name, "nvnTextureBuilderGetZCullStorageSize") ? t_code(1)
              : !strcmp(name, "nvnTextureGetZCullStorageSize") ? t_code(2)
              : !strcmp(name, "nvnDeviceBuilderGetFlags") ? t_code(3) : 0;
    return c->x[30];
}

static uint64_t zcull_lib_open(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 1;
    return c->x[30];
}

static uint64_t zcull_device_open(rl_ctx *c, uint8_t *mem)
{
    rl_st64(mem, c->x[3], 2);
    c->x[0] = 0;
    return c->x[30];
}

TEST(nvn_zcull_texture_size_uses_the_builder_at_initialization)
{
    static const struct rl_nvn_layout layout = { .flags = 0, .gpu_device = 8 };
    static const struct rl_nvn_driver driver = { .generation = 1, .layout = &layout };
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), dev = heap + 0x100, b = heap + 0x200, tex = heap + 0x400;
    uint64_t sp = heap + 0x100000, code_free = 0x9000000ull;
    c->sp = sp;
    rl_nvn_set_driver(&driver);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t addrs[] = { t_code(0), t_code(1), t_code(2), t_code(3), t_code(4) };
    rl_fn const fns[] = { zcull_loader, zcull_size, zcull_size, zcull_lib_open, zcull_device_open };
    t_guest_fns(addrs, fns, 5);
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    h->defined(h->user, "NvRmGpuLibOpen", t_code(3));
    h->defined(h->user, "NvRmGpuDeviceOpen", t_code(4));
    uint64_t args[] = { dev, b }, ok = 0;
    CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnDeviceInitialize", args, 2, &ok), RL_OK);
    CHECK_EQ(ok, 1);
    const char *name = "nvnTextureGetZCullStorageSize";
    uint64_t getter = proc(c, heap, name);
    CHECK(getter && getter != t_code(2));
    CHECK_EQ(getter, rl_nvn_proc(name));
    static const uint32_t cases[][5] = { /* format, width, height, levels, samples */
        { 50, 17, 9, 3, 0 }, { 52, 641, 479, 1, 4 }, { 54, 127, 33, 1, 2 }, { 37, 63, 65, 2, 0 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const uint32_t *v = cases[i];
        nvn_tex_desc d = { .target = v[4] ? 5 : 1, .format = v[0], .width = v[1], .height = v[2],
                           .depth = 1, .levels = v[3], .samples = v[4] };
        CHECK(nvn_tex_layout(&d));
        memset(t_mem() + b, 0, NVN_TEXTURE_BUILDER_BYTES);
        rl_st64(t_mem(), b, dev);
        memcpy(t_mem() + b + 8, v, sizeof cases[i]);
        uint64_t expected = 0, got = 0;
        CHECK_EQ(nvn_proc_call(c, t_mem(), "nvnTextureBuilderGetZCullStorageSize", &b, 1, &expected), RL_OK);
        CHECK(expected != d.size);
        CHECK(nvn_texture_record(tex, &d, t_mem() + b));
        memset(t_mem() + b, 0xa5, NVN_TEXTURE_BUILDER_BYTES);
        CHECK_EQ(nvn_guest_call(c, t_mem(), getter, &tex, 1, &got), RL_OK);
        CHECK_EQ(got, expected);
        CHECK_EQ(c->sp, sp);
    }
    /* NVN2's driver fills the texture, not the saved builder. An import must agree with GetProcAddress. */
    rl_nvn_set_driver(NULL);
    CHECK_EQ(proc(c, heap, name), t_code(2));
    nvn_tex_desc d = { .format = 52, .width = 17, .height = 9, .depth = 1, .levels = 1, .target = 1 };
    CHECK(nvn_texture_record(tex, &d, NULL));
    memset(t_mem() + tex, 0x5a, NVN_TEXTURE_BUILDER_BYTES);
    uint64_t expected = 0, got = 0;
    CHECK_EQ(nvn_guest_call(c, t_mem(), t_code(2), &tex, 1, &expected), RL_OK);
    CHECK_EQ(nvn_guest_call(c, t_mem(), h->import(h->user, name), &tex, 1, &got), RL_OK);
    CHECK_EQ(got, expected);
}
static unsigned reports;
static void check_report(rl_ctx *c, uint8_t *mem)
{
    CHECK(rl_thread_current()->ctx == c);
    CHECK_EQ(c->x[0], 0);
    CHECK_EQ(c->x[1], 0);
    CHECK(c->x[2] != 0);
    CHECK_EQ(c->x[3], 0);
    CHECK(strstr((char *)mem + c->x[4], "EndRecording") != NULL);
    CHECK_EQ(c->x[5], 0x123456789ull);
    reports++;
}

static uint64_t debug_report(rl_ctx *c, uint8_t *mem)
{
    check_report(c, mem);
    return c->x[30];
}

TEST(nvn_debug_callback_runs_on_guest_until_removed)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t dev = t_heap(c, 0x200000), cb = dev + 0x400, fn = t_code(0);
    c->sp = dev + 0x100000;
    rl_fn report = debug_report;
    t_guest_fns(&fn, &report, 1);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    uint64_t install = proc(c, dev, "nvnDeviceInstallDebugCallback");
    uint64_t args[] = { dev, fn, 0x123456789ull, 1 };
    c->x[0] = cb;
    c->x[1] = dev;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnCommandBufferInitialize(c, t_mem()), RET);
    for (unsigned i = 0; i < 2; i++) {
        CHECK_EQ(nvn_guest_call(c, t_mem(), install, args, 4, NULL), RL_OK);
        c->x[0] = cb;
        CHECK_EQ(nvnh_nvnCommandBufferEndRecording(c, t_mem()), RET);
        CHECK_EQ(c->sp, dev + 0x100000);
        CHECK_EQ(reports, 1);
        args[3] = 0;
    }
}

/* ---- The getter memo is shared by every thread that replays: an answer one thread got is a hit on another. ---- */

static unsigned getter_calls;

/** @brief A stand-in for the driver's nvnBlendStateGetBlendTarget: the first state byte plus 7. */
static uint64_t fake_blend_target(rl_ctx *c, uint8_t *mem)
{
    __atomic_fetch_add(&getter_calls, 1, __ATOMIC_RELAXED);
    c->x[0] = mem[c->x[0]] + 7u;
    return c->x[30];
}

static uint64_t getter_loader(rl_ctx *c, uint8_t *mem)
{
    c->x[0] = !strcmp((const char *)(mem + c->x[0]), "nvnBlendStateGetBlendTarget") ? t_code(9) : 0;
    return c->x[30];
}

typedef struct {
    rl_ctx c;
    uint8_t blob[8];
    uint64_t ret;
    int rc;
} getter_job;

static void *getter_thread(void *arg)
{
    getter_job *j = arg;
    replay r = { .c = &j->c, .mem = t_mem() };
    j->rc = nvn_vk_getter(&r, "nvnBlendStateGetBlendTarget", j->blob, sizeof j->blob, NULL, 0, 0, NULL, &j->ret);
    return NULL;
}

TEST(nvn_a_getter_answer_one_thread_got_is_a_hit_on_another)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    static rl_fn const fns[2] = { getter_loader, fake_blend_target };
    uint64_t addrs[2] = { t_code(8), t_code(9) };
    t_guest_fns(addrs, fns, 2);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(8));
    static getter_job j[2];
    for (int i = 0; i < 2; i++) {
        j[i].c = *c;
        j[i].c.sp = heap + 0x100000u * (uint64_t)(i + 1);
        memcpy(j[i].blob, "\x21\x02\x03\x04\x05\x06\x07\x08", 8);
    }
    __atomic_store_n(&getter_calls, 0, __ATOMIC_RELAXED);
    for (int i = 0; i < 2; i++) {
        pthread_t th;
        CHECK_EQ(pthread_create(&th, NULL, getter_thread, &j[i]), 0);
        pthread_join(th, NULL);
        CHECK_EQ(j[i].rc, RL_OK);
        CHECK_EQ(j[i].ret, 0x21u + 7u);
    }
    /* the second thread's call was answered from the first's: the driver ran once */
    CHECK_EQ(__atomic_load_n(&getter_calls, __ATOMIC_RELAXED), 1u);
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0);
}

typedef struct {
    getter_job j;
    int bad;
} race_job;

/** @brief 400 getter calls over 13 different state bytes; bad counts answers that are not the byte plus 7. */
static void *race_thread(void *arg)
{
    race_job *rj = arg;
    replay r = { .c = &rj->j.c, .mem = t_mem() };
    for (unsigned i = 0; i < 400; i++) {
        uint8_t blob[8] = { (uint8_t)(i % 13u + 40u), 0, 0, 0, 0, 0, 0, (uint8_t)(i % 13u) };
        uint64_t ret = 0;
        if (nvn_vk_getter(&r, "nvnBlendStateGetBlendTarget", blob, sizeof blob, NULL, 0, 0, NULL, &ret) != RL_OK ||
            ret != blob[0] + 7u)
            rj->bad++;
    }
    return NULL;
}

/** Four threads asking the same getters at once get the driver's answer every time (the memo is shared). */
TEST(nvn_the_shared_getter_memo_answers_right_under_four_threads)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x800000);
    static rl_fn const fns[2] = { getter_loader, fake_blend_target };
    uint64_t addrs[2] = { t_code(8), t_code(9) };
    t_guest_fns(addrs, fns, 2);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(8));
    static race_job rj[4];
    pthread_t th[4];
    __atomic_store_n(&getter_calls, 0, __ATOMIC_RELAXED);
    for (int i = 0; i < 4; i++) {
        memset(&rj[i], 0, sizeof rj[i]);
        rj[i].j.c = *c;
        rj[i].j.c.sp = heap + 0x100000u * (uint64_t)(i + 1);
        CHECK_EQ(pthread_create(&th[i], NULL, race_thread, &rj[i]), 0);
    }
    for (int i = 0; i < 4; i++) {
        pthread_join(th[i], NULL);
        CHECK_EQ(rj[i].bad, 0);
    }
    /* far fewer driver calls than the 1600 asked: the threads answered each other */
    CHECK(__atomic_load_n(&getter_calls, __ATOMIC_RELAXED) < 400u);
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0);
}

/* ---- Guest stacks of the threads that prepare replay ranges: reserved where the game never allocates. ---- */

/**
 * @brief The guest map the game can see: heap size and every region svcQueryMemory reports (MemoryInfo, written to
 * info in guest memory: base, size, state, attribute, permission).
 */
static uint64_t game_view(uint64_t info, uint64_t from, uint64_t to)
{
    uint8_t *mem = t_mem();
    uint64_t h = 0xcbf29ce484222325ull ^ hos.heap_size;
    for (uint64_t a = from; a < to;) {
        uint32_t page = 0;
        if (hos_query_memory(info, a, &page) != KR_SUCCESS)
            break;
        uint64_t base = rl_ld64(mem, info), size = rl_ld64(mem, info + 8);
        if (!size)
            break;
        h = (h ^ base ^ size * 31 ^ rl_ld32(mem, info + 16) * 131ull ^ rl_ld32(mem, info + 20) * 7ull ^
             rl_ld32(mem, info + 24)) *
            0x100000001b3ull;
        a = base + size;
    }
    return h;
}

TEST(nvn_replay_worker_stacks_leave_the_games_memory_as_it_is)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    uint32_t n = nvn_par_stacks();
    CHECK(n >= 1);
    uint64_t lo, hi;
    nvn_par_stack_block(&lo, &hi);
    /* the block is at the code region's top, past what the hooks placed (code_free did not move for it), and outside
     * the heap */
    CHECK(lo >= code_free && hi <= hos.lay.code_end);
    CHECK(hi <= hos.lay.heap_start || lo >= hos.lay.heap_end);
    uint64_t info = heap + 0x1000;
    uint64_t view0 = game_view(info, hos.lay.as_start, hos.lay.as_end);
    uint64_t heap0 = hos.heap_size;
    /* 4 worker contexts (or as many as the host has stacks for): distinct stacks, all inside the block */
    static rl_ctx w[4];
    uint32_t made = n < 4 ? n : 4;
    for (uint32_t i = 0; i < made; i++) {
        CHECK(nvn_par_ctx_init(&w[i], c, i));
        CHECK(w[i].sp > lo && w[i].sp <= hi);
        for (uint32_t k = 0; k < i; k++)
            CHECK(w[i].sp - w[k].sp >= 4 * HOS_PAGE || w[k].sp - w[i].sp >= 4 * HOS_PAGE);
    }
    CHECK(!nvn_par_ctx_init(&w[0], c, n));
    /* making them changed nothing the game sees */
    CHECK_EQ(hos.heap_size, heap0);
    CHECK_EQ(game_view(info, hos.lay.as_start, hos.lay.as_end), view0);
    /* and a stack's bytes are writable guest memory below its top */
    if (made) {
        uint8_t *mem = t_mem();
        memset(mem + w[0].sp - 512, 0x5a, 512);
        CHECK_EQ(mem[w[0].sp - 1], 0x5au);
    }
}

/* ---- A getter miss is always replayed on the owner, even with a private guest stack. ---- */

typedef struct {
    rl_ctx c;
    nvn_rctx *rc;
    uint8_t blob[8];
    uint64_t ret;
    int rc_call;
    const char *why;
} worker_getter;

static void *worker_getter_thread(void *arg)
{
    worker_getter *w = arg;
    nvn_vk_rctx_use(w->rc);
    replay r = { .c = &w->c, .mem = t_mem() };
    w->rc_call = nvn_vk_getter(&r, "nvnBlendStateGetBlendTarget", w->blob, sizeof w->blob, NULL, 0, 0, NULL, &w->ret);
    nvn_vk_rctx_use(NULL);
    nvn_vk_rctx_failed(w->rc, &w->why);
    return NULL;
}

TEST(nvn_a_getter_missed_on_a_range_worker_defers_to_the_owner_even_with_a_known_address)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000);
    c->sp = heap + 0x200000;
    static rl_fn const fns[2] = { getter_loader, fake_blend_target };
    uint64_t addrs[2] = { t_code(8), t_code(9) };
    t_guest_fns(addrs, fns, 2);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(h->start(h->user, &code_free), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(8));
    static worker_getter w;
    memset(&w, 0, sizeof w);
    CHECK(nvn_par_ctx_init(&w.c, c, 0));
    w.rc = nvn_vk_rctx_new();
    CHECK(w.rc != NULL);
    nvn_vk_rctx_copy(w.rc, NULL);
    uint8_t *mem = t_mem();
    /* the driver's address is not known yet: the worker leaves the range to the replay thread */
    memcpy(w.blob, "\x31\x00\x00\x00\x00\x00\x00\x01", 8);
    __atomic_store_n(&getter_calls, 0, __ATOMIC_RELAXED);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, worker_getter_thread, &w), 0);
    pthread_join(th, NULL);
    CHECK(w.rc_call != RL_OK);
    CHECK(w.why != NULL);
    CHECK_EQ(__atomic_load_n(&getter_calls, __ATOMIC_RELAXED), 0u);
    /* the replay thread asks once (another blob): the address is known now */
    replay r = { .c = c, .mem = mem };
    uint8_t other[8] = { 0x10, 0, 0, 0, 0, 0, 0, 2 };
    uint64_t ret = 0;
    CHECK_EQ(nvn_vk_getter(&r, "nvnBlendStateGetBlendTarget", other, 8, NULL, 0, 0, NULL, &ret), RL_OK);
    CHECK_EQ(ret, 0x17u);
    uint64_t main_sp = c->sp;
    memset(mem + main_sp - 512, 0xee, 512);
    memset(mem + ((w.c.sp - 512) & ~15ull), 0xab, 512);
    nvn_vk_rctx_copy(w.rc, NULL);
    __atomic_store_n(&getter_calls, 0, __ATOMIC_RELAXED);
    CHECK_EQ(pthread_create(&th, NULL, worker_getter_thread, &w), 0);
    pthread_join(th, NULL);
    /* Even a known driver address is guest code and cannot be speculated.
     * Neither stack may change; replay on the owner returns the serial value. */
    CHECK_EQ(w.rc_call, RL_PENDING);
    CHECK(w.why && !strcmp(w.why, "driver getter on a range worker"));
    CHECK_EQ(__atomic_load_n(&getter_calls, __ATOMIC_RELAXED), 0u);
    for (unsigned i = 0; i < 512; i++) {
        CHECK_EQ(mem[((w.c.sp - 512) & ~15ull) + i], 0xabu);
        CHECK_EQ(mem[main_sp - 512 + i], 0xeeu);
    }
    CHECK_EQ(c->sp, main_sp);
    CHECK_EQ(nvn_vk_getter(&r, "nvnBlendStateGetBlendTarget", w.blob, 8, NULL, 0, 0, NULL, &ret), RL_OK);
    CHECK_EQ(ret, 0x31u + 7u);
    CHECK_EQ(__atomic_load_n(&getter_calls, __ATOMIC_RELAXED), 1u);
    nvn_vk_rctx_free(w.rc);
    h->defined(h->user, "nvnBootstrapLoaderInternal", 0);
}
