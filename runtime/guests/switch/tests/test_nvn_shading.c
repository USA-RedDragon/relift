/**
 * @file test_nvn_shading.c
 * @brief A program's sample shading mode takes effect at its next nvnProgramSetShaders, as the driver's does; a
 * program bind stages each code by its header as it stands at the bind.
 */
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#define RET 0x7000000ull

static uint64_t call(rl_ctx *c, nvn_proc_fn *fn, uint64_t x0, uint64_t x1, uint64_t x2)
{
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->x[30] = RET;
    return fn(c, t_mem());
}

TEST(nvn_sample_shading_takes_effect_at_the_next_set_shaders)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t prog = t_heap(c, 0x1000);
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, prog, 0, 0), RET);
    CHECK_EQ(nvn_program_sample_shading(prog), 0u);
    call(c, nvnh_nvnProgramSetSampleShading, prog, 1, 0);
    CHECK_EQ(nvn_program_sample_shading(prog), 0u);
    call(c, nvnh_nvnProgramSetShaders, prog, 0, 0);
    CHECK_EQ(nvn_program_sample_shading(prog), 1u);
    call(c, nvnh_nvnProgramSetSampleShading, prog, 2, 0);
    CHECK_EQ(nvn_program_sample_shading(prog), 1u);
    call(c, nvnh_nvnProgramSetShaders, prog, 0, 0);
    CHECK_EQ(nvn_program_sample_shading(prog), 2u);
    call(c, nvnh_nvnProgramSetSampleShading, prog, 0, 0);
    call(c, nvnh_nvnProgramSetShaders, prog, 0, 0);
    CHECK_EQ(nvn_program_sample_shading(prog), 0u);
    call(c, nvnh_nvnProgramFinalize, prog, 0, 0);
}
/** @brief Lays out a program code at q: a version 4 SPH of SPH stage sph (1 vertex, 5 fragment), then BRA to itself. */
static void sph_program(uint8_t *m, uint64_t q, uint32_t sph)
{
    static const uint8_t bra_self[12] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    memset(m + q, 0, 0x100);
    rl_st32(m, q, 1u | 4u << 5 | sph << 10);
    memcpy(m + q + 0x80, bra_self, sizeof bra_self);
}

/** @brief Sets the SPH stage of the code at q, as a guest CPU write to the program's code bytes. */
static void sph_stage(uint8_t *m, uint64_t q, uint32_t sph) { rl_st32(m, q, 1u | 4u << 5 | sph << 10); }

TEST(nvn_a_program_bound_again_after_its_code_changed_is_staged_by_the_new_bytes)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000) + 0x10000, prog = heap, data = heap + 0x100, a = heap + 0x1000, b = heap + 0x2000;
    uint8_t *m = t_mem();
    sph_program(m, a, 1);
    sph_program(m, b, 5);
    rl_st64(m, data, a);
    rl_st64(m, data + 8, 0);
    rl_st64(m, data + 16, b);
    rl_st64(m, data + 24, 0);
    CHECK_EQ(call(c, nvnh_nvnProgramInitialize, prog, 0, 0), RET);
    call(c, nvnh_nvnProgramSetShaders, prog, 2, data);
    CHECK_EQ(c->x[0], 1u);
    static nvn_gfx st;
    memset(&st, 0, sizeof st);
    replay r;
    memset(&r, 0, sizeof r);
    r.st = &st;
    r.mem = m;
    nvn_cmd bind = { .op = NVN_CMD_BIND_PROGRAM, .x = { 0, prog, 0xff } };
    /* twice: the first bind of a process may find RELIFT_NVN_READ_STATS not yet read */
    CHECK_EQ(nvn_draw_cmd(&r, &bind), RL_OK);
    CHECK_EQ(nvn_draw_cmd(&r, &bind), RL_OK);
    CHECK_EQ(st.code[0], a);
    CHECK_EQ(st.code[1], b);
    CHECK_EQ(st.code[2], 0u);
    /* the guest rewrites b's header to a vertex program: the next bind stages it as one (the later code wins) */
    sph_stage(m, b, 1);
    CHECK_EQ(nvn_draw_cmd(&r, &bind), RL_OK);
    CHECK_EQ(st.code[0], b);
    CHECK_EQ(st.code[1], 0u);
    /* a bind of the fragment stage only leaves the vertex stage as it was; a's header now says fragment */
    sph_stage(m, a, 5);
    nvn_cmd frag = { .op = NVN_CMD_BIND_PROGRAM, .x = { 0, prog, 1u << 1 } };
    CHECK_EQ(nvn_draw_cmd(&r, &frag), RL_OK);
    CHECK_EQ(st.code[0], b);
    CHECK_EQ(st.code[1], a);
    /* a header that is no SPH any more is a compute code (stage 5) */
    rl_st32(m, a, 0);
    CHECK_EQ(nvn_draw_cmd(&r, &bind), RL_OK);
    CHECK_EQ(st.code[1], 0u);
    CHECK_EQ(st.code[NVN_STAGE_COMPUTE], a);
    CHECK_EQ(st.code[0], b);
    call(c, nvnh_nvnProgramFinalize, prog, 0, 0);
}
