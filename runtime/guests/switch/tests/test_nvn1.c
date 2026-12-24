/**
 * @file test_nvn1.c
 * @brief The NVN layer serving an NVN1 (Switch) driver: the version record,
 * the per-version handles, device infos and formats, the Maxwell GOB layout
 * and the NVN1 program format.
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#define RET 0x7000000ull

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[3] = x3;
    c->x[30] = RET;
    return fn(c, t_mem());
}

static const char *const impure[] = { "nvnTextureViewCompare", "calls memcmp", 0 };

static const struct rl_nvn_driver nvn1 = {
    .generation = 1,
    .api_major = 55,
    .api_minor = 15,
    .sdk = "16.2.0",
    .layout_error = "no layout",
    .nimpure = 1,
    .impure = impure,
};

TEST(nvn1_handles_carry_bit_32)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    rl_nvn_set_driver(&nvn1);
    CHECK_EQ(nvn_generation(), 1);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetTextureHandle, heap, 5, 3, 0), RET);
    CHECK_EQ(c->x[0], 5 | 3ull << 20 | 1ull << 32);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetTextureHandle, heap, 1, 0x800, 0), RET);
    CHECK_EQ(c->x[0], 0xffffffff80000001ull | 1ull << 32);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetSeparateTextureHandle, heap, 9, 0, 0), RET);
    CHECK_EQ(c->x[0], 9 | 1ull << 32);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetTexelFetchHandle, heap, 9, 0, 0), RET);
    CHECK_EQ(c->x[0], 9 | 1ull << 32);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetSeparateSamplerHandle, heap, 9, 0, 0), RET);
    CHECK_EQ(c->x[0], 9ull << 20);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetImageHandle, heap, 9, 0, 0), RET);
    CHECK_EQ(c->x[0], 9);
    rl_nvn_set_driver(NULL);
    CHECK_EQ(nvn_generation(), 2);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetTextureHandle, heap, 5, 3, 0), RET);
    CHECK_EQ(c->x[0], 5 | 3ull << 20);
}

TEST(nvn1_device_infos_and_formats_follow_the_version)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    static const int32_t ints[] = { 55, 15, 14, 0, 0 };
    static const uint8_t device[] = { 0, 0, 0, 1, 1 };
    static const struct rl_nvn_layout l = { .nints = 5, .ints = ints, .int_device = device, .pool_page_info = RL_NVN_NONE };
    struct rl_nvn_driver d = nvn1;
    d.layout = &l;
    d.layout_error = NULL;
    rl_nvn_set_driver(&d);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetInteger, heap, 0, heap + 0x100, 0), RET);
    CHECK_EQ(rl_ld32(t_mem(), heap + 0x100), 55);
    CHECK_EQ(call(c, nvnh_nvnDeviceGetInteger, heap, 4, heap + 0x100, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    int32_t v = 0;
    CHECK(nvn_version_measured(43, &v));
    CHECK_EQ(v, 262144);
    CHECK(!nvn_version_measured(3, &v));
    uint32_t bpb, bw, bh;
    CHECK(nvn_tex_format(160, &bpb, &bw, &bh));
    CHECK(!nvn_tex_format(161, &bpb, &bw, &bh));
    CHECK_EQ(nvn_impure("nvnTextureViewCompare") != NULL, 1);
    CHECK(nvn_impure("nvnTextureViewGetFormat") == NULL);
    CHECK(nvn_pool_make(heap + 0x1000, 0, 0x40000, 0x2a1));
    CHECK_EQ(call(c, nvnh_nvnMemoryPoolMapVirtual, heap + 0x1000, 0, 0, 0), RL_PENDING);
    rl_nvn_set_driver(NULL);
    CHECK(nvn_tex_format(161, &bpb, &bw, &bh));
}

TEST(nvn1_texels_land_in_maxwell_gobs)
{
    rl_nvn_set_driver(&nvn1);
    CHECK_EQ(nvn_gob_offset(0, 1), 16);
    CHECK_EQ(nvn_gob_offset(16, 0), 32);
    CHECK_EQ(nvn_gob_offset(0, 2), 64);
    CHECK_EQ(nvn_gob_offset(32, 0), 256);
    CHECK_EQ(nvn_gob_offset(63, 7), 511);
    nvn_tex_desc d = { .target = 1, .format = 0x25, .width = 16, .height = 8, .levels = 1 };
    CHECK(nvn_tex_layout(&d));
    static uint8_t storage[512], in[512], out[512];
    for (unsigned i = 0; i < sizeof in; i++)
        in[i] = (uint8_t)(i * 7 + i / 251);
    nvn_region all = { 0, 0, 0, 16, 8, 1 };
    CHECK(nvn_tex_copy(&d, storage, 0, 0, &all, in, true));
    CHECK_EQ(storage[16], in[64]);
    CHECK_EQ(storage[32], in[16]);
    CHECK_EQ(storage[64], in[128]);
    CHECK(nvn_tex_copy(&d, storage, 0, 0, &all, out, false));
    CHECK(memcmp(in, out, sizeof in) == 0);
    rl_nvn_set_driver(NULL);
    CHECK_EQ(nvn_gob_offset(0, 1), 16);
    CHECK_EQ(nvn_gob_offset(16, 0), 64);
}

/** @brief A Maxwell instruction of opcode bits op (top 12), predicate PT and condition T, with a branch offset. */
static uint64_t maxwell(uint64_t op, int32_t offset)
{
    return op << 52 | ((uint64_t)(uint32_t)offset & 0xffffff) << 20 | 7ull << 16 | 0xf;
}

