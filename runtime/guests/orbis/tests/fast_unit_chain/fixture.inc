/** @file fixture.inc
 * @brief Private one-wave chain included after test_orbis.c in the authored gate. */
#include "../../unchanged.h"
#include "chain.h"
#include "../../fast_unit_resources.h"
#include "chain.inc"
#include "fragments.inc"

void orbis_ci_test_device(const rlvk_dev *device);
rlvk_result __real_rl_vkdev_read_begin(const rlvk_dev *device, const rlvk_buf *buf);
rlvk_result __wrap_rl_vkdev_read_begin(const rlvk_dev *device, const rlvk_buf *buf);

enum { CH_SIDE = 16, CH_PIXELS = CH_SIDE * CH_SIDE };
enum chain_control { EXACT, STALE, ORDER, COUNT, TAIL, LATE };
static const uint64_t chain_addr = UINT64_C(0x200010000);
static struct {
    const rlvk_dev *real;
    rlvk_dev proxy;
    VkPhysicalDeviceProperties props;
    uint64_t io;
    uint8_t guest[RL_ORBIS_PAGE], kernel[RL_ORBIS_PAGE];
    uint32_t n, waits, reads, calls, injections;
    enum chain_control mode;
    bool bad;
} ch;

static rlvk_result RLVK_CALL chain_wait(rlvk_handle dev, uint32_t n, const rlvk_handle *fences,
                                         uint32_t all, uint64_t timeout)
{
    rlvk_result rc = ch.real->checked_WaitForFences(dev, n, fences, all, timeout);
    if (!rc)
        ++ch.waits;
    return rc;
}

static void RLVK_CALL chain_dispatch(rlvk_handle cmd, uint32_t x, uint32_t y, uint32_t z)
{
    ++ch.calls;
    ch.bad |= x != 1 || y != 1 || z != 1;
    ch.real->vkCmdDispatch(cmd, x, y, z);
}

static void RLVK_CALL chain_fill(rlvk_handle cmd, rlvk_handle buffer, uint64_t offset, uint64_t bytes, uint32_t value)
{
    if (ch.mode == LATE && !offset && bytes == 36 * 4 && !value && ch.waits == 1) {
        ++ch.injections;
        ch.real->vkCmdFillBuffer(cmd, buffer, 0, 33 * 4, 0);
        ch.real->vkCmdFillBuffer(cmd, buffer, 33 * 4, 4, 1);
        ch.real->vkCmdFillBuffer(cmd, buffer, 34 * 4, 8, 0);
    } else
        ch.real->vkCmdFillBuffer(cmd, buffer, offset, bytes, value);
}

rlvk_result __wrap_rl_vkdev_read_begin(const rlvk_dev *device, const rlvk_buf *buf)
{
    rlvk_result rc = __real_rl_vkdev_read_begin(device, buf);
    if (rc || device != &ch.proxy)
        return rc;
    unsigned read = ++ch.reads;
    ch.bad |= ch.waits != (read <= 2 ? 1u : 2u);
    uint32_t *p = buf->map;
    unsigned base = ch.n <= 9 ? 910 : 914;
    if (read == 1 && buf->size == 4 * (16 + 640 * (3 + (ch.n < 9 ? 9 : ch.n)))) {
        if (ch.mode == STALE && ch.n < 9) {
            unsigned at = 16 + 640 * (3 + ch.n);
            ch.bad |= p[at] || p[at + 1];
            p[at + 1] = 1;
            ++ch.injections;
        } else if (ch.mode == COUNT) {
            ch.bad |= p[6] != 3;
            p[6] = 2;
            ++ch.injections;
        }
    } else if (read == 2 && buf->size == 4 * (base + 512 * ch.n)) {
        for (unsigned n = 0; n < ch.n; ++n) {
            for (unsigned vertex = 0; vertex < 3; ++vertex) {
                for (unsigned channel = 0; channel < 4; ++channel) {
                    float tag = (float)(256 * vertex + 4 * n + channel);
                    ch.bad |= memcmp(p + base + 512 * n + 4 * vertex + channel, &tag, sizeof tag) != 0;
                }
            }
        }
        uint32_t *last = p + base + 512 * (ch.n - 1);
        if (ch.mode == ORDER) {
            uint32_t temp[512];
            uint32_t *a = p + base + (ch.n >= 10 ? 8 * 512 : 0);
            uint32_t *b = ch.n >= 10 ? a + 512 : last;
            ch.bad |= !memcmp(a, b, sizeof temp);
            memcpy(temp, a, sizeof temp);
            memcpy(a, b, sizeof temp);
            memcpy(b, temp, sizeof temp);
            ++ch.injections;
        } else if (ch.mode == TAIL) {
            ch.bad |= last[511] != 0;
            last[511] = 1;
            ++ch.injections;
        }
    } else if (read <= 2)
        ch.bad = true;
    return rc;
}

