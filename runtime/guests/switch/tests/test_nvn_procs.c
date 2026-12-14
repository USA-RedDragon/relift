/**
 * @file test_nvn_procs.c
 * @brief nvnDeviceGetProcAddress for names relift does not implement: the game's driver loader decides between NULL
 * (a name no NVN driver has) and a slot that stops when called (a name the driver has and relift does not serve).
 */
#include "nvn/nvn.h"
#include "nvn/nvn_priv.h"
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