TEST(nvn1_maxwell_fault_extent_matches_translation)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000), start, len;
    uint8_t *m = t_mem();
    memset(m + p, 0, 64);
    rl_st64(m, p + 40, maxwell(0xe30, 0));
    const uint64_t words[] = { 0xe3a00000000000c0ull, 0x53f8000000070000ull, 0x53d8000000070000ull,
                               0xe360000000000000ull, 0xe390000000000020ull, 0xeea0000080000000ull,
                               0xe3a0000000000080ull, 0x53f8000000000000ull, 0xe3a0000000000140ull };
    for (unsigned i = 0; i < sizeof words / sizeof *words; ++i) {
        rl_st64(m, p + 24, words[i]);
        CHECK(nvn_v1_program(m, p, &start, &len));
        CHECK_EQ(len, i < 7 ? 32u : 64u);
    }
}

TEST(nvn1_pre_return_and_long_jump_include_the_continuation)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    memset(m + p, 0, 0x1000);
    rl_st32(m, p, 0x12345678);
    rl_st32(m, p + 0x30, 1 | 3 << 5 | 5 << 10);
    uint64_t code = p + 0x30 + 0x50;
    rl_st64(m, code + 40, maxwell(0xe30, 0));
    for (unsigned op = 0xe27; op <= 0xe28; op++) {
        rl_st64(m, code + 8, maxwell(op, 24) | (op == 0xe27 ? 64 : 0));
        rl_st64(m, code + 16, maxwell(op == 0xe27 ? 0xe32 : 0xe31, 0));
        uint64_t start = 0, len = 0;
        CHECK(nvn_v1_program(m, p, &start, &len));
        CHECK_EQ(len, 0x50 + 64);
    }
}

TEST(nvn1_programs_are_their_sph_and_reachable_code)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    memset(m + p, 0, 0x1000);
    rl_st32(m, p, 0x12345678);
    rl_st32(m, p + 0x30, 1 | 3 << 5 | 5 << 10);
    uint64_t code = p + 0x30 + 0x50;
    rl_st64(m, code + 8, maxwell(0xe24, 24));
    rl_st64(m, code + 40, maxwell(0xe30, 0));
    rl_st64(m, code + 48, maxwell(0xe24, -8));
    uint64_t start = 0, len = 0;
    CHECK(nvn_v1_program(m, p, &start, &len));
    CHECK_EQ(start, p + 0x30);
    CHECK_EQ(len, 0x50 + 64);
    rl_st64(m, code + 8, maxwell(0xe24, 24) | (1u << 19));
    rl_st64(m, code + 16, maxwell(0xe30, 0));
    CHECK(nvn_v1_program(m, p, &start, &len));
    CHECK_EQ(len, 0x50 + 32);
    rl_st64(m, code + 8, maxwell(0xe24, 24));
    int stage = -1;
    CHECK(nvn_v1_sph(m + start, &stage));
    CHECK_EQ(stage, 1);
    rl_st32(m, p + 0x30, 1 | 4 << 5 | 5 << 10);
    CHECK(!nvn_v1_sph(m + start, NULL));
    CHECK(nvn_v1_program(m, p, &start, &len));
    /* Without the header the code starts at p: its first instruction branches before the code, so it is no program. */
    rl_st32(m, p, 0);
    rl_st64(m, p + 8, maxwell(0xe24, -0x100));
    CHECK(!nvn_v1_program(m, p, &start, &len));
}

TEST(nvn1_a_distant_branch_can_return_to_the_first_bundle)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    uint64_t start, len;
    rl_st32(m, p, 0);
    rl_st64(m, p + 8, maxwell(0xe24, 0x10000 - 8));
    rl_st64(m, p + 0x10008, maxwell(0xe24, -0x10008));
    CHECK(nvn_v1_program(m, p, &start, &len));
    CHECK_EQ(start, p);
    CHECK_EQ(len, 0x10020);
}

TEST(nvn1_a_program_without_a_code_header_is_the_code_its_walk_reaches)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    memset(m + p, 0, 0x1000);
    /* One bundle (a scheduling word, then three instructions: MOV, EXIT, the BRA to itself), no header, no SPH. */
    rl_st64(m, p, 0x001fc000e22007f0ull);
    rl_st64(m, p + 8, 0x4c9807800ac70002ull);
    rl_st64(m, p + 16, maxwell(0xe30, 0));
    rl_st64(m, p + 24, maxwell(0xe24, -8));
    uint64_t start = 0, len = 0;
    CHECK(nvn_v1_program(m, p, &start, &len));
    CHECK_EQ(start, p);
    CHECK_EQ(len, 32);
    /* Code that branches out of itself is still no program. */
    rl_st64(m, p + 8, maxwell(0xe24, -0x100));
    CHECK(!nvn_v1_program(m, p, &start, &len));
}