static bool chain_unchanged(void)
{
    uint8_t page[RL_ORBIS_PAGE];
    return rl_orbis_agc_read(chain_addr, page, sizeof page) && !memcmp(page, ch.guest, sizeof page) &&
           rl_orbis_read(ch.io, page, sizeof page) && !memcmp(page, ch.kernel, sizeof page);
}

static void chain_case(const rl_fast_unit_pin *pin, rl_fast_words frag, unsigned n, bool flat)
{
    const rl_fast_candidate *c = &pin->candidate;
    const rl_fast_unit_match fixture = {
        .open = RL_FAST_UNIT_SEPARATE_OBSERVATIONS, .pin = pin, .variant = &c->variants[0],
        .snapshot = {
            .group = { .contract = RL_FAST_UNIT_GROUP_DRAW, .groups = 1, .waves = 1, .wave_size = 64,
                       .primitives = 1, .vertex_lane = { 0, 1, 2 }, .indices = { 0, 1, 2 },
                       .declared = { 3, 1 }, .reserved = { 3, 1 } },
            .launch = { .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES, .initiator = 2,
                        .stages = 0x82030, .ge_cntl = 0x601, .onchip = 0x400803, .subgroup = 1,
                        .max_output = 3, .max_vert_out = 3, .idx_format = 1, .pos_format = 4,
                        .out_config = 2 * (n - 1), .out_primitive = 2, .wave_size = 64,
                        .vertex_limit = 3, .primitive_limit = 1, .user_count = 9,
                        .user = { 7, 0, 3, 0, 0, 0, 0, 4096, 1 } },
        },
    };
    rl_fast_vector vectors[129] = { 0 };
    CHECK(c->row_count == 5 + 4 * n);
    for (unsigned i = 0; i < c->row_count; ++i) {
        vectors[i].row = c->rows[i];
        unsigned reg = c->rows[i].reg;
        CHECK(reg == (i < 4 ? i : i + 3));
        for (unsigned lane = 0; lane < 3; ++lane) {
            const uint32_t values[] = {
                lane == 1 ? 0x40400000 : 0xbf800000, lane == 2 ? 0x40400000 : 0xbf800000,
                0x3e800000, 0x3f800000, 1 << 10 | 2 << 20,
            };
            if (i < 5)
                vectors[i].value[lane] = values[i];
            else {
                float tag = (float)(256 * lane + reg - 8);
                memcpy(&vectors[i].value[lane], &tag, sizeof tag);
            }
        }
    }
    const rl_fast_wave wave = { .valid = 127, .row_count = c->row_count, .vectors = vectors };
    atomic_bool cancelled = false;
    const rl_fast_inputs in = { .count = 1, .cancelled = &cancelled, .span = { { chain_addr, 4 } } };
    unsigned written = (1u << n) - 1;
    rl_orbis_graphics ps = {
        .spv = frag.data, .spv_bytes = frag.count * 4, .stage = 1, .wave_size = 64, .rsrc1_mode = 0xc0000,
        .color_format = 9, .requirements = RL_ORBIS_PS_PERSP_PARAM0, .ps_input_addr = 2,
        .shader_mask = 15, .flat_params = flat ? written : 0,
    };
    rl_fast_pair_input raster = {
        .candidate = c, .variant = fixture.variant, .reader = c->reader, .fragment = frag,
        .complete = 1, .version = RL_FAST_PAIR_VERSION, .profile = RL_FAST_PS_AUTHORED, .pixel = &ps,
        .pixel_count = 1, .rsrc1 = 0xc0000, .input_addr = 2, .input_ena = 2, .input_count = n,
        .input_written = written, .topology = RL_ORBIS_PRIM_TRIANGLES, .samples = 1, .sample_mask = 1,
        .colors = 1, .color_format = 9, .target_mask = 15, .shader_mask = 15, .unorm8 = 1,
        .width = CH_SIDE, .height = CH_SIDE, .max_outputs = ch.props.limits.maxVertexOutputComponents,
        .max_inputs = ch.props.limits.maxFragmentInputComponents, .private_abi = 1, .fragment_atomics = 1,
        .int64 = 1, .raster = { .viewport_enabled = true, .w0_format = true, .dx_clip = true,
                                .width = CH_SIDE, .height = CH_SIDE, .max_depth = 1, .right = CH_SIDE, .bottom = CH_SIDE },
    };
    for (unsigned i = 0; i < n; ++i) {
        raster.controls[i] = i | (flat ? 1024 : 0);
        ps.param_channels[i / 8] |= 15u << (4 * (i % 8));
    }
    uint32_t seed[CH_PIXELS], saved[CH_PIXELS];
    for (unsigned i = 0; i < CH_PIXELS; ++i)
        seed[i] = saved[i] = 0x76453200u + i;
    const rl_fast_target target = { (const uint8_t *)seed, sizeof seed, true, true };
    const char *kind = flat ? "flat" : "smooth";
    const char *expected[] = { NULL, "FAST unit stale plane", "FAST unit parameter value", "FAST unit count",
                              "FAST unit stray parameter", "FAST fragment fault" };
    ch.n = n;
    ch.calls = 0;
    for (unsigned m = 0; m < 2; ++m) {
        rl_fast_unit_pin short_pin = *pin;
        rl_fast_candidate *short_c = &short_pin.candidate;
        if (m)
            --short_c->scratch_words;
        else
            --short_c->publication_words;
        rl_fast_bindings sizes;
        const char *why = rl_fast_unit_sizes(&short_pin, &short_c->variants[0], &in, &sizes);
        CHECK(why && !strcmp(why, m ? "FAST scratch size" : "FAST publication size"));
        CHECK(!sizes.count && !ch.calls && chain_unchanged() && !memcmp(seed, saved, sizeof seed));
        fprintf(stderr, "CHAIN SHORT %u %s: %s\n", n, kind, why);
    }
    for (unsigned mode = EXACT; mode <= LATE; ++mode) {
        if (mode == STALE && n >= 9)
            continue;
        ch.mode = mode;
        ch.calls = ch.waits = ch.reads = ch.injections = 0;
        chain_receipt result = { 0 };
        rl_fast_pixels pixels = { 0 };
        const char *why = chain_pair(&fixture, &raster, &result.pair);
        if (!why)
            why = chain_run(&fixture, &wave, &in, &result);
        if (!why)
            why = chain_consume(&result, &in, &target, &pixels);
        fprintf(stderr, "CHAIN %u %s %u: %s\n", n, kind, mode, why ? why : "accepted");
        CHECK(chain_unchanged() && !memcmp(saved, seed, sizeof seed));
        CHECK(!ch.bad && ch.calls == 1 && ch.injections == (mode != EXACT));
        CHECK(!result.geometry.buffer.buffer && !result.token.data);
        if (mode != EXACT) {
            bool refused = why && !strcmp(why, expected[mode]) && !pixels.pixels && !pixels.bytes;
            CHECK(refused);
            CHECK_EQ(ch.waits, mode == LATE ? 2 : 1);
            CHECK_EQ(ch.reads, mode == LATE ? 3 : mode == STALE || mode == COUNT ? 1 : 2);
        } else {
            bool accepted = !why && ch.waits == 2 && ch.reads == 4 && pixels.pixels && pixels.bytes == sizeof seed;
            CHECK(accepted);
            for (unsigned i = 0; i < CH_PIXELS; ++i) {
                unsigned x = i % CH_SIDE, y = i / CH_SIDE;
                unsigned numerator = 255 * (2 * x + 1 + 2 * (2 * y + 1));
                unsigned red = flat ? 0 : (numerator + 4 * CH_SIDE) / (8 * CH_SIDE);
                uint32_t actual;
                memcpy(&actual, pixels.pixels + 4 * i, sizeof actual);
                CHECK_EQ(actual, 0xff00ff00u | red);
            }
            free(pixels.pixels);
            pixels = (rl_fast_pixels){ 0 };
        }
        if (mode == EXACT || mode == LATE) {
            unsigned reads = ch.reads;
            why = chain_consume(&result, &in, &target, &pixels);
            CHECK(why && !strcmp(why, "chain consumed") && !pixels.pixels && !pixels.bytes);
            CHECK(ch.calls == 1 && ch.waits == 2 && ch.reads == reads);
            CHECK(chain_unchanged() && !memcmp(saved, seed, sizeof seed));
        }
    }
    fprintf(stderr, "CHAIN PASS %u %s %u pixels\n", n, kind, CH_PIXELS);
}