TEST(nvn1_a_compute_program_with_its_code_header_starts_at_0x100)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    memset(m + p, 0, 0x1000);
    /* Pokémon Scarlet's compute programs: 0x12345679, zeros to 0x100, then a bundle (MOV, EXIT, the BRA to itself) */
    rl_st32(m, p, 0x12345679);
    uint64_t code = p + 0x100;
    rl_st64(m, code, 0x001fc000e22007f0ull);
    rl_st64(m, code + 8, 0x4c9807800ac70002ull);
    rl_st64(m, code + 16, maxwell(0xe30, 0));
    rl_st64(m, code + 24, maxwell(0xe24, -8));
    uint64_t start = 0, len = 0;
    CHECK(nvn_v1_program(m, p, &start, &len));
    CHECK_EQ(start, code);
    CHECK_EQ(len, 32);
    int stage = -1;
    CHECK(!nvn_v1_sph(m + start, &stage));
    CHECK_EQ(nvn_shader_stage(m, p), 5);
}

TEST(nvn1_a_programs_constant_bank_is_where_its_control_section_says)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    memset(m + p, 0, 0x2000);
    uint64_t code = p, ctl = p + 0x1000;
    rl_st32(m, ctl + 0x700, 0x100);
    rl_st32(m, ctl + 0x704, 0x300);
    nvn_consts k = nvn_v1_consts(m, code, ctl);
    CHECK_EQ(k.addr, code + 0x100);
    CHECK_EQ(k.size, 0x200);
    /* An end before the start, or none: no bank. */
    rl_st32(m, ctl + 0x704, 0x80);
    k = nvn_v1_consts(m, code, ctl);
    CHECK_EQ(k.addr, 0);
    CHECK_EQ(k.size, 0);
    rl_st32(m, ctl + 0x700, 0);
    k = nvn_v1_consts(m, code, ctl);
    CHECK_EQ(k.addr, 0);
}

TEST(nvn1_feedback_layout_survives_control_reuse)
{
    uint8_t m[0x800] = { 0 };
    rl_st32(m, 0, 0x98761234);
    m[0xdc] = 32;
    m[0x4dc] = 3;
    m[0x6dc] = 12;
    m[0x6e8] = 1;
    m[0x6ec] = 1;
    nvn_consts a = nvn_v1_consts(m, 0, 0);
    m[0x4dc] = 4;
    m[0x6dc] = 16;
    nvn_consts b = nvn_v1_consts(m, 0, 0);
    CHECK(strcmp(a.signature, b.signature) != 0);
    char key[65];
    memset(key, '0', 64);
    key[64] = 0;
    nvn_shader_variant(key, a.signature);
    CHECK_EQ(strcmp(key, "c47e7780f9e6a4634ac5eae3fbc0957d216a5ea457f39ce55e00f708b64d4477"), 0);
}

TEST(nvn_mesh_signature_matches_the_translator)
{
    uint8_t ctl[0xe0] = { 0 }, task[0xe0] = { 0 }, sph[128] = { 0 }, primitive[128] = { 0 };
    rl_st32(sph, 0, 0xc81);
    sph[19] = 255;
    ctl[0x56] = 7;
    ctl[0x58] = 32;
    ctl[0x5f] = 3;
    ctl[0x60] = 96;
    ctl[0x62] = 32;
    task[0x56] = 6;
    task[0x58] = 16;
    char key[65];
    nvn_mesh_signature(key, task, ctl, sph, NULL);
    CHECK_EQ(strcmp(key, "a27e94787c8f22c51c104a2fea8e80834c61664860518d4c14cb763218d4486f"), 0);
    task[0x58] = 32;
    nvn_mesh_signature(key, task, ctl, sph, NULL);
    CHECK_EQ(strcmp(key, "61214d287e655bcd17c764bad02b0560b28e0450e130ddc4adb74cbb5a10fb29"), 0);
    char other[65];
    nvn_mesh_signature(other, task, ctl, sph, primitive);
    CHECK(strcmp(other, key) != 0);
}

TEST(nvn1_the_key_of_a_program_with_a_brx_covers_its_bank_window)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    memset(m + p, 0, 0x2000);
    rl_nvn_set_driver(&nvn1);
    rl_st32(m, p, 0x12345678);
    /* The code: one bundle of MOV, BRX, EXIT, ending in the BRA to itself; the bank is at p + 0x1000. */
    uint64_t code = p + 0x30;
    rl_st64(m, code + 8, 0x0100000000070000ull);
    rl_st64(m, code + 16, 0xe250000000070000ull | 0xf);
    rl_st64(m, code + 24, maxwell(0xe30, 0));
    rl_st64(m, code + 40, maxwell(0xe24, -8));
    uint64_t bank = p + 0x1000;
    rl_st32(m, bank + 0x80, 0x1518);
    char plain[65], keyed[65], other[65], again[65];
    uint64_t len;
    CHECK(nvn_shader_key(m, p, plain, &len));
    nvn_shader_bank_note(p, bank, 0x100);
    CHECK(nvn_shader_key(m, p, keyed, &len));
    CHECK(strcmp(plain, keyed) != 0);
    CHECK(nvn_shader_key(m, p, again, &len));
    CHECK_EQ(strcmp(keyed, again), 0);
    rl_st64(m, code + 40, maxwell(0xe30, 0));
    CHECK(nvn_shader_key(m, p, again, &len));
    CHECK(strcmp(keyed, again) != 0);
    rl_st64(m, code + 40, maxwell(0xe24, -8));
    /* A bank whose table differs is another program. */
    rl_st32(m, bank + 0x80, 0x1610);
    CHECK(nvn_shader_key(m, p, other, &len));
    CHECK(strcmp(keyed, other) != 0);
    /* A bank larger than the window is not keyed in: the program has no translation, which stops the run. */
    nvn_shader_bank_note(p, bank, 0x201);
    char big[65];
    CHECK(nvn_shader_key(m, p, big, &len));
    CHECK_EQ(strcmp(big, plain), 0);
    nvn_shader_bank_note(p, bank, 0x100);
    /* A program with no BRX is keyed by its own bytes whatever bank is noted for it. */
    uint64_t q = p + 0x400;
    rl_st32(m, q, 0x12345678);
    rl_st64(m, q + 0x30 + 8, maxwell(0xe30, 0));
    rl_st64(m, q + 0x30 + 16, maxwell(0xe24, -8));
    char a[65], b[65];
    CHECK(nvn_shader_key(m, q, a, &len));
    nvn_shader_bank_note(q, bank, 0x100);
    CHECK(nvn_shader_key(m, q, b, &len));
    CHECK_EQ(strcmp(a, b), 0);
    rl_nvn_set_driver(NULL);
}

TEST(nvn1_a_views_default_1d_target_asks_for_nothing)
{
    static const uint8_t none[NVN_VIEW_BYTES] = { 0 };
    nvn_view v = { .has_target = true, .target = 0 };
    nvn_view_settle_target(1, none, &v);
    CHECK(!v.has_target);
    v = (nvn_view){ .has_target = true, .target = 0x47616d61 };
    nvn_view_settle_target(1, none, &v);
    CHECK(!v.has_target);
    /* A target that names another dimension is a request, and so is any target of NVN2. */
    v = (nvn_view){ .has_target = true, .target = 4 };
    nvn_view_settle_target(1, none, &v);
    CHECK(v.has_target);
    v = (nvn_view){ .has_target = true, .target = 0 };
    nvn_view_settle_target(2, none, &v);
    CHECK(v.has_target);
}

TEST(nvn1_a_views_default_swizzle_asks_for_nothing)
{
    static const uint8_t none[NVN_VIEW_BYTES] = { 0 };
    nvn_view v = { .has_swizzle = true, .swizzle = { 2, 2, 2, 2 } };
    nvn_view_settle_target(1, none, &v);
    CHECK(!v.has_swizzle);
    /* A swizzle that moves a component is a request, and so is any swizzle of NVN2. */
    v = (nvn_view){ .has_swizzle = true, .swizzle = { 4, 3, 2, 5 } };
    nvn_view_settle_target(1, none, &v);
    CHECK(v.has_swizzle);
    v = (nvn_view){ .has_swizzle = true, .swizzle = { 2, 2, 2, 2 } };
    nvn_view_settle_target(2, none, &v);
    CHECK(v.has_swizzle);
}

TEST(nvn1_a_view_that_names_r_four_times_asks_for_it)
{
    /* Pokemon Scarlet's particle mask view (format BC4, 8 levels): its bytes hold R, R, R, R. */
    static const uint8_t rrrr[NVN_VIEW_BYTES] = { 0x00, 0x00, 0x01, 0x00, 0x00, 0x08, 0x01, 0x3f,
                                                  0x49, 0x00, 0x00, 0x00, 0x02, 0x02, 0x02, 0x02 };
    nvn_view v = { .has_swizzle = true, .swizzle = { 2, 2, 2, 2 } };
    nvn_view_settle_target(1, rrrr, &v);
    CHECK(v.has_swizzle);
    for (int i = 0; i < 4; i++)
        CHECK(v.swizzle[i] == 2);
}

/** @brief Bytes of an NVNtextureView as the NVN headers declare it. */
#define HEADER_VIEW_BYTES 0x28u

/**
 * @brief The texture view getters of SDK 11.4.3's NVN1 driver (sdk 0x475930 to 0x4759e0), as synthetic guest code:
 * a flags byte at 0 whose bits say which fields are set, levels as bytes at 1 and 2, layers as halfwords at 4 and 6,
 * the format at 8, the swizzle as four words at 0xc, the depth/stencil mode at 0x1c and the target at 0x20. Each
 * getter returns its flag; GetSwizzle loads and stores one component after the other, as the driver does.
 */