static void chain_test(const rl_fast_unit_pin *pin, rl_fast_words frag, unsigned n, bool flat)
{
    CHECK(rl_orbis_draw_require() && rl_orbis_compute_require());
    g_c = boot_profile(NULL, true);
    CHECK(g_c);
    ch.io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(ch.io && !rl_orbis_direct_allocate(65536, 131072, 65536, 65536, 12, ch.io));
    CHECK(rl_orbis_write(ch.io, &chain_addr, sizeof chain_addr));
    CHECK(!rl_orbis_direct_map2_inferred(ch.io, RL_ORBIS_PAGE, RL_ORBIS_PROT_GPU_READ,
                                         RL_ORBIS_MAP_FIXED, 65536, RL_ORBIS_PAGE));
    rl_orbis_versions_enable(true);
    uint64_t alias = chain_addr + 4 * RL_ORBIS_PAGE;
    uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE;
    CHECK(rl_orbis_write(ch.io, &alias, sizeof alias));
    CHECK(!rl_orbis_direct_map2_inferred(ch.io, RL_ORBIS_PAGE, rw, RL_ORBIS_MAP_FIXED, 65536, RL_ORBIS_PAGE));
    memset(ch.guest, 0x57, sizeof ch.guest);
    CHECK(rl_orbis_write(alias, ch.guest, sizeof ch.guest) && !rl_orbis_munmap(alias, RL_ORBIS_PAGE));
    CHECK(rl_orbis_read(ch.io, ch.kernel, sizeof ch.kernel) && chain_unchanged());
    ch.real = rl_vkdev();
    CHECK(ch.real && strstr(ch.real->name, "llvmpipe"));
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)ch.real->gipa(
        ch.real->instance, "vkGetPhysicalDeviceProperties");
    CHECK(props);
    props((VkPhysicalDevice)(uintptr_t)ch.real->phys, &ch.props);
    fprintf(stderr, "CHAIN_DEVICE %s VS=%u FS=%u\n", ch.real->name, ch.props.limits.maxVertexOutputComponents,
            ch.props.limits.maxFragmentInputComponents);
    CHECK(ch.props.limits.maxVertexOutputComponents >= 128);
    CHECK(ch.props.limits.maxFragmentInputComponents >= 124);
    ch.proxy = *ch.real;
    ch.proxy.vkCmdDispatch = chain_dispatch;
    ch.proxy.checked_WaitForFences = chain_wait;
    ch.proxy.vkCmdFillBuffer = chain_fill;
    orbis_ci_test_device(&ch.proxy);
    chain_case(pin, frag, n, flat);
    orbis_ci_test_device(NULL);
}

#define CH_CASE(name, n, flat) \
    TEST(orbis_fast_unit_chain_##name) \
    { \
        chain_test(&chain_##name, (rl_fast_words){ frag_##name, sizeof frag_##name / 4 }, n, flat); \
    }

CH_CASE(flat2, 2, true)
CH_CASE(smooth2, 2, false)
CH_CASE(flat9, 9, true)
CH_CASE(smooth9, 9, false)
CH_CASE(flat10, 10, true)
CH_CASE(smooth10, 10, false)
CH_CASE(flat31, 31, true)
CH_CASE(smooth31, 31, false)
#undef CH_CASE