static uint64_t sdk11_levels(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = c->x[0];
    rl_st32(mem, c->x[1], mem[v + 1]);
    rl_st32(mem, c->x[2], mem[v + 2]);
    c->x[0] = mem[v] & 1;
    return c->x[30];
}

static uint64_t sdk11_layers(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = c->x[0];
    rl_st32(mem, c->x[1], rl_ld16(mem, v + 4));
    rl_st32(mem, c->x[2], rl_ld16(mem, v + 6));
    c->x[0] = mem[v] >> 1 & 1;
    return c->x[30];
}

static uint64_t sdk11_format(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = c->x[0];
    rl_st32(mem, c->x[1], rl_ld32(mem, v + 8));
    c->x[0] = mem[v] >> 2 & 1;
    return c->x[30];
}

static uint64_t sdk11_swizzle(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = c->x[0];
    for (unsigned i = 0; i < 4; i++)
        rl_st32(mem, c->x[1 + i], rl_ld32(mem, v + 0xc + 4 * i));
    c->x[0] = mem[v] >> 3 & 1;
    return c->x[30];
}

static uint64_t sdk11_ds_mode(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = c->x[0];
    rl_st32(mem, c->x[1], rl_ld32(mem, v + 0x1c));
    c->x[0] = mem[v] >> 4 & 1;
    return c->x[30];
}

static uint64_t sdk11_target(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = c->x[0];
    rl_st32(mem, c->x[1], rl_ld32(mem, v + 0x20));
    c->x[0] = mem[v] >> 5 & 1;
    return c->x[30];
}

/**
 * @brief The swizzle getter of a driver whose views are 16 bytes with one swizzle byte per component at 12 (the
 * SDK 16.2 driver nvn_view_settle_target describes): R, R, R, R for zero bytes, and always reported.
 */
static uint64_t sdk16_swizzle(rl_ctx *c, uint8_t *mem)
{
    uint64_t v = c->x[0];
    for (unsigned i = 0; i < 4; i++)
        rl_st32(mem, c->x[1 + i], mem[v + 12 + i] ? mem[v + 12 + i] : 2u);
    c->x[0] = 1;
    return c->x[30];
}

static uint64_t view_getter_unset(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return c->x[30];
}

static bool sdk16_views;

static uint64_t view_getter_loader(rl_ctx *c, uint8_t *mem)
{
    static const char *const names[] = { "nvnTextureViewGetLevels",           "nvnTextureViewGetLayers",
                                         "nvnTextureViewGetFormat",           "nvnTextureViewGetSwizzle",
                                         "nvnTextureViewGetDepthStencilMode", "nvnTextureViewGetTarget" };
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = 0;
    for (uint32_t i = 0; i < 6; i++)
        if (!strcmp(name, names[i]))
            c->x[0] = t_code(sdk16_views ? (i == 3 ? 8 : 7) : 1 + i);
    return c->x[30];
}

/** @brief Reads the view bytes (HEADER_VIEW_BYTES of them) through the synthetic driver getters into nv. */
static void read_view_through(bool sdk16, const uint8_t *bytes, nvn_view *nv)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    rl_nvn_set_driver(&nvn1);
    uint64_t addrs[] = { t_code(0), t_code(1), t_code(2), t_code(3), t_code(4),
                         t_code(5), t_code(6), t_code(7), t_code(8) };
    rl_fn fns[] = { view_getter_loader, sdk11_levels,  sdk11_layers,      sdk11_format, sdk11_swizzle,
                    sdk11_ds_mode,      sdk11_target, view_getter_unset, sdk16_swizzle };
    t_guest_fns(addrs, fns, 9);
    const rl_switch_hook *hook = rl_nvn_switch_hook();
    uint64_t code_free = 0x9000000ull;
    CHECK_EQ(hook->start(hook->user, &code_free), 0);
    rl_dispatch_view(c);
    hook->defined(hook->user, "nvnBootstrapLoaderInternal", t_code(0));
    sdk16_views = sdk16;
    c->sp = heap + 0x100000;
    memset(t_mem() + heap + 0x100000 - 0x200, 0x5a, 0x200);
    CHECK_EQ(nvn_view_read(c, t_mem(), bytes, nv), RL_OK);
    CHECK_EQ(c->sp, heap + 0x100000);
    hook->defined(hook->user, "nvnBootstrapLoaderInternal", 0);
    rl_nvn_set_driver(NULL);
}

/** @brief The host components of a BC4 texture (its own swizzle R, G, B, A) seen through nv. */
static void bc4_components(const nvn_view *nv, VkComponentSwizzle out[4])
{
    nvn_tex_desc d = { .target = 1, .format = 73, .width = 1024, .height = 1024, .depth = 1, .levels = 1,
                       .swizzle = { 2, 3, 4, 5 } };
    CHECK_EQ(nvn_vk_view_components(&d, nv, out), 73);
}

/** @brief A font atlas view of SDK 11.4.3 (BC4, one level, one layer, 2D): ONE, ONE, ONE, R, coverage in alpha. */
TEST(nvn1_sdk11_view_swizzle_reaches_the_host_view)
{
    uint8_t bytes[HEADER_VIEW_BYTES] = { 0x3f, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x49, 0x00, 0x00, 0x00,
                                      0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
                                      0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 };
    nvn_view nv;
    read_view_through(false, bytes, &nv);
    CHECK(nv.has_levels && nv.base_level == 0 && nv.num_levels == 1);
    CHECK(nv.has_layers && nv.min_layer == 0 && nv.num_layers == 1);
    CHECK(nv.has_format && nv.format == 73);
    CHECK(nv.has_swizzle);
    CHECK_EQ(nv.swizzle[0], 1);
    CHECK_EQ(nv.swizzle[1], 1);
    CHECK_EQ(nv.swizzle[2], 1);
    CHECK_EQ(nv.swizzle[3], 2);
    CHECK(nv.has_ds_mode && nv.ds_mode == 0);
    CHECK(nv.has_target && nv.target == 1);
    VkComponentSwizzle sw[4];
    bc4_components(&nv, sw);
    CHECK_EQ(sw[0], VK_COMPONENT_SWIZZLE_ONE);
    CHECK_EQ(sw[1], VK_COMPONENT_SWIZZLE_ONE);
    CHECK_EQ(sw[2], VK_COMPONENT_SWIZZLE_ONE);
    CHECK_EQ(sw[3], VK_COMPONENT_SWIZZLE_R);
}

TEST(nvn1_sdk11_view_that_names_r_four_times_asks_for_it)
{
    uint8_t bytes[HEADER_VIEW_BYTES] = { 0x08, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 2 };
    nvn_view nv;
    read_view_through(false, bytes, &nv);
    CHECK(nv.has_swizzle);
    VkComponentSwizzle sw[4];
    bc4_components(&nv, sw);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(sw[i], VK_COMPONENT_SWIZZLE_R);
    CHECK(!nv.has_format && !nv.has_target);
}

/** @brief A view with only its format set; its swizzle words hold what the game never cleared. */
TEST(nvn1_sdk11_view_without_a_swizzle_takes_the_textures)
{
    uint8_t bytes[HEADER_VIEW_BYTES] = { 0x04, 0, 0, 0, 0, 0, 0, 0, 0x49, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    nvn_view nv;
    read_view_through(false, bytes, &nv);
    CHECK(nv.has_format && !nv.has_swizzle && !nv.has_target);
    VkComponentSwizzle sw[4];
    bc4_components(&nv, sw);
    CHECK_EQ(sw[0], VK_COMPONENT_SWIZZLE_R);
    CHECK_EQ(sw[1], VK_COMPONENT_SWIZZLE_G);
    CHECK_EQ(sw[2], VK_COMPONENT_SWIZZLE_B);
    CHECK_EQ(sw[3], VK_COMPONENT_SWIZZLE_A);
}

/** @brief Pokemon Scarlet's particle mask view, through a driver with 16-byte views: it names R four times. */
TEST(nvn1_sdk16_view_that_names_r_four_times_asks_for_it)
{
    uint8_t rrrr[HEADER_VIEW_BYTES] = { 0x00, 0x00, 0x01, 0x00, 0x00, 0x08, 0x01, 0x3f,
                                     0x49, 0x00, 0x00, 0x00, 0x02, 0x02, 0x02, 0x02 };
    nvn_view nv;
    read_view_through(true, rrrr, &nv);
    CHECK(nv.has_swizzle);
    VkComponentSwizzle sw[4];
    bc4_components(&nv, sw);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(sw[i], VK_COMPONENT_SWIZZLE_R);
}

/** @brief A view of a driver with 16-byte views whose swizzle bytes are zero asks for no swizzle. */
TEST(nvn1_sdk16_view_without_a_swizzle_takes_the_textures)
{
    uint8_t none[HEADER_VIEW_BYTES] = { 0 };
    nvn_view nv;
    read_view_through(true, none, &nv);
    CHECK(!nv.has_swizzle);
    VkComponentSwizzle sw[4];
    bc4_components(&nv, sw);
    CHECK_EQ(sw[0], VK_COMPONENT_SWIZZLE_R);
    CHECK_EQ(sw[1], VK_COMPONENT_SWIZZLE_G);
    CHECK_EQ(sw[2], VK_COMPONENT_SWIZZLE_B);
    CHECK_EQ(sw[3], VK_COMPONENT_SWIZZLE_A);
}

TEST(nvn1_registered_views_keep_all_their_bytes)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), texpool = heap + 0x1800, view = heap + 0x1900, tex = heap + 0x800;
    rl_nvn_set_driver(&nvn1);
    nvn_tex_desc d = { .target = 1, .format = 73, .width = 64, .height = 64, .depth = 1, .levels = 1 };
    CHECK(nvn_texture_record(tex, &d, NULL));
    nvn_texset_select_pools(texpool, heap + 0x1a00);
    for (unsigned i = 0; i < HEADER_VIEW_BYTES; i++)
        t_mem()[view + i] = (uint8_t)(0x40 + i);
    CHECK_EQ(call(c, nvnh_nvnTexturePoolRegisterTexture, texpool, 7, tex, view), RET);
    uint8_t got[HEADER_VIEW_BYTES] = { 0 };
    bool has_view = false, image = true;
    CHECK_EQ(nvn_tex_registered(7, got, &has_view, &image), tex);
    CHECK(has_view && !image);
    CHECK(!memcmp(got, t_mem() + view, HEADER_VIEW_BYTES));
    rl_nvn_set_driver(NULL);
}

TEST(nvn1_programs_follow_pushes_and_conditional_ends)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t p = t_heap(c, 0x200000);
    uint8_t *m = t_mem();
    memset(m + p, 0, 0x1000);
    rl_st32(m, p, 0x12345678);
    uint64_t code = p + 0x30;
    rl_st64(m, code + 8, maxwell(0xe29, 88));
    rl_st64(m, code + 16, maxwell(0xe30, 0) & ~0xfull);
    rl_st64(m, code + 24, maxwell(0xe30, 0));
    rl_st64(m, code + 104, maxwell(0xe30, 0));
    uint64_t start = 0, len = 0;
    CHECK(nvn_v1_program(m, p, &start, &len));
    CHECK_EQ(start, p + 0x30);
    CHECK_EQ(len, 128);
    rl_st64(m, code + 8, maxwell(0xe24, 1));
    CHECK(!nvn_v1_program(m, p, &start, &len));
}

TEST(nvn_callback_page_failure_does_not_publish_the_thunk_bank)
{
    rl_ctx *c = t_boot(NULL);
    const rl_switch_hook *hook = rl_nvn_switch_hook();
    const uint64_t start = 0x9000000ull;
    uint64_t code = start;
    CHECK_EQ(rl_hos_reserve_at(start + HOS_PAGE, HOS_PAGE), 0);
    CHECK_EQ(hook->start(hook->user, &code), -1);
    CHECK(!rl_dispatch_find(start));
    CHECK(!rl_nvn_proc("nvnBootstrapLoader"));
    rl_startup *tx = rl_startup_begin();
    CHECK(tx);
    code = start + 2 * HOS_PAGE;
    CHECK_EQ(hook->start(hook->user, &code), 0);
    CHECK(hook->import(hook->user, "nvnBootstrapLoader"));
    CHECK(!rl_nvn_proc("nvnBootstrapLoader") && !rl_dispatch_find(start + 2 * HOS_PAGE));
    rl_startup_abort(tx);
    CHECK(!rl_nvn_proc("nvnBootstrapLoader") && !rl_dispatch_find(start + 2 * HOS_PAGE));
    code = start + 16 * HOS_PAGE;
    CHECK_EQ(hook->start(hook->user, &code), 0);
    rl_dispatch_view(c);
    CHECK(rl_dispatch_find(start + 16 * HOS_PAGE));
    CHECK(rl_nvn_proc("nvnBootstrapLoader"));
}

TEST(nvn1_hook_serves_both_consoles)
{
    const rl_switch_hook *h = rl_nvn_switch_hook();
    CHECK(h->consoles & 1u << RL_CONSOLE_SWITCH);
    CHECK(h->consoles & 1u << RL_CONSOLE_SWITCH2);
    CHECK(h->wants(h->user, "nvnBootstrapLoader"));
    CHECK(!h->wants(h->user, "vkCreateInstance"));
}

TEST(nvn1_queue_acquire_texture_needs_a_window)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x10000);
    CHECK_EQ(call(c, nvnh_nvnQueueAcquireTexture, heap, heap + 0x100, heap + 0x200, 0), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
}

TEST(a_recording_holds_no_more_command_memory_than_the_game_gave_the_buffer)
{
    /* 21075 commands model 337200 bytes; a buffer given 0x40000 bytes holds those and no more, so its sets do not
     * reach the next buffer's memory 0x40000 bytes on. */
    CHECK_EQ(nvn_cmd_span(21075, 0x40000, 0), 0x40000);
    CHECK_EQ(nvn_cmd_span(11, 0x40000, 0), 176);
    CHECK_EQ(nvn_cmd_span(11, 0x40000, 0x3fff0), 16);
    CHECK_EQ(nvn_cmd_span(11, 0x40000, 0x50000), 0);
    CHECK_EQ(nvn_cmd_span(11, 0, 0), 176);
}

/** Lays out a one-bundle NVN1 program (code header, EXIT, the BRA to itself) at q. */
static void set_key_program(uint8_t *m, uint64_t q)
{
    memset(m + q, 0, 0x100);
    rl_st32(m, q, 0x12345678);
    rl_st64(m, q + 0x30 + 8, maxwell(0xe30, 0));
    rl_st64(m, q + 0x30 + 16, maxwell(0xe24, -8));
}

/** The key kept at SetShaders is the draw's, taken without the code's bytes. */
TEST(nvn_set_key_gives_the_setshaders_key_without_reading_the_code)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t hp = hos.vm.host_page;
    uint64_t p = (t_heap(c, 0x200000) + 0x10000 + hp - 1) / hp * hp;
    uint8_t *m = t_mem();
    rl_nvn_set_driver(&nvn1);
    nvn_set_key_reset();
    set_key_program(m, p);
    char want[65], got[65];
    uint64_t len, glen;
    CHECK(nvn_shader_key(m, p, want, &len));
    CHECK(!nvn_set_key_get(p, got, &glen));
    nvn_set_key_note(m, p);
    CHECK(nvn_set_key_get(p, got, &glen));
    CHECK_EQ(strcmp(want, got), 0);
    CHECK_EQ(glen, len);
    /* a draw's key comes from the map: counted as from SetShaders, not as a guest read */
    uint64_t r0 = nvn_set_key_counted(1), s0 = nvn_set_key_counted(0);
    nvn_set_key_count(0);
    CHECK_EQ(nvn_set_key_counted(1), r0);
    CHECK_EQ(nvn_set_key_counted(0), s0 + 1);
    nvn_set_key_reset();
    rl_nvn_set_driver(NULL);
}

/** A guest CPU write to a program's code pages after SetShaders keys it again from its bytes. */
TEST(nvn_set_key_a_cpu_write_to_the_code_rekeys_it)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t hp = hos.vm.host_page;
    uint64_t p = (t_heap(c, 0x200000) + 0x20000 + hp - 1) / hp * hp;
    uint8_t *m = t_mem();
    rl_nvn_set_driver(&nvn1);
    nvn_set_key_reset();
    set_key_program(m, p);
    char old[65], now[65], got[65];
    uint64_t len;
    nvn_set_key_note(m, p);
    CHECK(nvn_set_key_get(p, old, &len));
    /* the guest rewrites the first instruction (a store by the CPU into the watched page) */
    rl_st64(m, p + 0x30 + 8, 0x0100000000070000ull);
    CHECK(nvn_shader_key(m, p, now, &len));
    CHECK(strcmp(old, now) != 0);
    /* the next draw's key is read again from the bytes the CPU left, without a SetShaders */
    CHECK(nvn_set_key_get(p, got, &len));
    CHECK_EQ(strcmp(got, now), 0);
    /* a CPU write beside the code on the same page keeps the key (it is read again and comes out the same) */
    rl_st64(m, p - 0x10 + hp, 0x55);
    CHECK(nvn_set_key_get(p, got, &len));
    CHECK_EQ(strcmp(got, now), 0);
    nvn_set_key_reset();
    rl_nvn_set_driver(NULL);
}


/** A bind takes the stage SetShaders found with the key, without walking the code again; a CPU write re-reads it. */
TEST(nvn_set_key_a_bind_takes_the_setshaders_stage_without_walking_the_code)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t hp = hos.vm.host_page;
    uint64_t p = (t_heap(c, 0x200000) + 0x30000 + hp - 1) / hp * hp;
    uint8_t *m = t_mem();
    rl_nvn_set_driver(&nvn1);
    nvn_set_key_reset();
    /* code header, a fragment SPH (stage 5 in the SPH: NVN fragment 1), then EXIT and the BRA to itself */
    memset(m + p, 0, 0x200);
    rl_st32(m, p, 0x12345678);
    rl_st32(m, p + 0x30, 1 | 3 << 5 | 5 << 10);
    rl_st64(m, p + 0x30 + 0x50 + 8, maxwell(0xe30, 0));
    rl_st64(m, p + 0x30 + 0x50 + 16, maxwell(0xe24, -8));
    CHECK_EQ(nvn_shader_stage(m, p), 1);
    nvn_set_key_note(m, p);
    uint64_t w0 = nvn_v1_walks();
    for (int i = 0; i < 10; i++)
        CHECK_EQ(nvn_set_key_stage(p), 1);
    CHECK_EQ(nvn_v1_walks(), w0);
    /* the guest CPU rewrites the SPH to a vertex one: the next bind reads the stage again from the bytes */
    rl_st32(m, p + 0x30, 1 | 3 << 5 | 1 << 10);
    CHECK_EQ(nvn_shader_stage(m, p), 0);
    w0 = nvn_v1_walks();
    CHECK_EQ(nvn_set_key_stage(p), 0);
    CHECK_EQ(nvn_v1_walks(), w0 + 1);
    w0 = nvn_v1_walks();
    CHECK_EQ(nvn_set_key_stage(p), 0);
    CHECK_EQ(nvn_v1_walks(), w0);
    /* code SetShaders never keyed: none (the bind reads it from the bytes, as before) */
    CHECK_EQ(nvn_set_key_stage(p + 0x1000), -1);
    nvn_set_key_reset();
    rl_nvn_set_driver(NULL);
}