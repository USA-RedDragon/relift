/** @file graphics.c
 * @brief Query the immutable shader catalog by live GFX10 draw state.
 * Mesa gfx10.json, radv_cmd_buffer.c and radv_shader.c at d31140da.
 * Program addresses identify the bytes to compare, not variant identity.
 */
#include "graphics.h"
#include "draw_input.h"
#include "orbis_int.h"
#include "ps_refill.h"
#include <relift/mutex.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static atomic_bool vrs_start_logged;
static const char invalid_checked[] = "invalid AOT checked pixel table";
static bool checked_valid(const rl_orbis_graphics *v);

void rl_orbis_graphics_reset(void)
{
    atomic_store_explicit(&vrs_start_logged, false, memory_order_relaxed);
}

enum { CODE_CHUNK = 256, KEY_BYTES = 32 };

typedef struct {
    size_t head, next;
} catalog_link;

struct rl_orbis_graphics_index {
    const rl_orbis_graphics *rows;
    size_t count, first[4], width[4];
    catalog_link links[];
};

static size_t bucket(const struct rl_orbis_graphics_index *index, unsigned stage, const void *code)
{
    const uint8_t *bytes = code;
    uint32_t hash = stage;
    for (size_t i = 0; i < index->width[stage]; i++)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash % index->count;
}

static bool valid_code(const rl_orbis_graphics *v, uint64_t pc)
{
    return v->code && v->code_bytes && !(v->code_bytes % 4) && v->code_bytes <= (UINT64_C(1) << 48) - pc;
}

struct rl_orbis_graphics_index *rl_orbis_graphics_index_new(const rl_orbis_program *program)
{
    struct rl_orbis_graphics_index *index;
    size_t n = program->graphics_count;
    if (!program->graphics || !n || n > (SIZE_MAX - sizeof *index) / sizeof(catalog_link))
        return NULL;
    index = calloc(1, sizeof *index + n * sizeof(catalog_link));
    if (!index)
        return NULL;
    index->rows = program->graphics;
    index->count = n;
    for (size_t i = 0; i < n; i++) {
        const rl_orbis_graphics *v = &index->rows[i];
        if (v->checked)
            checked_valid(v);
        unsigned stage = v->stage;
        if (!stage || stage > 3 || !valid_code(v, 0))
            continue;
        if (!index->width[stage]) {
            index->first[stage] = i;
            index->width[stage] = KEY_BYTES;
        }
        if (index->width[stage] > v->code_bytes)
            index->width[stage] = v->code_bytes;
    }
    /** @brief One-based links, prepended in reverse so even collisions retain catalog order. */
    for (size_t i = n; i-- > 0;) {
        const rl_orbis_graphics *v = &index->rows[i];
        if (!v->stage || v->stage > 3 || !valid_code(v, 0))
            continue;
        size_t slot = bucket(index, v->stage, v->code);
        index->links[i].next = index->links[slot].head;
        index->links[slot].head = i + 1;
    }
    return index;
}

typedef struct {
    uint8_t bytes[CODE_CHUNK];
    size_t size;
} code_prefix;

static bool matches(const rl_orbis_pm4 *p, uint64_t pc, const rl_orbis_graphics *v, code_prefix *prefix)
{
    if (!valid_code(v, pc))
        return false;
    uint8_t bytes[CODE_CHUNK];
    size_t i = 0;
    if (prefix->size) {
        i = v->code_bytes < prefix->size ? v->code_bytes : prefix->size;
        if (memcmp(prefix->bytes, v->code, i))
            return false;
        if (i < v->code_bytes && i < CODE_CHUNK) {
            size_t n = v->code_bytes < CODE_CHUNK ? v->code_bytes : CODE_CHUNK;
            if (!rl_draw_read(p, SH_SHADER, pc, bytes, n) || memcmp(prefix->bytes, bytes, i))
                return false;
            memcpy(prefix->bytes, bytes, n);
            prefix->size = n;
            if (memcmp(bytes, v->code, n))
                return false;
            i = n;
        }
    }
    for (; i < v->code_bytes;) {
        size_t n = v->code_bytes - i;
        if (n > sizeof bytes)
            n = sizeof bytes;
        if (!rl_draw_read(p, SH_SHADER, pc + i, bytes, n) || memcmp(bytes, (const uint8_t *)v->code + i, n))
            return false;
        i += n;
    }
    return true;
}

static void issue(rl_orbis_graphics_pair *pair, const char *field)
{
    size_t used = strlen(pair->error);
    snprintf(pair->error + used, sizeof pair->error - used, "%s%s", used ? "; " : "", field);
}

static bool filled_ngg(const rl_orbis_pm4 *p, rl_orbis_primitive primitive, uint32_t flags)
{
    if (!(flags & RL_ORBIS_GS_VERTEX_PASSTHROUGH) || (flags & RL_ORBIS_VS_USER_ROUTE) ||
        (primitive != RL_ORBIS_PRIM_TRIANGLES && primitive != RL_ORBIS_PRIM_TRIANGLE_STRIP))
        return false;
    return !(rl_orbis_gfx10_polygon_mode(p, primitive) & 0x18u);
}

/** @brief GFX10 passthrough with POS0 and either POS1.z or a PARAM0.
 * Mesa d31140da radv_shader_graphics.c and ac_nir_prerast_utils.c. */
static void vertex_inputs(const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair, uint32_t ngg_flags,
                          rl_orbis_primitive primitive)
{
    if (rl_orbis_pm4_reg(p, 0xC25A))
        issue(pair, "VGT_INSTANCE_BASE_ID");
    if (rl_orbis_pm4_reg(p, 0xC24A))
        issue(pair, "GE_INDX_OFFSET");
    if (rl_orbis_pm4_reg(p, 0xA102))
        issue(pair, "VGT_INDX_OFFSET");
    uint32_t stereo = rl_orbis_pm4_reg(p, 0xA210);
    rl_orbis_primitive fill = primitive == RL_ORBIS_PRIM_RECTANGLES ? RL_ORBIS_PRIM_TRIANGLES : primitive;
    if (stereo && !(stereo == 0x04000000u && filled_ngg(p, fill, ngg_flags) &&
                    rl_orbis_local_control("AgcFilledNgg")))
        issue(pair, "PA_STEREO_CNTL");
    if (rl_orbis_pm4_reg(p, 0xC25F))
        issue(pair, "GE_STEREO_CNTL");
    if (rl_orbis_pm4_reg(p, 0xC262))
        issue(pair, "GE_USER_VGPR_EN");
}

static void vs_outputs(const rl_orbis_pm4 *p, uint32_t r2, rl_orbis_graphics_pair *pair, uint32_t flags)
{
    vertex_inputs(p, pair, 0, RL_ORBIS_PRIM_NONE);
    uint32_t param = RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW;
    /** @brief Mesa gfx103.json, radv_shader_graphics.c and ac_nir_prerast_utils.c:
     * POS1.x is point size with MISC_VEC and MISC_SIDE_BUS enabled. Only
     * filled or wireframe triangles are submitted, so size is unobserved. */
    bool point = (flags & RL_ORBIS_VS_POINT_SIZE) != 0;
    static const uint32_t controls[] = { 0, 0x00400101, 0x00400100, 0x01240000, 0x01280000, 0x012C0000 };
    uint32_t kind = (flags & RL_ORBIS_VS_CONSTANT_POS) >> 16;
    if (kind >= sizeof controls / sizeof *controls || (kind && point)) {
        issue(pair, "unsupported VS constant position requirements");
        return;
    }
    if (flags & RL_ORBIS_VS_USER_ROUTE) {
        if (kind < 3 || (flags & 0x7F000000u))
            issue(pair, "invalid VS route user SGPR");
        flags &= ~(RL_ORBIS_VS_USER_ROUTE | RL_ORBIS_VS_LAYER);
    }
    if (((flags & RL_ORBIS_VS_LAYER) && kind != 3 && kind != 5) ||
        ((flags & RL_ORBIS_VS_VIEWPORT) && kind != 4 && kind != 5))
        issue(pair, "VS route incompatible with POS1 controls");
    uint32_t layout = (flags >> 8) & 63;
    uint32_t count = layout ? layout - 1 : (flags & param ? 2 : 0);
    if ((flags & ~(param | RL_ORBIS_GS_RAW_BUFFER | RL_ORBIS_VS_PACKED | RL_ORBIS_VS_IMAGE | RL_ORBIS_VS_PARAM1 |
                   RL_ORBIS_VS_POINT_SIZE | RL_ORBIS_VS_CONSTANT_POS | RL_ORBIS_VS_LAYER | RL_ORBIS_VS_VIEWPORT |
                   RL_ORBIS_VS_DENSE_PARAMS | 0x3F00u)) ||
        ((flags & RL_ORBIS_VS_DENSE_PARAMS) && (count < 3 || count > 31 || !(flags & RL_ORBIS_VS_PARAM1) ||
                                                (flags & (RL_ORBIS_VS_PACKED | RL_ORBIS_VS_IMAGE)) || point || kind)) ||
        count > 32 || (count < 2 && (flags & RL_ORBIS_VS_PARAM1)) ||
        (!!count != !!(flags & RL_ORBIS_GS_PARAM0)) || (!count && (flags & RL_ORBIS_GS_PARAM0_ZW)) ||
        (!layout && count && (flags & param) != param))
        issue(pair, "unsupported VS requirements");
    if (r2 & ~(0x3Eu | (1u << 27)))
        issue(pair, "SPI_SHADER_PGM_RSRC2_VS");
    if (rl_orbis_pm4_reg(p, 0xA207) != (point ? 0x01210000u : controls[kind]))
        issue(pair, "PA_CL_VS_OUT_CNTL");
    if (rl_orbis_pm4_reg(p, 0xA1C2))
        issue(pair, "SPI_SHADER_IDX_FORMAT");
    if (rl_orbis_pm4_reg(p, 0xA1C3) != (point || kind ? 0x44u : 4u))
        issue(pair, "SPI_SHADER_POS_FORMAT");
    if (rl_orbis_pm4_reg(p, 0xA1B1) != (count ? (count - 1) * 2 : 0x80))
        issue(pair, "SPI_VS_OUT_CONFIG");
}

static bool valid_module(const rl_orbis_graphics *v)
{
    size_t words = v->spv_bytes / 4;
    if (!v->spv || v->spv_bytes % 4 || words < 5)
        return false;
    if (v->stage != 3 || !(v->requirements & RL_ORBIS_VS_PACKED))
        return v->spv[0] == 0x07230203;
    size_t compute = v->spv[0];
    return words >= 11 && compute >= 5 && compute <= words - 6 && v->spv[1] == 0x07230203 && v->spv[compute + 1] == 0x07230203;
}

static void ngg_outputs(const rl_orbis_pm4 *p, uint32_t r2, rl_orbis_graphics_pair *pair, uint32_t flags,
                        rl_orbis_primitive primitive)
{
    bool param = (flags & RL_ORBIS_GS_PARAM0) != 0;
    unsigned extra = (flags & RL_ORBIS_GS_EXTRA_PARAMS) >> 8;
    bool pos0_only = (flags & RL_ORBIS_GS_POS0_ONLY) != 0;
    if (pos0_only && (param || !(flags & RL_ORBIS_GS_VERTEX_PASSTHROUGH)))
        issue(pair, "NGG position-only requirements");
    if (extra && (!param || !(flags & RL_ORBIS_GS_VERTEX_PASSTHROUGH)))
        issue(pair, "NGG additional parameter requirements");
    vertex_inputs(p, pair, flags, primitive);
    uint32_t capacity = rl_orbis_pm4_reg(p, 0xA1FF);
    if (capacity < 3 || capacity > 256)
        issue(pair, "GE_MAX_OUTPUT_PER_SUBGROUP");
    uint32_t group = rl_orbis_pm4_reg(p, 0xC25B);
    if (!(group & 511))
        issue(pair, "GE_CNTL.PRIM_GRP_SIZE");
    if (((group >> 9) & 511) < 3 || ((group >> 9) & 511) > 256)
        issue(pair, "GE_CNTL.VERT_GRP_SIZE");
    if (group >> 20)
        issue(pair, "GE_CNTL reserved bits");
    uint32_t out = rl_orbis_pm4_reg(p, 0xA207);
    unsigned clip_count = (flags & RL_ORBIS_GS_CLIP_COUNT) >> 13;
    if (clip_count > 4 || (clip_count && (pos0_only || (flags & RL_ORBIS_VS_USER_ROUTE) ||
        !(flags & RL_ORBIS_GS_VERTEX_PASSTHROUGH))))
        issue(pair, "NGG clip distance requirements");
    if ((out & 0xFF) != (1u << clip_count) - 1)
        issue(pair, "PA_CL_VS_OUT_CNTL.CLIP_DIST_ENA");
    if (out & 0xFF00)
        issue(pair, "PA_CL_VS_OUT_CNTL.CULL_DIST_ENA");
    static const char *const fields[] = {
        "USE_VTX_POINT_SIZE", "USE_VTX_EDGE_FLAG", "USE_VTX_RENDER_TARGET_INDX", "USE_VTX_VIEWPORT_INDX",
        "USE_VTX_KILL_FLAG", "VS_OUT_MISC_VEC_ENA", "VS_OUT_CCDIST0_VEC_ENA", "VS_OUT_CCDIST1_VEC_ENA",
        "VS_OUT_MISC_SIDE_BUS_ENA", "USE_VTX_GS_CUT_FLAG", "USE_VTX_SHD_OBJPRIM_ID", "USE_VTX_LINE_WIDTH",
    };
    uint32_t expected = clip_count ? 0x00400000 : param || pos0_only ? 0 : 0x01240000;
    if (flags & RL_ORBIS_VS_USER_ROUTE) {
        unsigned kind = (flags & RL_ORBIS_VS_CONSTANT_POS) >> 16;
        if (kind < 3 || kind > 5 || (flags & 0x7F00FFFF) != RL_ORBIS_GS_VERTEX_PASSTHROUGH)
            issue(pair, "unsupported NGG requirements for POS1");
        expected = kind == 5 ? 0x012C0000 : kind == 4 ? 0x01280000 : 0x01240000;
    }
    uint32_t delta = out ^ expected;
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
        if (delta & (1u << (16 + i)))
            issue(pair, fields[i]);
    if (delta & (1u << 28))
        issue(pair, "PA_CL_VS_OUT_CNTL.USE_VTX_VRS_RATE");
    if (delta >> 29)
        issue(pair, "PA_CL_VS_OUT_CNTL reserved bits");
    if (rl_orbis_pm4_reg(p, 0xA1B1) != (param ? 2 * extra : 0x80))
        issue(pair, "SPI_VS_OUT_CONFIG");
    if (rl_orbis_pm4_reg(p, 0xA1C3) != (!clip_count && (param || pos0_only) ? 4 : 0x44))
        issue(pair, "SPI_SHADER_POS_FORMAT");
    if (rl_orbis_pm4_reg(p, 0xA1C2) != 1)
        issue(pair, "SPI_SHADER_IDX_FORMAT");
    if (rl_orbis_pm4_reg(p, 0xA2D3) != 1)
        issue(pair, "GE_NGG_SUBGRP_CNTL");
    if (rl_orbis_pm4_reg(p, 0xA2E4))
        issue(pair, "VGT_GS_INSTANCE_CNT");
    if (((rl_orbis_pm4_reg(p, 0x2C8A) >> 29) & 3) != 3)
        issue(pair, "GS_VGPR_COMP_CNT");
    if (((r2 >> 16) & 3) != 3)
        issue(pair, "ES_VGPR_COMP_CNT");
    if (r2 & 1)
        issue(pair, "SPI_SHADER_PGM_RSRC2_GS.SCRATCH_EN");
    if (r2 & 0xF004FFC0)
        issue(pair, "SPI_SHADER_PGM_RSRC2_GS shared VGPR, off-chip LDS, trap or exception");
}

static uint64_t checked_hash(uint64_t sum, const uint32_t *words, size_t count)
{
    for (size_t i = 0; i < count; i++)
        for (unsigned shift = 0; shift < 32; shift += 8)
            sum = (sum ^ ((words[i] >> shift) & 255)) * UINT64_C(1099511628211);
    return sum;
}

static bool checked_site_count(uint32_t version, uint32_t count)
{
    if (version == 1)
        return count <= RL_PS_SITE_LIMIT;
    return version == 2 && count > RL_PS_SITE_LIMIT && count <= RL_PS_BATCH_SITES;
}

static bool checked_profile(const rl_orbis_graphics *v)
{
    const rl_orbis_checked_pixel *t = v->checked;
    if (!t->profile)
        return !t->color_mask && !t->binding;
    if (t->profile != 1 || t->color_mask != 15 || t->data[0] != 1 || t->data[1] != 1 ||
        !valid_code(v, 0) || v->code_bytes / 4 > UINT32_MAX || v->depth_format ||
        v->requirements != RL_ORBIS_PS_DX10_CLAMP || (v->rsrc1_mode & ~(1u << 21)) != 0xC0000 ||
        (v->color_format != 4 && v->color_format != 9) || (v->ps_input_addr != 2 && v->ps_input_addr != 0x302) ||
        (v->wave_size != 32 && v->wave_size != 64))
        return false;
    const uint32_t header[] = { t->profile, t->color_mask, v->stage, v->user_sgprs, v->rsrc1_mode,
        v->ps_input_addr, v->color_format, v->depth_format, v->wave_size, v->requirements, (uint32_t)(v->code_bytes / 4) };
    uint64_t sum = checked_hash(UINT64_C(14695981039346656037), header, sizeof header / sizeof *header);
    sum = checked_hash(sum, t->data, t->words);
    sum = checked_hash(sum, v->code, v->code_bytes / 4);
    return checked_hash(sum, v->spv, v->spv_bytes / 4) == t->binding;
}

static bool checked_table(const rl_orbis_graphics *v)
{
    const uint32_t *data = v->checked->data;
    bool clamp = v->requirements & RL_ORBIS_PS_DX10_CLAMP;
    if (!data || v->checked->words < 6 || v->stage != 1 || !valid_module(v) || v->user_sgprs > 32 ||
        v->dx10_clamp_key != (clamp ? 1 + ((v->rsrc1_mode >> 21) & 1) : 0) ||
        !checked_site_count(data[0], data[1]) || data[2] || data[3] != v->spv_bytes / 4 ||
        v->checked->words != 6 + 3 * data[1])
        return false;
    for (unsigned i = 0; i < data[1]; i++) {
        const uint32_t *site = data + 4 + 3 * i;
        if (site[0] != data[4] || (site[0] & 1) || site[0] > 30 || site[0] + 2 > v->user_sgprs ||
            (site[1] & ~0xffffcu) || !site[2] || site[2] > RL_PS_WORD_LIMIT || (site[2] & (site[2] - 1)) ||
            site[1] > UINT32_MAX - 4 * site[2])
            return false;
    }
    size_t end = v->checked->words - 2;
    uint64_t sum = checked_hash(UINT64_C(14695981039346656037), data, end);
    sum = checked_hash(sum, v->spv, data[3]);
    return sum == (data[end] | ((uint64_t)data[end + 1] << 32)) && checked_profile(v);
}

static bool checked_valid(const rl_orbis_graphics *v)
{
    static rl_mutex lock = RL_MUTEX_INIT;
    rl_orbis_checked_pixel *table = v->checked;
    enum { UNCHECKED, VALID, INVALID };
    unsigned state = atomic_load_explicit(&table->state, memory_order_acquire);
    bool warn = false;
    if (state == UNCHECKED) {
        rl_mutex_lock(&lock);
        state = atomic_load_explicit(&table->state, memory_order_acquire);
        if (state == UNCHECKED) {
            state = checked_table(v) ? VALID : INVALID;
            table->owner = v;
            atomic_store_explicit(&table->state, state, memory_order_release);
            warn = state == INVALID;
        }
        rl_mutex_unlock(&lock);
    }
    if (warn || (table->owner != v && !atomic_exchange_explicit(&table->alias_reported, true, memory_order_relaxed)))
        rl_log(RL_LOG_WARN, "orbis-gfx10", "%s", invalid_checked);
    return state == VALID && table->owner == v;
}

static bool pixel_enable(const rl_orbis_pm4 *p, uint32_t inputs, const rl_orbis_graphics *ps)
{
    uint32_t flags = ps ? ps->requirements : 0;
    uint32_t ena = rl_orbis_pm4_reg(p, 0xA1B3);
    if (rl_orbis_scalar_material(ps) || (flags & (RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_TEXTURE)) == (RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_TEXTURE))
        return ena == inputs && rl_orbis_sampled_inputs(inputs);
    bool center = (flags & RL_ORBIS_PS_DECLARED_PARAMS) ||
                  ((flags & RL_ORBIS_PS_QUAD_CONTROL) && (flags & RL_ORBIS_PS_GUARDED_JOIN));
    return center ? (inputs & ~0xFFFCu) == 2 && (ena & 2) && !(ena & ~inputs) : ena == inputs;
}

static uint32_t packed_control(const rl_orbis_graphics *v, unsigned i)
{
    unsigned halves = i < 16 ? (v->packed_inputs >> (2 * i)) & 3u : 0;
    return halves ? (1u << 19) | (halves << 24) : 0;
}

static bool packed_flat_inputs(const rl_orbis_graphics *ps, unsigned count)
{
    if (!ps->flat_params)
        return true;
    bool sampled = rl_orbis_scalar_material(ps) || ((ps->requirements & RL_ORBIS_PS_ARITHMETIC) && (ps->requirements & RL_ORBIS_PS_TEXTURE));
    if ((!sampled && (!(ps->requirements & RL_ORBIS_PS_DISCARD) || (ps->flat_params & 3u) || count > 8)) ||
        count > 31 || (ps->flat_params >> count) || !(ps->requirements & RL_ORBIS_PS_PARAM1))
        return false;
    for (unsigned i = 0; i < count; ++i) {
        if (!((ps->param_channels[i / 8] >> (4 * (i % 8))) & 15u) ||
            ((ps->flat_params & (1u << i)) && packed_control(ps, i)))
            return false;
    }
    return true;
}

static bool rectangle_uv(const rl_orbis_graphics *ps, rl_orbis_primitive primitive)
{
    return primitive == RL_ORBIS_PRIM_RECTANGLES && ps->ps_input_addr == 2 && !ps->flat_params && !ps->packed_inputs &&
           ps->pixel_load_count && (ps->requirements & RL_ORBIS_PS_ARITHMETIC) &&
           (ps->requirements & RL_ORBIS_PS_DECLARED_PARAMS) == (1u << 19) && ps->param_channels[0] == 3 &&
           !ps->param_channels[1] && !ps->param_channels[2] && !ps->param_channels[3];
}

static const char *input_zero_error(uint32_t control, bool flat)
{
    if (control & (1u << 5))
        return "SPI_PS_INPUT_CNTL_0.DEFAULT_VAL";
    if (control & 31u)
        return "SPI_PS_INPUT_CNTL_0.OFFSET";
    if (!!(control & (1u << 10)) != flat)
        return "SPI_PS_INPUT_CNTL_0.FLAT_SHADE";
    if (control & (1u << 11))
        return "SPI_PS_INPUT_CNTL_0.ROTATE_PC_PTR";
    if (control & (15u << 13))
        return "SPI_PS_INPUT_CNTL_0.CYL_WRAP";
    if (control & (1u << 17))
        return "SPI_PS_INPUT_CNTL_0.PT_SPRITE_TEX";
    if (control & (1u << 18))
        return "SPI_PS_INPUT_CNTL_0.DUP";
    if (control & (1u << 19))
        return "SPI_PS_INPUT_CNTL_0.FP16_INTERP_MODE";
    if (control & (1u << 20))
        return "SPI_PS_INPUT_CNTL_0.USE_DEFAULT_ATTR1";
    if (control & (3u << 21))
        return "SPI_PS_INPUT_CNTL_0.DEFAULT_VAL_ATTR1";
    if (control & (1u << 23))
        return "SPI_PS_INPUT_CNTL_0.PT_SPRITE_TEX_ATTR1";
    if (control & (1u << 24))
        return "SPI_PS_INPUT_CNTL_0.ATTR0_VALID";
    if (control & (1u << 25))
        return "SPI_PS_INPUT_CNTL_0.ATTR1_VALID";
    if (control & (3u << 8))
        return "SPI_PS_INPUT_CNTL_0.DEFAULT_VAL";
    return control & 0xFC0010C0u ? "SPI_PS_INPUT_CNTL_0.reserved" : NULL;
}

/** @brief Require BC_OPTIMIZE_DISABLE exactly for paired center and centroid. */
static uint32_t parameter_control(const rl_orbis_pm4 *p, const rl_orbis_graphics *ps)
{
    uint32_t control = rl_orbis_pm4_reg(p, 0xA1B6) & ~0x8000u;
    uint32_t inputs = ps->ps_input_addr;
    uint32_t sampled = RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_TEXTURE;
    if (((ps->requirements & sampled) == sampled || rl_orbis_scalar_material(ps)) && ((inputs & 6) == 6 || (inputs & 0x60) == 0x60))
        control ^= 0x4000u;
    return control;
}

static bool launch_matches(const rl_orbis_pm4 *p, const rl_orbis_graphics *v, rl_orbis_primitive primitive)
{
    uint32_t flags = v->requirements;
    if (v->stage == 2) {
        rl_orbis_graphics_pair check = { 0 };
        ngg_outputs(p, rl_orbis_pm4_reg(p, 0x2C8B), &check, flags, primitive);
        return !check.error[0];
    }
    if (v->stage != 1)
        return true;
    if (!pixel_enable(p, v->ps_input_addr, v))
        return false;
    if (!(flags & (RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PERSP_PARAM0)))
        return !(flags & RL_ORBIS_PS_ARITHMETIC) || !parameter_control(p, v);
    unsigned declared = (flags & RL_ORBIS_PS_DECLARED_PARAMS) >> 19;
    unsigned count = declared ? declared : flags & RL_ORBIS_PS_PARAM1 ? 2u : 1u;
    if (parameter_control(p, v) != count)
        return false;
    unsigned last = (flags & RL_ORBIS_PS_LAST_EXTRA_PARAM) >> 24;
    for (unsigned i = 0; i <= last || (i == 1 && (flags & RL_ORBIS_PS_PARAM1)); i++) {
        if (i == 1 && !(flags & RL_ORBIS_PS_PARAM1))
            continue;
        bool flat = (flags & RL_ORBIS_PS_FLAT_PARAM0) || (v->flat_params & (1u << i));
        uint32_t control = rl_orbis_pm4_reg(p, 0xA191 + i);
        if (!i && control == 1 && rectangle_uv(v, primitive))
            continue;
        if (control != (i | (flat ? 1024u : 0u) | packed_control(v, i)))
            return false;
    }
    return true;
}

static bool module_differs(const uint32_t *a, const uint32_t *b, size_t bytes)
{
    return a != b && (!a || !b || memcmp(a, b, bytes));
}

static void ambiguous(rl_orbis_graphics_pair *pair, const rl_orbis_graphics *a, const rl_orbis_graphics *b)
{
    issue(pair, a->stage == 1 ? "ambiguous AOT shader: pixel" : a->stage == 2 ?
                "ambiguous AOT shader: NGG" : "ambiguous AOT shader: vertex");
    if (a->code_bytes != b->code_bytes)
        issue(pair, "code_bytes");
    if (a->spv_bytes != b->spv_bytes || module_differs(a->spv, b->spv, a->spv_bytes))
        issue(pair, "spv");
    if (a->param_spv_bytes != b->param_spv_bytes || module_differs(a->param_spv, b->param_spv, a->param_spv_bytes))
        issue(pair, "param_spv");
    if (a->rect_param_spv_bytes != b->rect_param_spv_bytes ||
        module_differs(a->rect_param_spv, b->rect_param_spv, a->rect_param_spv_bytes))
        issue(pair, "rect_param_spv");
    if (memcmp(a->param_channels, b->param_channels, sizeof a->param_channels))
        issue(pair, "param_channels");
    if (a->logexp_abi != b->logexp_abi)
        issue(pair, "logexp_abi");
    if (a->requirements != b->requirements)
        issue(pair, "requirements");
    if (a->dx10_clamp_key != b->dx10_clamp_key || a->rsrc1_mode != b->rsrc1_mode)
        issue(pair, "DX10_CLAMP");
    if (a->raw_quads != b->raw_quads || a->raw_pair != b->raw_pair || a->raw_base_lshift != b->raw_base_lshift ||
        a->raw_size_word != b->raw_size_word || a->raw_size_rshift != b->raw_size_rshift || a->raw_size_lshift != b->raw_size_lshift)
        issue(pair, "raw window");
    if (memcmp(a->ngg_wide, b->ngg_wide, sizeof a->ngg_wide))
        issue(pair, "NGG X8");
    if (a->formatted_fetch != b->formatted_fetch || a->tables != b->tables)
        issue(pair, "formatted_fetch/tables");
    if (a->pixel_load_count != b->pixel_load_count || a->pixel_loads != b->pixel_loads ||
        a->pixel_paths != b->pixel_paths || a->pixel_path_count != b->pixel_path_count ||
        a->pixel_predicates != b->pixel_predicates || a->pixel_predicate_count != b->pixel_predicate_count ||
        a->pixel_eval != b->pixel_eval)
        issue(pair, "pixel_loads");
    if (a->multiplier.user_pair != b->multiplier.user_pair || a->multiplier.pointer_offset != b->multiplier.pointer_offset ||
        a->multiplier.value_offset != b->multiplier.value_offset)
        issue(pair, "multiplier");
    if (a->shader_mask != b->shader_mask)
        issue(pair, "shader_mask");
    if (a->packed_inputs != b->packed_inputs)
        issue(pair, "packed_inputs");
    if (a->flat_params != b->flat_params)
        issue(pair, "flat_params");
    if (a->depth_compare_sample != b->depth_compare_sample || a->texture_explicit_lod != b->texture_explicit_lod ||
        a->unit_depth_samples != b->unit_depth_samples)
        issue(pair, "sample mode");
}

static bool select_stage(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair,
                         unsigned stage, rl_orbis_primitive primitive, const rl_orbis_graphics **plan)
{
    bool ps = stage == 1, ngg = stage == 2;
    uint32_t base = ps ? 0x2C08 : ngg ? 0x2CC8 : 0x2C48;
    uint32_t rsrc = ngg ? 0x2C8A : base + 2;
    uint32_t mode = rl_orbis_pm4_reg(p, rsrc) & 0x8FF000;
    uint32_t r2 = rl_orbis_pm4_reg(p, rsrc + 1);
    uint32_t users = ((r2 >> 1) & 31) | ((r2 >> 22) & 32);
    uint32_t inputs = ps ? rl_orbis_pm4_reg(p, 0xA1B4) : 0;
    uint32_t color = ps ? rl_orbis_pm4_reg(p, 0xA1C5) : 0;
    uint32_t stages = rl_orbis_pm4_reg(p, 0xA2D5);
    uint32_t w32 = ps ? rl_orbis_pm4_reg(p, 0xA1B6) & 0x8000 : stages & (1u << (ngg ? 22 : 23));
    uint32_t wave = w32 ? 32 : 64;
    uint64_t hi = rl_orbis_pm4_reg(p, base + 1);
    uint64_t pc = (hi << 40) | ((uint64_t)rl_orbis_pm4_reg(p, base) << 8);
    size_t start = strlen(pair->error);
    if (rl_orbis_pm4_reg(p, rsrc) & (1u << 20))
        issue(pair, "PGM_RSRC1.PRIV");
    if (rl_orbis_pm4_reg(p, rsrc) & (1u << 22))
        issue(pair, "PGM_RSRC1.DEBUG_MODE");
    if (r2 & (1u << 6))
        issue(pair, "PGM_RSRC2.TRAP_PRESENT");
    if (hi > 255)
        issue(pair, "PGM_HI");
    if (users > 32)
        issue(pair, "USER_SGPR overflow");
    uint32_t depth_format = ps ? rl_orbis_pm4_reg(p, 0xA1C4) : 0;
    if (!ps && rl_orbis_pm4_reg(p, 0xA2E5))
        issue(pair, "VGT_STRMOUT_CONFIG");
    const rl_orbis_graphics *found = NULL, *checked = NULL;
    bool invalid = false, multiple_checked = false;
    unsigned different = 0, candidates = 0;
    bool colliding = false;
    const struct rl_orbis_graphics_index *index = p->graphics_index;
    size_t count = program->graphics && hi <= 255 ? program->graphics_count : 0;
    size_t first = 0;
    /** @brief Snapshot only the first otherwise-required read for this stage. If it fails,
     * resume the linear walk after that row: shorter programs can still be readable. */
    code_prefix prefix;
    prefix.size = 0;
    if (index && index->rows == program->graphics && index->count == count) {
        if (!index->width[stage]) {
            first = count;
        } else {
            first = index->first[stage];
            const rl_orbis_graphics *v = &program->graphics[first];
            size_t n = v->code_bytes < CODE_CHUNK ? v->code_bytes : CODE_CHUNK;
            if (valid_code(v, pc) && rl_draw_read(p, SH_SHADER, pc, prefix.bytes, n)) {
                prefix.size = n;
                first = index->links[bucket(index, stage, prefix.bytes)].head - 1;
            } else {
                first++;
            }
        }
    }
    for (size_t i = first; i < count; i = prefix.size ? index->links[i].next - 1 : i + 1) {
        const rl_orbis_graphics *v = &program->graphics[i];
        if (v->stage != stage)
            continue;
        if (!matches(p, pc, v, &prefix))
            continue;
        bool clamp = ps && (v->requirements & RL_ORBIS_PS_DX10_CLAMP);
        uint32_t expected = clamp ? 1 + ((v->rsrc1_mode >> 21) & 1) : 0;
        if (!v->checked && (v->dx10_clamp_key != expected || (clamp && !v->depth_format && !v->pixel_load_count && !v->flat_params &&
            !(v->requirements & (RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_MULTIPLIER | RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_INLINE_SAMPLER)))))
            issue(pair, "quad requirements: DX10_CLAMP key");
        uint32_t keyed_mode = mode | (clamp ? rl_orbis_pm4_reg(p, rsrc) & (1u << 21) : 0);
        unsigned mismatch = (v->user_sgprs != users) | ((v->rsrc1_mode != keyed_mode) << 1) | ((v->wave_size != wave) << 2) |
                            ((v->ps_input_addr != inputs) << 3) | ((v->color_format != color) << 4);
        if (ps && (v->requirements & RL_ORBIS_PS_GUARDED_JOIN) && !(v->requirements & RL_ORBIS_PS_DISCARD)) {
            unsigned declared = (v->requirements & RL_ORBIS_PS_DECLARED_PARAMS) >> 19;
            if ((rl_orbis_pm4_reg(p, 0xA1B6) & 63) != (declared ? declared : 1u))
                mismatch |= 32;
        }
        if (mismatch) {
            different |= mismatch;
            continue;
        }
        if (v->depth_format != depth_format)
            continue;
        if (v->checked) {
            if (!checked_valid(v))
                invalid = true;
            else if (checked)
                multiple_checked = true;
            else
                checked = v;
            continue;
        }
        if (v->logexp_abi == 3 ? (!v->trig || (!ps && !ngg)) : (v->trig || (v->logexp_abi && (!ps || v->logexp_abi > 2))))
            issue(pair, "invalid AOT LOG/EXP catalog ABI");
        if (!valid_module(v))
            issue(pair, "invalid AOT module");
        if (found && !colliding) {
            colliding = true;
            if (!launch_matches(p, found, primitive)) {
                found = NULL;
                candidates = 0;
            }
        }
        if (colliding && !launch_matches(p, v, primitive))
            continue;
        if (found) {
            uint32_t common = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_PARAM1;
            uint32_t bary = rl_orbis_pm4_reg(p, 0xA1B8);
            if (ps && users == 5 && inputs == 2 && keyed_mode == 0x2C0000 && found->code_bytes == v->code_bytes &&
                (found->requirements & v->requirements & common) == common &&
                ((found->requirements ^ v->requirements) & RL_ORBIS_PS_ARITHMETIC) &&
                !!found->pixel_load_count != !!v->pixel_load_count && !(bary & ~(1u << 24))) {
                if (!!v->pixel_load_count == !bary)
                    found = v;
                continue;
            }
            ambiguous(pair, found, v);
            return false;
        }
        candidates++;
        found = v;
    }
    if (colliding && !found) {
        issue(pair, ps ? "pixel: no SPI_PS_IN_CONTROL / SPI_PS_INPUT_ENA / SPI_PS_INPUT_CNTL launch match" :
                         "NGG: no SPI_VS_OUT_CONFIG / SPI_SHADER_POS_FORMAT / PA_CL_VS_OUT_CNTL launch match");
        return false;
    }
    /** @brief PS5 AGC shader specials also select ES_STAGE_OFF for a merged
     * vertex passthrough. This is a compatibility inference, not a general
     * equivalence with the ES_STAGE_REAL used by Mesa d31140da. */
    uint32_t launch = stages & ~0xE78000u;
    bool merged = ngg && launch == 0x02002000u && candidates == 1 &&
                  (found->requirements & RL_ORBIS_GS_VERTEX_PASSTHROUGH);
    if (!ps && !merged && launch != (ngg ? 0x02002010u : 0)) {
        char field[64];
        snprintf(field, sizeof field, "VGT_SHADER_STAGES_EN=0x%08x ES_EN=%u", stages, (stages >> 3) & 3);
        issue(pair, field);
    }
    if (ps && depth_format && (depth_format != 1 || !found))
        issue(pair, "SPI_SHADER_Z_FORMAT");
    if (ps && !pixel_enable(p, inputs, found))
        issue(pair, "SPI_PS_INPUT_ENA != ADDR or missing center");
    if (candidates == 1 && users <= 32) {
        if (ps)
            pair->diagnostic_pixel = found;
        else
            pair->diagnostic_vertex = found;
    }
    if (!found && multiple_checked) {
        issue(pair, "ambiguous AOT checked pixel rows");
        return false;
    }
    if (!found && (checked || invalid)) {
        if (ps)
            pair->diagnostic_pixel = checked;
        if (plan && checked && !invalid && checked->checked->profile == 1 && !pair->error[0]) {
            *plan = checked;
            return false;
        }
        issue(pair, checked ? "checked pixel not supported yet" : invalid_checked);
        return false;
    }
    if (ngg)
        ngg_outputs(p, r2, pair, found ? found->requirements : 0, primitive);
    if (stage == 3 && found && found->requirements)
        vs_outputs(p, r2, pair, found->requirements);
    if (found && !pair->error[start]) {
        if (ps)
            pair->pixel = found;
        else
            pair->vertex = found;
        return true;
    }
    if (different & 32)
        issue(pair, "quad requirements: SPI_PS_IN_CONTROL.NUM_INTERP");
    size_t used = strlen(pair->error);
    snprintf(pair->error + used, sizeof pair->error - used,
             "%s%s: %s; %sUSER_SGPR=%u %sRSRC1_MODE=%#x %swave %sSPI_PS_INPUT_ADDR=%#x "
             "%sSPI_SHADER_COL_FORMAT=%#x",
             used ? "; " : "", found ? "unsupported state" : different ? "AOT state mismatch" : "no AOT code match",
             ps ? "pixel" : ngg ? "NGG" : "vertex", different & 1 ? "*" : "", users,
             different & 2 ? "*" : "", mode, different & 4 ? "*" : "", different & 8 ? "*" : "", inputs,
             different & 16 ? "*" : "", color);
    return false;
}

/** @brief AMD GFX10 CLEAR_STATE and GFX10.3 reset agree on these checked fields.
 * AnyPS5 queue startup and KytyPS5 barycentric state corroborate them; full register words need not match. */
static bool known_single_sample_start(unsigned reg)
{
    switch (reg) {
    case 0xA000: case 0xA010: case 0xA191: case 0xA1B8: case 0xA1C4:
    case 0xA200: case 0xA201: case 0xA203: case 0xA292: case 0xA293:
    case 0xA2DC: case 0xA2F8: case 0xA31D:
        return true;
    default:
        return false;
    }
}

/** @brief PS5 compatibility assumption, not a measured console default: start value treated as rate 1x1, no override.
 * A fullscreen workload leaves both VRS words unwritten, and AMD GFX10.3 resets both to zero.
 * The matched NGG PARAM0 form exports POS0 and parameters; its PRIM export forwards connectivity.
 * Only use this assumption for fine single-sample interpolation without other active rate sources. */
static const char *vrs_start_stop(const rl_orbis_pm4 *p, const rl_orbis_graphics_pair *pair, bool kill)
{
    uint32_t payload = rl_orbis_pm4_reg(p, 0xA2A6);
    if (payload & (1u << 6))
        return "VGT_DRAW_PAYLOAD_CNTL.EN_VRS_RATE";
    if (payload & (1u << 3))
        return "VGT_DRAW_PAYLOAD_CNTL.EN_PRIM_PAYLOAD";
    if (rl_orbis_pm4_reg(p, 0xA2AF) & (3u << 19))
        return "DB_HTILE_SURFACE.VRS_HTILE_ENCODING";
    if (rl_orbis_pm4_reg(p, 0xA010) & (1u << 29)) {
        uint32_t depth = rl_orbis_pm4_reg(p, 0xA200), surface = rl_orbis_pm4_reg(p, 0xA2AF);
        uint32_t first = p->profile->ranges[RL_PM4_CONTEXT].first;
        bool empty = !depth && !surface && rl_orbis_local_control("AgcInactiveHtile");
        bool disabled = p->written[RL_PM4_CONTEXT][0xA200 - first] && !(depth & ~0x700770u) &&
                        !(surface & ~0x50002u) && !rl_orbis_pm4_reg(p, 0xA000) &&
                        rl_orbis_local_control("AgcDisabledDepthHtile");
        if (!p->written[RL_PM4_CONTEXT][0xA2AF - first] || (!empty && !disabled))
            return "DB_Z_INFO.TILE_SURFACE_ENABLE";
    }
    uint32_t vertex = pair->vertex->requirements;
    uint32_t required = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0;
    if (kill || pair->vertex->stage != 2 || (vertex & required) != required || (vertex & RL_ORBIS_VS_USER_ROUTE) ||
        (pair->pixel->ps_input_addr != 2 && !(pair->pixel->ps_input_addr == 0x302 &&
         (pair->pixel->requirements & RL_ORBIS_PS_INLINE_SAMPLER))) || rl_orbis_pm4_reg(p, 0xA207))
        return "unwritten VRS requires NGG perspective center with no rate export";
    if (rl_orbis_pm4_reg(p, 0xC263) ||
        (!p->written[RL_PM4_UCONFIG][0xC263 - p->profile->ranges[RL_PM4_UCONFIG].first] &&
         (payload || !p->written[RL_PM4_CONTEXT][0xA2A6 - p->profile->ranges[RL_PM4_CONTEXT].first])))
        return "GE_VRS_RATE";
    return NULL;
}

/** @brief Mesa c2d46a57 gfx103.json: single-sample, fine, late-Z discard. */
static void single_sample_state(const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair, bool kill)
{
    static const struct { unsigned reg, mask; const char *name; } fields[] = {
        { 0xA292, 1, "PA_SC_MODE_CNTL_0.MSAA_ENABLE" },
        { 0xA293, 1u << 16, "PA_SC_MODE_CNTL_1.PS_ITER_SAMPLE" },
        { 0xA2F8, 7, "PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES" },
        { 0xA2F8, 7u << 20, "PA_SC_AA_CONFIG.MSAA_EXPOSED_SAMPLES" },
        { 0xA201, 7, "DB_EQAA.MAX_ANCHOR_SAMPLES" },
        { 0xA201, 7u << 4, "DB_EQAA.PS_ITER_SAMPLES" },
        { 0xA201, 7u << 8, "DB_EQAA.MASK_EXPORT_NUM_SAMPLES" },
        { 0xA201, 7u << 12, "DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES" },
        { 0xA201, 7u << 24, "DB_EQAA.OVERRASTERIZATION_AMOUNT" },
        { 0xA201, 1u << 27, "DB_EQAA.ENABLE_POSTZ_OVERRASTERIZATION" },
        { 0xA31D, 7u << 12, "CB_COLOR0_ATTRIB.NUM_SAMPLES" },
        { 0xA31D, 3u << 15, "CB_COLOR0_ATTRIB.NUM_FRAGMENTS" },
        { 0xA200, 1, "DB_DEPTH_CONTROL.STENCIL_ENABLE" },
        { 0xA200, 2, "DB_DEPTH_CONTROL.Z_ENABLE" },
        { 0xA200, 4, "DB_DEPTH_CONTROL.Z_WRITE_ENABLE" },
        { 0xA200, 8, "DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE" },
        { 0xA010, 3u << 2, "DB_Z_INFO.NUM_SAMPLES" },
        { 0xA000, UINT32_MAX, "DB_RENDER_CONTROL" },
        { 0xA203, 1, "DB_SHADER_CONTROL.Z_EXPORT_ENABLE" },
        { 0xA203, 1u << 1, "DB_SHADER_CONTROL.STENCIL_TEST_VAL_EXPORT_ENABLE" },
        { 0xA203, 1u << 2, "DB_SHADER_CONTROL.STENCIL_OP_VAL_EXPORT_ENABLE" },
        { 0xA203, 3u << 4, "DB_SHADER_CONTROL.Z_ORDER" },
        { 0xA203, 1u << 6, "DB_SHADER_CONTROL.KILL_ENABLE" },
        { 0xA203, 1u << 7, "DB_SHADER_CONTROL.COVERAGE_TO_MASK_ENABLE" },
        { 0xA203, 1u << 8, "DB_SHADER_CONTROL.MASK_EXPORT_ENABLE" },
        { 0xA203, 1u << 9, "DB_SHADER_CONTROL.EXEC_ON_HIER_FAIL" },
        { 0xA203, 1u << 10, "DB_SHADER_CONTROL.EXEC_ON_NOOP" },
        { 0xA203, 1u << 11, "DB_SHADER_CONTROL.ALPHA_TO_MASK_DISABLE" },
        { 0xA203, 1u << 12, "DB_SHADER_CONTROL.DEPTH_BEFORE_SHADER" },
        { 0xA203, 3u << 13, "DB_SHADER_CONTROL.CONSERVATIVE_Z_EXPORT" },
        { 0xA203, 1u << 15, "DB_SHADER_CONTROL.DUAL_QUAD_DISABLE" },
        { 0xA203, 1u << 16, "DB_SHADER_CONTROL.PRIMITIVE_ORDERED_PIXEL_SHADER" },
        { 0xA203, 1u << 17, "DB_SHADER_CONTROL.EXEC_IF_OVERLAPPED" },
        { 0xA203, 7u << 20, "DB_SHADER_CONTROL.POPS_OVERLAP_NUM_SAMPLES" },
        { 0xA203, 1u << 23, "DB_SHADER_CONTROL.PRE_SHADER_DEPTH_COVERAGE_ENABLE" },
        { 0xA203, ~0xF3FFF7u, "DB_SHADER_CONTROL reserved bits" },
        { 0xA2DC, 1, "DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE" },
        { 0xA019, 7, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_COMBINER_MODE" },
        { 0xA019, 3u << 4, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_X" },
        { 0xA019, 3u << 6, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_Y" },
        { 0xA019, ~0xF7u, "DB_VRS_OVERRIDE_CNTL reserved bits" },
        { 0xA212, 7, "PA_CL_VRS_CNTL.VERTEX_RATE_COMBINER_MODE" },
        { 0xA212, 7u << 3, "PA_CL_VRS_CNTL.PRIMITIVE_RATE_COMBINER_MODE" },
        { 0xA212, 7u << 6, "PA_CL_VRS_CNTL.HTILE_RATE_COMBINER_MODE" },
        { 0xA212, 7u << 9, "PA_CL_VRS_CNTL.SAMPLE_ITER_COMBINER_MODE" },
        { 0xA212, 1u << 13, "PA_CL_VRS_CNTL.EXPOSE_VRS_PIXELS_MASK" },
        { 0xA212, 1u << 14, "PA_CL_VRS_CNTL.CMASK_RATE_HINT_FORCE_ZERO" },
        { 0xA212, ~0x6FFFu, "PA_CL_VRS_CNTL reserved bits" },
        { 0xC263, UINT32_MAX, "GE_VRS_RATE" },
        { 0xA191, UINT32_MAX, "SPI_PS_INPUT_CNTL_0" },
        { 0xA1B8, ~(1u << 24), "SPI_BARYC_CNTL" },
        { 0xA1C4, UINT32_MAX, "SPI_SHADER_Z_FORMAT" },
    };
    unsigned ps = pair->pixel->requirements;
    unsigned multiplier = RL_ORBIS_PS_MULTIPLIER | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW;
    unsigned sample = RL_ORBIS_PS_PROJECTED | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER;
    /** @brief GFX10.3 Z_ORDER=1 (Mesa d31140da gfx103.json, radv_shader_graphics.c:596) can only
     * change test timing here: no depth/stencil operations, kill, shader side effects or mask export. */
    bool shifted_mrt = pair->pixel_snapshot_images && (ps & RL_ORBIS_PS_ARITHMETIC) && (ps & RL_ORBIS_PS_MRT) &&
                       rl_orbis_shifted_mrt(pair->pixel->ps_input_addr, pair->pixel->color_format);
    bool early = !kill && p->written[RL_PM4_CONTEXT][0xA203 - p->profile->ranges[RL_PM4_CONTEXT].first] &&
                 (pair->pixel->pixel_load_count || ps == multiplier || ps == sample || (ps & (RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_INLINE_SAMPLER))) &&
                 (pair->pixel->color_format == 4 || shifted_mrt || rl_orbis_center_export(pair)) &&
                 !(rl_orbis_pm4_reg(p, 0xA200) & 15) && rl_orbis_pm4_reg(p, 0xA203) == 0x10;
    bool depth = pair->pixel->depth_format == 1;
    unsigned shader = depth ? (kill ? 0x41u : 1u) : kill ? 0x40u : early ? 0x10u : 0;
    if (!depth && kill && ps == RL_ORBIS_PS_POSITION_DISCARD_MRT) {
        unsigned db = rl_orbis_pm4_reg(p, 0xA203);
        if (db != 0x40 && db != 0x1050)
            issue(pair, "position discard DB_SHADER_CONTROL");
        else if (!(rl_orbis_pm4_reg(p, 0xA200) & 15))
            shader = db;
    }
    unsigned base = ps & ~RL_ORBIS_PS_MRT;
    bool exact_discard = base == (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS) || ps == RL_ORBIS_PS_DISCARD_LOAD;
    exact_discard |= (ps & ~RL_ORBIS_PS_2D_ARRAY) == RL_ORBIS_PS_DISCARD_GRAD;
    exact_discard |= ps == RL_ORBIS_PS_DISCARD_LOD;
    exact_discard |= pair->pixel->pixel_load_count && ps == (RL_ORBIS_PS_MRT | RL_ORBIS_PS_DISCARD |
                                                           RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_DX10_CLAMP);
    bool vrs_checked = false;
    const char *vrs_stop = NULL;
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++) {
        unsigned reg = fields[i].reg;
        if (reg == 0xA191 && ((pair->pixel->flat_params & 1) || packed_control(pair->pixel, 0) ||
            ((pair->vertex->requirements & RL_ORBIS_GS_PARAM0) && rl_orbis_pm4_reg(p, reg))))
            continue;
        unsigned mask = fields[i].mask;
        if ((depth || exact_discard) && reg == 0xA200 && (mask == 2 || mask == 4))
            continue;
        unsigned expected = reg == 0xA203 ? shader : depth && reg == 0xA1C4 ? 1 : 0;
        if (reg == 0xC263 && !p->written[RL_PM4_UCONFIG][reg - p->profile->ranges[RL_PM4_UCONFIG].first] &&
            p->written[RL_PM4_CONTEXT][0xA2A6 - p->profile->ranges[RL_PM4_CONTEXT].first] && !rl_orbis_pm4_reg(p, 0xA2A6))
            continue;
        if (reg == 0xA010 && !(rl_orbis_pm4_reg(p, 0xA200) & 2))
            continue;
        rl_orbis_pm4_space space = reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
        bool written = p->written[space][reg - p->profile->ranges[space].first];
        if (!written && (reg == 0xA019 || reg == 0xA212) && !rl_orbis_pm4_reg(p, reg)) {
            if (!vrs_checked) {
                vrs_stop = vrs_start_stop(p, pair, kill);
                vrs_checked = true;
            }
            if (!vrs_stop) {
                pair->vrs_start = true;
                continue;
            }
            if (i && fields[i - 1].reg != reg)
                issue(pair, vrs_stop);
        }
        if (!written && (!known_single_sample_start(reg) || (reg == 0xA203 && (shader || shifted_mrt)))) {
            if (!i || fields[i - 1].reg != reg)
                issue(pair, "unwritten discard state");
            issue(pair, fields[i].name);
        } else if ((rl_orbis_pm4_reg(p, reg) ^ expected) & mask) {
            issue(pair, fields[i].name);
        }
    }
}

static bool plan_launch_written(const rl_orbis_pm4 *p, unsigned users)
{
    static const unsigned context[] = {
        0xA019, 0xA08E, 0xA08F, 0xA1B1, 0xA1B3, 0xA1B4, 0xA1B6, 0xA1B8, 0xA1C2, 0xA1C3,
        0xA1C4, 0xA1C5, 0xA1E0, 0xA200, 0xA202, 0xA203, 0xA207, 0xA212, 0xA2D5, 0xA31D
    };
    unsigned base = p->profile->ranges[RL_PM4_CONTEXT].first;
    for (unsigned i = 0; i < sizeof context / sizeof *context; i++)
        if (!p->written[RL_PM4_CONTEXT][context[i] - base])
            return false;
    base = p->profile->ranges[RL_PM4_SH].first;
    for (unsigned i = 0; i < 4 + users; i++)
        if (!p->written[RL_PM4_SH][0x2C08 - base + i] || (i < 4 && !p->written[RL_PM4_SH][0x2C48 - base + i]))
            return false;
    return p->written[RL_PM4_UCONFIG][0xC263 - p->profile->ranges[RL_PM4_UCONFIG].first];
}

const rl_orbis_graphics *rl_orbis_graphics_plan_checked(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                                        rl_orbis_primitive primitive)
{
    if (!program->gfx10 || p->profile != &rl_orbis_pm4_gfx10 || primitive != RL_ORBIS_PRIM_TRIANGLES ||
        (rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13)))
        return NULL;
    uint32_t r2 = rl_orbis_pm4_reg(p, 0x2C0B);
    unsigned users = ((r2 >> 1) & 31) | ((r2 >> 22) & 32);
    if (users < 2 || users > 32 || (r2 & ~(0x3Eu | (1u << 27))) || !plan_launch_written(p, users))
        return NULL;
    rl_orbis_graphics_pair pair = { 0 };
    const rl_orbis_graphics *ps = NULL;
    select_stage(program, p, &pair, 1, primitive, &ps);
    if (!ps || !select_stage(program, p, &pair, 3, primitive, NULL))
        return NULL;
    const rl_orbis_graphics *vs = pair.vertex;
    if (vs->requirements != 0x100 || vs->user_sgprs || vs->raw_pair || vs->raw_quads || vs->tables || vs->ngg_wide[0] ||
        ps->flat_params || ps->packed_inputs || ps->pixel_loads || ps->pixel_load_count || ps->pixel_store ||
        ps->write_count || ps->logexp_abi || ps->trig || ps->pixel_paths || ps->pixel_path_count ||
        ps->pixel_eval || ps->pixel_predicates || ps->pixel_predicate_count || ps->multiplier.user_pair ||
        ps->texture_explicit_lod || ps->depth_compare_sample || ps->unit_depth_samples || ps->shader_mask ||
        rl_orbis_pm4_reg(p, 0xA1B6) != (ps->wave_size == 32 ? 0x8000u : 0u) ||
        rl_orbis_pm4_reg(p, 0xA203) || rl_orbis_pm4_reg(p, 0xA202) != 0xCC0010 ||
        rl_orbis_pm4_reg(p, 0xA08E) != ps->checked->color_mask || rl_orbis_pm4_reg(p, 0xA08F) != ps->checked->color_mask ||
        rl_orbis_pm4_reg(p, 0xA1E0))
        return NULL;
    for (unsigned i = 0; i < 4; i++)
        if (ps->param_channels[i] || vs->param_channels[i])
            return NULL;
    pair.pixel = ps;
    single_sample_state(p, &pair, false);
    return pair.error[0] ? NULL : ps;
}

static bool parameter_channels(rl_orbis_graphics_pair *pair)
{
    bool live = false;
    for (unsigned i = 0; i < 32; i++) {
        uint32_t read = (pair->pixel->param_channels[i / 8] >> (4 * (i % 8))) & 15u;
        unsigned source = i == 0 && pair->rectangle_offset_one ? 1 : i;
        uint32_t write = (pair->vertex->param_channels[source / 8] >> (4 * (source % 8))) & 15u;
        if (read & ~write) {
            char field[64];
            snprintf(field, sizeof field, "PARAM%u shader reads unexported components %#x", source, read & ~write);
            issue(pair, field);
            return false;
        }
        live |= read != 0;
    }
    if (!live)
        issue(pair, "missing pixel parameter channel proof");
    return live;
}

bool rl_orbis_graphics_rectangle_parameters(rl_orbis_graphics_pair *pair)
{
    if (!parameter_channels(pair))
        return false;
    const rl_orbis_graphics *v = pair->vertex, *ps = pair->pixel;
    static const uint32_t layout[] = { 0x3f, 0, 0, 0 };
    if (v->stage != 2 || memcmp(v->param_channels, layout, sizeof layout) ||
        memcmp(ps->param_channels, layout, sizeof layout) ||
        (ps->ps_input_addr != 2 && !(ps->ps_input_addr == 0x302 && (ps->requirements & RL_ORBIS_PS_INLINE_SAMPLER))) ||
        !(ps->requirements & RL_ORBIS_PS_PERSP_PARAM0) || (ps->requirements & RL_ORBIS_PS_LAST_EXTRA_PARAM)) {
        issue(pair, "rectangle requires PARAM0 XYZW and PARAM1 XY");
        return false;
    }
    if (!v->rect_param_spv || v->rect_param_spv_bytes < 20 || v->rect_param_spv_bytes % 4 ||
        v->rect_param_spv[0] != 0x07230203) {
        issue(pair, "missing NGG rectangle parameter module");
        if (v->rect_param_error)
            issue(pair, v->rect_param_error);
        return false;
    }
    pair->rectangle_param1 = true;
    return true;
}

static bool depth_retirement(const rl_orbis_graphics *ps)
{
    return ps->depth_format == 1 && ps->ps_input_addr == 0x702 && ps->wave_size == 64 &&
           ps->requirements == (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_DX10_CLAMP) &&
           ps->rsrc1_mode == 0x2C0000 && ps->pixel_loads && ps->pixel_load_count;
}

static uint32_t snapshot_requirements(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                      rl_orbis_graphics_pair *pair, bool param)
{
    const rl_orbis_graphics *ps = pair->pixel;
    const uint32_t image_bits = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT;
    const uint32_t input = param ? RL_ORBIS_PS_PERSP_PARAM0 : RL_ORBIS_PS_NO_LIVE_INPUTS;
    const bool images = (ps->requirements & RL_ORBIS_PS_TEXTURE) != 0;
    const bool retire = (ps->requirements & RL_ORBIS_PS_DISCARD) && (ps->requirements & RL_ORBIS_PS_ARITHMETIC);
    const bool discard = !retire && (ps->requirements & RL_ORBIS_PS_DISCARD);
    if (retire && (!images || ps->pixel_path_count)) {
        issue(pair, "PS structured discard launch");
        return 0;
    }
    const bool mrt = discard && (ps->requirements & RL_ORBIS_PS_MRT);
    const bool center = param && discard;
    if (ps->flat_params && discard) {
        unsigned declared = (ps->requirements & RL_ORBIS_PS_DECLARED_PARAMS) >> 19;
        uint32_t live = 0;
        for (unsigned i = 0; i < declared; i++)
            if ((ps->param_channels[i / 8] >> (4 * (i % 8))) & 15u)
                live |= 1u << i;
        if (!center || (ps->flat_params & ~live) || !(live & ~ps->flat_params))
            issue(pair, "discard snapshot flat parameters");
    }
    const uint32_t params = center ? ps->requirements & (RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_LAST_EXTRA_PARAM |
                                                        RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1) : 0;
    const rl_orbis_indirect *record = NULL;
    if (program->indirect_count && !program->indirect)
        issue(pair, "missing indirect descriptor table");
    for (size_t i = 0; program->indirect && i < program->indirect_count; i++) {
        const rl_orbis_indirect *entry = &program->indirect[i];
        if (entry->row >= program->graphics_count)
            issue(pair, "indirect descriptor row outside catalog");
        else if (&program->graphics[entry->row] == ps) {
            if (record)
                issue(pair, "duplicate indirect descriptor row");
            record = entry;
        }
    }
    const rl_orbis_sample *samples = NULL;
    if (record && record->version == 8) {
        bool structured = rl_orbis_scalar_material(ps) || (images && (ps->requirements & RL_ORBIS_PS_ARITHMETIC));
        bool frozen = !param && ps->requirements == (RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_DX10_CLAMP);
        if (!discard && ((!structured && !frozen) || record->load_count > RL_ORBIS_STRUCTURED_IMAGES)) {
            issue(pair, "PS structured snapshot image record");
            return 0;
        }
        uint32_t limit = discard ? RL_ORBIS_SNAPSHOT_WORDS : RL_ORBIS_STRUCTURED_WORDS;
        if (!record->shadow_words || record->shadow_words > limit ||
            record->load_count > RL_ORBIS_SNAPSHOT_IMAGES || (record->load_count <= 4 && record->shadow_words <= 128) ||
            images != !!record->load_count || images != !!record->extended_samples) {
            issue(pair, "PS extended snapshot record");
            return 0;
        }
        if (!ps->pixel_loads || ps->pixel_load_count > record->shadow_words) {
            issue(pair, "PS extended snapshot load count");
            return 0;
        }
        uint32_t remaining = record->shadow_words;
        for (unsigned i = 0; i < ps->pixel_load_count; i++) {
            if (ps->pixel_loads[i].words > remaining) {
                issue(pair, "PS extended snapshot overflow");
                return 0;
            }
            remaining -= ps->pixel_loads[i].words;
        }
        if (remaining) {
            issue(pair, "PS extended snapshot size");
            return 0;
        }
        samples = record->extended_samples;
    } else if (images ? (!record || record->version != 7 || !record->load_count || record->load_count > 4 ||
                         record->extended_samples || record->shadow_words) : record != NULL) {
        issue(pair, "PS snapshot image record");
        return 0;
    } else if (record) {
        samples = record->samples;
    }
    if (record && samples) {
        for (unsigned i = 0; i < record->load_count; i++) {
            if (!discard && record->version == 8 &&
                (samples[i].allow_skipped || samples[i].constant_sampler || samples[i].literal_word3 ||
                 (ps->ps_input_addr != 2 && samples[i].dimension > 1 && samples[i].dimension != 3 &&
                  !rl_orbis_material_view(ps, &samples[i])))) {
                issue(pair, "PS structured snapshot sample");
                return 0;
            }
            if ((samples[i].image_sgpr == UINT32_MAX) != (samples[i].image_ids != NULL) ||
                (samples[i].image_ids && (samples[i].allow_skipped || samples[i].constant_sampler || samples[i].literal_word3))) {
                issue(pair, "PS snapshot computed image metadata");
                return 0;
            }
            if (samples[i].computed_sampler && (!ps->pixel_eval || samples[i].allow_skipped ||
                samples[i].constant_sampler || samples[i].literal_word3 || samples[i].inline_sampler[0] == UINT32_MAX)) {
                issue(pair, "PS snapshot computed sampler metadata");
                return 0;
            }
            if (samples[i].constant_sampler && samples[i].literal_word3) {
                issue(pair, "PS snapshot constant_sampler and literal_word3");
                return 0;
            }
            if (samples[i].constant_sampler &&
                (record->version != 7 || !(ps->requirements & RL_ORBIS_PS_ARITHMETIC) ||
                 ps->user_sgprs < 2 || ps->user_sgprs > 32 ||
                 (ps->color_format != 4 && !(ps->ps_input_addr == 0x402 && ps->color_format == 0x14)) ||
                 samples[i].dimension != 1 || samples[i].query_lod || samples[i].depth_compare))
                issue(pair, "PS constant snapshot sampler launch");
        }
    }
    pair->pixel_snapshot_images = record;
    if (ps->depth_format == 1 && !images) {
        if (record || (discard && !depth_retirement(ps)) || !ps->pixel_loads || !ps->pixel_load_count ||
            (ps->rsrc1_mode & ~(1u << 21)) != 0xC0000)
            issue(pair, "MRTZ scalar snapshot metadata");
        return ps->requirements & ~(RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_DISCARD);
    }
    if (!images && (ps->requirements & RL_ORBIS_PS_POSITION_XY)) {
        if (ps->requirements == RL_ORBIS_PS_POSITION_DISCARD_MRT) {
            if (param || record || !ps->pixel_load_count || !ps->pixel_loads || ps->wave_size != 64 ||
                (ps->rsrc1_mode & ~(1u << 21)) != 0xC0000 || (ps->ps_input_addr & ~0xC00u) != 0x302u ||
                rl_orbis_pm4_reg(p, 0xA1B3) != ps->ps_input_addr || (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
                issue(pair, "PS position discard MRT launch requirements");
            single_sample_state(p, pair, true);
            return RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_MRT;
        }
        uint32_t extra = ps->requirements & ~RL_ORBIS_PS_POSITION_XY;
        if ((extra && extra != RL_ORBIS_PS_MRT && extra != RL_ORBIS_PS_AR_TO_RG) || param ||
            !ps->pixel_load_count || !ps->pixel_loads || ps->rsrc1_mode != 0xC0000 ||
            (ps->ps_input_addr & ~0xC00u) != 0x302u || (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
            issue(pair, "PS position snapshot launch requirements");
        return ps->requirements;
    }
    bool position_query = false;
    if (discard && !param && images && ps->wave_size == 64 && record)
        for (unsigned i = 0; i < record->load_count; i++)
            position_query |= samples[i].query_lod;
    const uint32_t requirements = input | params | RL_ORBIS_PS_DX10_CLAMP | (images ? image_bits : 0) |
                                  (discard ? RL_ORBIS_PS_DISCARD : 0) | (mrt ? RL_ORBIS_PS_MRT : 0);
    if (ps->flat_params && !discard && !(ps->requirements & RL_ORBIS_PS_ARITHMETIC)) {
        if (images || !param || !ps->pixel_load_count || !ps->pixel_loads)
            issue(pair, "mixed center snapshot");
        return ps->requirements;
    }
    if (ps->requirements & RL_ORBIS_PS_ARITHMETIC) {
        unsigned count = (ps->requirements & RL_ORBIS_PS_DECLARED_PARAMS) >> 19;
        uint32_t channels = ps->param_channels[0];
        bool shifted_mrt = rl_orbis_shifted_mrt(ps->ps_input_addr, ps->color_format);
        bool layered = ps->ps_input_addr == 0x302 && ps->color_format == 4 && record && record->load_count == 2 &&
                       samples && samples[0].dimension == 5 && samples[0].inline_sampler[0] == UINT32_MAX &&
                       samples[1].dimension == 1 && samples[1].inline_sampler[0] != UINT32_MAX &&
                       !samples[0].constant_sampler && !samples[1].constant_sampler &&
                       rl_orbis_pm4_reg(p, 0xA1B3) == ps->ps_input_addr;
        bool center_export = rl_orbis_center_export(pair);
        bool scalar_only = rl_orbis_scalar_material(ps);
        bool sampled = (scalar_only || (images && record && samples)) && (ps->color_format == 4 || center_export) &&
                       rl_orbis_sampled_inputs(ps->ps_input_addr) &&
                       rl_orbis_pm4_reg(p, 0xA1B3) == ps->ps_input_addr;
        if (sampled && (ps->ps_input_addr & 0x11)) {
            for (unsigned reg = 0xA2FE; reg <= 0xA30A; reg += 4)
                if (!p->written[RL_PM4_CONTEXT][reg - p->profile->ranges[RL_PM4_CONTEXT].first] ||
                    (rl_orbis_pm4_reg(p, reg) & 255u))
                    issue(pair, "sample locations require explicit center");
        }
        if (sampled && (ps->ps_input_addr & 0x4000) &&
            ((rl_orbis_pm4_reg(p, 0xA2F8) & 0x1F000000u) ||
             (rl_orbis_pm4_reg(p, 0xA30E) & rl_orbis_pm4_reg(p, 0xA30F) & 0x10001u) != 0x10001u))
            issue(pair, "sample coverage requires normal encoding and enabled sample zero");
        for (unsigned i = 0; sampled && images && i < record->load_count; i++)
            sampled = rl_orbis_material_view(ps, &samples[i]);
        if (ps->flat_params && (!sampled || ps->flat_params >= (1u << count) - 1))
            issue(pair, "sampled mixed parameter mask");
        if (scalar_only && !sampled)
            issue(pair, "scalar material launch");
        if (retire && (!sampled || (!center_export && (ps->color_format != 4 || ps->shader_mask)))) {
            issue(pair, "PS structured discard requires compatible image views and exports");
            return 0;
        }
        bool unlinked = !count && !param && sampled && !parameter_control(p, ps);
        if ((!unlinked && (!count || !param)) || (count > 8 && !sampled) || (!images && !scalar_only) || discard ||
            !ps->pixel_load_count || !ps->pixel_loads || (ps->wave_size != 64 && !(sampled && ps->wave_size == 32)) ||
            (!layered && !shifted_mrt && !sampled && ps->ps_input_addr != 2)) {
            issue(pair, "shifted sampler launch");
            return 0;
        }
        for (unsigned i = 0; i < 32; i++) {
            unsigned mask = (ps->param_channels[i / 8] >> (4 * (i % 8))) & 15;
            if (!!mask != (i < count)) {
                issue(pair, i < count ? "shifted sampler sparse parameters" : "shifted sampler launch");
                break;
            }
        }
        uint32_t flags = RL_ORBIS_PS_ARITHMETIC | (count << 19) | (channels & 12 ? RL_ORBIS_PS_PARAM0_ZW : 0) |
                         (count > 1 ? RL_ORBIS_PS_PARAM1 : 0) | (count > 2 ? (count - 1) << 24 : 0);
        if ((images || scalar_only) && (ps->shader_mask || ps->color_format != 4) && !center_export &&
            !(shifted_mrt && (!ps->shader_mask || ps->ps_input_addr == 0x402)))
            issue(pair, "center sample export format or mask");
        if (shifted_mrt || (center_export && rl_orbis_color_count(ps->color_format) > 1)) {
            flags |= RL_ORBIS_PS_MRT;
            if (rl_orbis_pm4_reg(p, 0xA1B3) != ps->ps_input_addr)
                issue(pair, "shifted MRT SPI_PS_INPUT_ENA");
        }
        if (retire)
            flags |= RL_ORBIS_PS_DISCARD;
        if (scalar_only || (images && record && rl_orbis_sampled_inputs(ps->ps_input_addr)))
            flags |= ps->requirements & RL_ORBIS_PS_QUAD_CONTROL;
        uint32_t expected = unlinked ? requirements & ~RL_ORBIS_PS_NO_LIVE_INPUTS : requirements;
        if (ps->requirements != (expected | flags))
            issue(pair, "shifted sampler requirements");
        return ps->requirements & ~(image_bits | RL_ORBIS_PS_MRT | RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_DISCARD);
    }
    /** @brief Mesa gfx103.json: PERSP_CENTER_ENA supplies unused I/J;
     * FRONT_FACE_ALL_BITS cannot affect a shader without a face input. */
    bool dead_center = !param && !images && !discard && ps->ps_input_addr == 2 &&
                       rl_orbis_pm4_reg(p, 0xA1B3) == 2 && rl_orbis_pm4_reg(p, 0xA1B8) == (1u << 24);
    bool single_color = center && ((ps->color_format == 1 && ps->shader_mask == 1) ||
                                   (ps->color_format == 4 && (ps->shader_mask == 3 || ps->shader_mask == 15)));
    if (ps->requirements != requirements || !ps->pixel_load_count || !ps->pixel_loads ||
        (!mrt && !single_color && ps->color_format != (discard ? 9u : 4u)) ||
        (center ? (ps->ps_input_addr & ~0x1c00u) != 0x2302u || !(params & RL_ORBIS_PS_DECLARED_PARAMS) ||
                  rl_orbis_pm4_reg(p, 0xA1B3) != ps->ps_input_addr :
                  ps->ps_input_addr != (param || dead_center ? 2u : 0u) && !(position_query && ps->ps_input_addr == 0x100)) ||
        (!discard && ps->wave_size != 64) || (ps->rsrc1_mode & ~(1u << 21)) != 0xC0000 ||
        (!center && (ps->param_channels[0] != (param ? 3u : 0u) || ps->param_channels[1] || ps->param_channels[2] || ps->param_channels[3])) ||
        (rl_orbis_pm4_reg(p, 0xA1B8) & ~(discard || dead_center ? 1u << 24 : 0)) ||
        (!param && (rl_orbis_pm4_reg(p, 0xA1B6) & ~(discard ? 0x8000u : 0))))
        issue(pair, "PS snapshot launch requirements");
    if (param)
        parameter_channels(pair);
    single_sample_state(p, pair, discard);
    if (center && mrt && rl_orbis_color_count(ps->color_format) == 1)
        issue(pair, "unsupported multiple render targets");
    return (param ? input : 0) | params | (mrt && !center ? RL_ORBIS_PS_MRT : 0);
}

static void position_raster(const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair, rl_orbis_primitive primitive)
{
    static const struct { unsigned reg, mask; const char *name; } unsupported[] = {
        { 0xA204, 3u << 26, "depth clamp PA_CL_CLIP_CNTL.ZCLIP_DISABLE" },
        { 0xA292, 1, "MSAA PA_SC_MODE_CNTL_0.MSAA_ENABLE" },
        { 0xA293, 1u << 16, "MSAA PA_SC_MODE_CNTL_1.PS_ITER_SAMPLE" },
        { 0xA2F8, 7 | (7u << 20), "MSAA PA_SC_AA_CONFIG" },
        { 0xA201, 0x0f007777, "MSAA DB_EQAA" },
        { 0xA31D, (7u << 12) | (3u << 15), "MSAA CB_COLOR0_ATTRIB" },
        { 0xA010, 3u << 2, "MSAA DB_Z_INFO.NUM_SAMPLES" },
        { 0xA207, 1u << 28, "coarse shading PA_CL_VS_OUT_CNTL.USE_VTX_VRS_RATE" },
        { 0xA2A6, (1u << 3) | (1u << 6), "coarse shading VGT_DRAW_PAYLOAD_CNTL" },
        { 0xA2AF, 3u << 19, "coarse shading DB_HTILE_SURFACE.VRS_HTILE_ENCODING" },
        { 0xA019, UINT32_MAX, "coarse shading DB_VRS_OVERRIDE_CNTL" },
        { 0xA212, UINT32_MAX, "coarse shading PA_CL_VRS_CNTL" },
        { 0xC263, UINT32_MAX, "coarse shading GE_VRS_RATE" },
    };
    if (primitive != RL_ORBIS_PRIM_TRIANGLES && primitive != RL_ORBIS_PRIM_TRIANGLE_STRIP)
        issue(pair, "PS position primitive is not a triangle or triangle strip");
    rl_orbis_raster raster = { 0 };
    const char *error = rl_orbis_gfx10_polygon(p, rl_orbis_gfx10_polygon_mode(p, primitive), &raster);
    if (error)
        issue(pair, error);
    else if (raster.wireframe)
        issue(pair, "PS position wireframe");
    for (size_t i = 0; i < sizeof unsupported / sizeof *unsupported; i++)
        if (rl_orbis_pm4_reg(p, unsupported[i].reg) & unsupported[i].mask)
            issue(pair, unsupported[i].name);
    if (!p->written[RL_PM4_UCONFIG][0xC263 - p->profile->ranges[RL_PM4_UCONFIG].first] &&
        (!p->written[RL_PM4_CONTEXT][0xA2A6 - p->profile->ranges[RL_PM4_CONTEXT].first] ||
         rl_orbis_pm4_reg(p, 0xA2A6)))
        issue(pair, "PS position needs explicit fine GE_VRS_RATE or zero VGT_DRAW_PAYLOAD_CNTL");
}

static void pixel_write_state(const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair, rl_orbis_primitive primitive)
{
    const rl_orbis_graphics *v = pair->pixel, *vs = pair->vertex;
    if (v->pixel_eval || v->pixel_paths || v->pixel_path_count)
        issue(pair, "pixel atomic snapshot paths");
    if (v->raw_pair || v->raw_quads || v->formatted_fetch || v->tables || v->ngg_wide[0] || v->logexp_abi)
        issue(pair, "pixel atomic buffer inputs");
    if (v->pixel_store || v->pixel_load_count || v->pixel_loads || v->pixel_predicates || v->pixel_predicate_count ||
        v->color_format || v->depth_format || v->shader_mask || v->requirements != RL_ORBIS_PS_POSITION_XY ||
        v->ps_input_addr != 0x302 || v->wave_size != 64 || v->rsrc1_mode != 0xC0000 || v->user_sgprs > 32 ||
        rl_orbis_pm4_reg(p, 0xA1B3) != 0x302 || rl_orbis_pm4_reg(p, 0xA1B6) || rl_orbis_pm4_reg(p, 0xA08E) ||
        rl_orbis_pm4_reg(p, 0xA08F) || rl_orbis_pm4_reg(p, 0xA203) || (rl_orbis_pm4_reg(p, 0xA200) & 15))
        issue(pair, "pixel atomic requires colorless wave64 XY without reads or tests");
    if (vs->stage != 3 || vs->requirements || vs->raw_quads || vs->raw_pair || vs->ngg_wide[0] || vs->tables ||
        vs->formatted_fetch || vs->write_count || primitive != RL_ORBIS_PRIM_TRIANGLES)
        issue(pair, "pixel atomic requires triangles without vertex memory");
    if (rl_orbis_pm4_reg(p, 0xA30E) != UINT32_MAX || rl_orbis_pm4_reg(p, 0xA30F) != UINT32_MAX)
        issue(pair, "pixel atomic PA_SC_AA_MASK");
    position_raster(p, pair, primitive);
    single_sample_state(p, pair, false);
    if (v->write_count > sizeof v->writes / sizeof *v->writes) {
        issue(pair, "pixel atomic storage view limit");
        return;
    }
    for (unsigned i = 0; i < v->write_count; i++) {
        const rl_orbis_pixel_write *w = &v->writes[i];
        if (w->op < 1 || w->op > 4 || w->dim != 1 || w->width != 32 || w->binding != 4 + RL_ORBIS_SNAPSHOT_IMAGES + i ||
            w->sgpr % 4 || w->sgpr > 24 || w->sgpr + 8 > v->user_sgprs)
            issue(pair, "pixel atomic descriptor contract");
        for (unsigned j = 0; j < i; j++)
            if (w->sgpr < v->writes[j].sgpr + 8 && v->writes[j].sgpr < w->sgpr + 8)
                issue(pair, "pixel atomic descriptor alias");
    }
}

const char *rl_orbis_graphics_select_draw(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                          rl_orbis_primitive primitive, rl_orbis_graphics_pair *pair)
{
    *pair = (rl_orbis_graphics_pair){ 0 };
    if (!program->gfx10 || p->profile != &rl_orbis_pm4_gfx10)
        return "not a GFX10 draw";
    unsigned stage = rl_orbis_pm4_reg(p, 0xA2D5) & (1u << 13) ? 2 : 3;
    bool pixel = select_stage(program, p, pair, 1, primitive, NULL);
    bool vertex = select_stage(program, p, pair, stage, primitive, NULL);
    if (pixel && vertex) {
        /** @brief Mesa gfx103.json and radv_shader_graphics.c: PARAM0 offset
         * zero, PARAM1 offset one, perspective center enabled only. */
        uint32_t gs = pair->vertex->requirements, ps = pair->pixel->requirements;
        unsigned ngg_params = stage == 2 ? 1 + ((gs & RL_ORBIS_GS_EXTRA_PARAMS) >> 8) : 0;
        if (stage == 2)
            gs &= ~RL_ORBIS_GS_EXTRA_PARAMS;
        bool param = (gs & RL_ORBIS_GS_PARAM0) != 0;
        unsigned enabled = pair->vertex->param_channels[0] & 15u;
        if (stage == 2 && pair->vertex->tables && param && enabled && enabled != 3 && enabled != 15) {
            if (primitive != RL_ORBIS_PRIM_TRIANGLES)
                issue(pair, "partial NGG PARAM0 requires triangles");
            parameter_channels(pair);
        }
        if (pair->pixel->depth_format == 1 && (rl_orbis_pm4_reg(p, 0xA200) & 6) != 6)
            issue(pair, "MRTZ 32_R requires DB_DEPTH_CONTROL.Z_ENABLE and Z_WRITE_ENABLE");
        bool sampled_z = pair->pixel->depth_format == 1 && (ps & RL_ORBIS_PS_TEXTURE);
        if (pair->pixel->unit_depth_samples && !sampled_z)
            issue(pair, "MRTZ sample range without depth output");
        if (sampled_z) {
            if (!(ps & RL_ORBIS_PS_ARITHMETIC) || !pair->pixel->pixel_loads || !pair->pixel->pixel_load_count ||
                pair->pixel->pixel_store || primitive == RL_ORBIS_PRIM_RECTANGLES)
                issue(pair, "MRTZ sampled launch");
            uint32_t cb = rl_orbis_pm4_reg(p, 0xA202);
            if (pair->pixel->color_format ? cb != 0xCC0010 : ((cb && cb != 0xCC0000) || rl_orbis_pm4_reg(p, 0xA08F)))
                issue(pair, "MRTZ sampled color control or mask");
        }
        if (pair->pixel->depth_format == 1 && !sampled_z) {
            bool retire = depth_retirement(pair->pixel);
            bool depth_kill = ps == (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS);
            uint32_t depth_inputs = ps & ~(RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_QUAD_CONTROL);
            if ((ps & RL_ORBIS_PS_QUAD_CONTROL) && (pair->pixel->wave_size != 64 || pair->pixel->ps_input_addr != 0x302))
                issue(pair, "MRTZ lane-zero broadcast needs wave64 center XY");
            bool center = depth_inputs == RL_ORBIS_PS_PERSP_PARAM0 ||
                          depth_inputs == (RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW);
            if ((!center && depth_inputs != RL_ORBIS_PS_NO_LIVE_INPUTS) ||
                ((ps & RL_ORBIS_PS_DISCARD) && !depth_kill && !retire) ||
                (retire && rl_orbis_pm4_reg(p, 0xA1B6)) ||
                (depth_kill && (pair->pixel->ps_input_addr != 0x302 ||
                 pair->pixel->rsrc1_mode != 0xC0000 || pair->pixel->wave_size != 64 || rl_orbis_pm4_reg(p, 0xA1B6))) ||
                (pair->pixel->ps_input_addr != 0x302 && pair->pixel->ps_input_addr != 0x702) ||
                rl_orbis_pm4_reg(p, 0xA1B3) != pair->pixel->ps_input_addr ||
                pair->pixel->color_format || pair->pixel->shader_mask ||
                (rl_orbis_pm4_reg(p, 0xA1B6) & ~0x8001u) ||
                (center && (pair->pixel->rsrc1_mode & ~(1u << 21)) != 0xC0000))
                issue(pair, "MRTZ 32_R depth-only launch");
            ps = depth_inputs;
            uint32_t cb = rl_orbis_pm4_reg(p, 0xA202);
            if (cb && cb != 0xCC0000)
                issue(pair, "MRTZ 32_R requires CB_COLOR_CONTROL.MODE disabled");
            if (rl_orbis_pm4_reg(p, 0xA08F))
                issue(pair, "MRTZ 32_R requires CB_SHADER_MASK zero");
            if (primitive == RL_ORBIS_PRIM_RECTANGLES)
                issue(pair, "MRTZ 32_R rectangle draw");
            position_raster(p, pair, primitive);
            single_sample_state(p, pair, depth_kill || retire);
        }
        bool snapshot = pair->pixel->pixel_load_count || pair->pixel->pixel_loads;
        if (rl_orbis_packed_z(pair->pixel)) {
            if (snapshot || param || pair->pixel->depth_format || pair->pixel->color_format != 4 ||
                pair->pixel->rsrc1_mode != 0xC0000 || (rl_orbis_pm4_reg(p, 0xA1B6) & ~0x8000u) ||
                rl_orbis_pm4_reg(p, 0xA1B3) != 0x402 || rl_orbis_pm4_reg(p, 0xA08F) != 15)
                issue(pair, "packed position Z launch");
            position_raster(p, pair, primitive);
            single_sample_state(p, pair, false);
        }
        if (pair->pixel->write_count)
            pixel_write_state(p, pair, primitive);
        if (pair->pixel->pixel_store) {
            const rl_orbis_graphics *v = pair->pixel;
            if (snapshot || param || pair->vertex->raw_quads || pair->vertex->raw_pair || pair->vertex->ngg_wide[0] || pair->vertex->tables ||
                (stage == 3 && (pair->vertex->requirements & RL_ORBIS_VS_IMAGE)) ||
                ps != RL_ORBIS_PS_POSITION_XY || v->ps_input_addr != 0x302 || v->wave_size != 64 ||
                (v->color_format && v->color_format != 4) || v->rsrc1_mode != 0xC0000 ||
                (rl_orbis_pm4_reg(p, 0xA1B6) & ~0x8000u) || rl_orbis_pm4_reg(p, 0xA08E) ||
                rl_orbis_pm4_reg(p, 0xA08F) || rl_orbis_pm4_reg(p, 0xA203))
                issue(pair, "pixel store requires unordered colorless coverage without depth");
            single_sample_state(p, pair, false);
        }
        if (snapshot && (ps & RL_ORBIS_PS_GUARDED_JOIN) && !(ps & RL_ORBIS_PS_DISCARD)) {
            if (!pair->pixel->pixel_loads || !pair->pixel->pixel_load_count || !(ps & RL_ORBIS_PS_QUAD_CONTROL))
                issue(pair, "guarded quad scalar snapshot metadata");
            snapshot = false;
        }
        if (snapshot && ps == RL_ORBIS_PS_POSITION_DISCARD_MRT)
            position_raster(p, pair, primitive);
        if (snapshot)
            ps = snapshot_requirements(program, p, pair, param);
        pair->rectangle_offset_one = stage == 2 && param && ngg_params >= 2 && pair->pixel_snapshot_images &&
                                     rectangle_uv(pair->pixel, primitive) && rl_orbis_pm4_reg(p, 0xA191) == 1;
        if ((ps & RL_ORBIS_PS_MULTIPLIER) && !(ps & (RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_DISCARD))) {
            if (ps != (RL_ORBIS_PS_MULTIPLIER | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW) ||
                (pair->pixel->rsrc1_mode & ~(1u << 21)) != 0xC0000 || pair->pixel->color_format != 4 ||
                pair->pixel->ps_input_addr != 2)
                issue(pair, "PS multiplier requirements");
            single_sample_state(p, pair, false);
            ps &= ~(RL_ORBIS_PS_MULTIPLIER | RL_ORBIS_PS_DX10_CLAMP);
        }
        bool arithmetic = (ps & RL_ORBIS_PS_ARITHMETIC) != 0;
        if (arithmetic) {
            const uint32_t allowed = RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_DECLARED_PARAMS |
                                     RL_ORBIS_PS_LAST_EXTRA_PARAM | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM1 |
                                     RL_ORBIS_PS_PARAM0_ZW;
            bool shifted_mrt = snapshot && (pair->pixel->requirements & RL_ORBIS_PS_MRT) &&
                               rl_orbis_shifted_mrt(pair->pixel->ps_input_addr, pair->pixel->color_format);
            if (shifted_mrt || (snapshot && pair->pixel->ps_input_addr != 2 && rl_orbis_sampled_inputs(pair->pixel->ps_input_addr)))
                position_raster(p, pair, primitive);
            bool unlinked = snapshot && !param && (pair->pixel_snapshot_images || rl_orbis_scalar_material(pair->pixel)) &&
                            ps == (RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP);
            if ((ps & ~allowed) || (!unlinked && (!(ps & RL_ORBIS_PS_DECLARED_PARAMS) || !(ps & RL_ORBIS_PS_PERSP_PARAM0))) ||
                (pair->pixel->rsrc1_mode & ~(1u << 21)) != 0xC0000 ||
                (!shifted_mrt && !rl_orbis_center_export(pair) && pair->pixel->color_format != 4)) {
                issue(pair, "PS arithmetic requirements");
            } else {
                single_sample_state(p, pair, snapshot && (pair->pixel->requirements & RL_ORBIS_PS_DISCARD));
                ps &= ~(RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP);
            }
        }
        arithmetic |= snapshot && (ps & RL_ORBIS_PS_DECLARED_PARAMS);
        unsigned declared = (ps & RL_ORBIS_PS_DECLARED_PARAMS) >> 19;
        unsigned last = (ps & RL_ORBIS_PS_LAST_EXTRA_PARAM) >> 24;
        uint32_t flat = pair->pixel->flat_params;
        if (flat && !(snapshot && (pair->pixel->requirements & (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_ARITHMETIC)))) {
            ps &= ~RL_ORBIS_PS_DX10_CLAMP;
            uint32_t mixed = RL_ORBIS_PS_DX10_CLAMP | RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_LAST_EXTRA_PARAM |
                             RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM1 | RL_ORBIS_PS_PARAM0_ZW;
            if (declared < 3 || last + 1 != declared || flat >= (1u << declared) - 1 ||
                (pair->pixel->requirements & ~mixed) || !(ps & RL_ORBIS_PS_PARAM1) ||
                pair->pixel->color_format != 9 || (pair->pixel->rsrc1_mode & ~(1u << 21)) != 0xC0000 ||
                pair->pixel->ps_input_addr != 2 || pair->pixel->wave_size != 64)
                issue(pair, "mixed center requirements");
            single_sample_state(p, pair, false);
        }
        uint32_t quad_signature = RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_GUARDED_JOIN;
        uint32_t quad_inputs = ps & (RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1 | RL_ORBIS_PS_LAST_EXTRA_PARAM);
        bool wide_quad = (ps & quad_signature) == quad_signature && !(ps & RL_ORBIS_PS_DISCARD) && quad_inputs;
        if (wide_quad) {
            const rl_orbis_graphics *v = pair->pixel;
            unsigned end = last ? last : !!(ps & RL_ORBIS_PS_PARAM1);
            if (stage != 2 || flat || primitive == RL_ORBIS_PRIM_RECTANGLES ||
                !!(v->param_channels[0] & 12) != !!(ps & RL_ORBIS_PS_PARAM0_ZW) ||
                (!!end != !!(ps & RL_ORBIS_PS_PARAM1)))
                issue(pair, "quad requirements: dense NGG perspective parameters");
            for (unsigned i = 0; i < 32; i++) {
                unsigned mask = (v->param_channels[i / 8] >> (4 * (i % 8))) & 15u;
                if (!!mask != (i <= end)) {
                    issue(pair, "quad requirements: sparse or missing parameter channels");
                    break;
                }
            }
            if (!declared)
                declared = 1;
        }
        if (pair->pixel->packed_inputs) {
            const rl_orbis_graphics *v = pair->pixel;
            bool sampled = rl_orbis_scalar_material(v) || ((v->requirements & RL_ORBIS_PS_ARITHMETIC) && (v->requirements & RL_ORBIS_PS_TEXTURE));
            if (!snapshot || !arithmetic || !packed_flat_inputs(v, declared) ||
                primitive != RL_ORBIS_PRIM_TRIANGLES || stage != 2 || v->dx10_clamp_key != 2 ||
                !declared || last != (declared > 2 ? declared - 1 : 0) ||
                (!sampled && (declared < 3 || declared > 8 || (v->packed_inputs & 15u))) ||
                (declared < 16 && (v->packed_inputs >> (2 * declared))))
                issue(pair, "FP16 interpolation requires dense NGG triangles");
        }
        bool linked = arithmetic || flat || wide_quad;
        if (wide_quad || ((declared || last) && !(ps & ~(RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_LAST_EXTRA_PARAM |
                                                        RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM1 | RL_ORBIS_PS_PARAM0_ZW)))) {
            if (!wide_quad)
                ps &= ~(RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_LAST_EXTRA_PARAM);
            if (!declared || !(ps & RL_ORBIS_PS_PERSP_PARAM0) ||
                (last && last < 2) || last >= declared || ((ps & RL_ORBIS_PS_PARAM1) && declared < 2) ||
                (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
                issue(pair, "extended center launch");
            if (last && (stage == 2 ? !linked || ngg_params <= last :
                                      !(gs & RL_ORBIS_VS_DENSE_PARAMS) || ((gs >> 8) & 63) <= last + 1))
                issue(pair, "missing dense VS parameters");
            for (unsigned i = 2; i <= last; i++) {
                if (rl_orbis_pm4_reg(p, 0xA191 + i) != (i | (((flat >> i) & 1u) << 10) | packed_control(pair->pixel, i))) {
                    char field[32];
                    snprintf(field, sizeof field, "SPI_PS_INPUT_CNTL_%u", i);
                    issue(pair, field);
                }
            }
            bool channels = !linked || stage != 2 || parameter_channels(pair);
            if (channels && linked && stage == 2 && (last || (ps & RL_ORBIS_PS_PARAM1) || pair->rectangle_offset_one)) {
                const rl_orbis_graphics *v = pair->vertex;
                if (!v->param_spv || v->param_spv_bytes < 20 || v->param_spv_bytes % 4 || v->param_spv[0] != 0x07230203) {
                    issue(pair, "missing NGG parameter module");
                    if (v->param_error)
                        issue(pair, v->param_error);
                } else {
                    pair->use_param_spv = true;
                }
            }
        }
        uint32_t projected = RL_ORBIS_PS_PROJECTED | RL_ORBIS_PS_PERSP_PARAM0;
        uint32_t texture = RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER;
        uint32_t signature = ps & ~RL_ORBIS_PS_PARAM0_ZW;
        if (signature == projected || signature == (projected | texture)) {
            unsigned format = pair->pixel->color_format;
            if (pair->pixel->rsrc1_mode != 0xC0000 || (format != 9 && format != 4) ||
                (signature != projected && (format != 4 || pair->pixel->user_sgprs != 12)))
                issue(pair, "projected pixel requirements");
            single_sample_state(p, pair, false);
            ps &= ~(RL_ORBIS_PS_PROJECTED | texture);
        }
        if (ps == (RL_ORBIS_PS_QUAD_PERMUTE | RL_ORBIS_PS_PERSP_PARAM0)) {
            single_sample_state(p, pair, false);
            if (rl_orbis_pm4_reg(p, 0xA1B8) || pair->pixel->rsrc1_mode != 0xC0000)
                issue(pair, "quad permutation raster state");
            ps = RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_PERSP_PARAM0;
        }
        bool discard = (ps & RL_ORBIS_PS_DISCARD) != 0;
        uint32_t discard_base = ps & ~RL_ORBIS_PS_MRT;
        if (ps == RL_ORBIS_PS_DISCARD_LOD) {
            const rl_orbis_graphics *v = pair->pixel;
            if (v->user_sgprs < 12 || (v->ps_input_addr && v->ps_input_addr != 0x100) ||
                v->color_format != 9 || v->rsrc1_mode != 0xC0000 || v->wave_size != 64 ||
                rl_orbis_pm4_reg(p, 0xA1B6) || (rl_orbis_pm4_reg(p, 0xA200) & 6) == 4)
                issue(pair, "pixel discard IMAGE_GET_LOD exact launch");
            single_sample_state(p, pair, true);
            ps = RL_ORBIS_PS_NO_LIVE_INPUTS;
        } else if ((ps & ~RL_ORBIS_PS_2D_ARRAY) == RL_ORBIS_PS_DISCARD_GRAD) {
            const rl_orbis_graphics *v = pair->pixel;
            if (v->user_sgprs < 12 || (v->ps_input_addr && v->ps_input_addr != 0x100) ||
                v->color_format != 9 || (v->rsrc1_mode & ~(1u << 21)) != 0xC0000 ||
                (rl_orbis_pm4_reg(p, 0xA1B6) & ~0x8000u) || (rl_orbis_pm4_reg(p, 0xA200) & 6) == 4)
                issue(pair, "pixel discard IMAGE_SAMPLE_D exact launch");
            single_sample_state(p, pair, true);
            ps = RL_ORBIS_PS_NO_LIVE_INPUTS;
        } else if (discard_base == (RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS) || ps == RL_ORBIS_PS_DISCARD_LOAD) {
            const rl_orbis_graphics *v = pair->pixel;
            bool mrt = (ps & RL_ORBIS_PS_MRT) != 0;
            if (v->depth_compare_sample && (ps != RL_ORBIS_PS_DISCARD_LOAD || v->user_sgprs < 12))
                issue(pair, "pixel discard IMAGE_SAMPLE_C_LZ requires twelve inline descriptor words");
            if (!v->depth_compare_sample && ps == RL_ORBIS_PS_DISCARD_LOAD && v->user_sgprs < 8)
                issue(pair, "pixel discard IMAGE_LOAD requires eight inline image words");
            unsigned inputs = v->depth_compare_sample ? v->ps_input_addr & ~(1u << 8) : v->ps_input_addr;
            if (inputs || (!mrt && v->color_format != 9) || v->rsrc1_mode != 0xC0000 ||
                rl_orbis_pm4_reg(p, 0xA1B6) || (rl_orbis_pm4_reg(p, 0xA200) & 6) == 4)
                issue(pair, "pixel discard exact launch");
            single_sample_state(p, pair, true);
            ps = RL_ORBIS_PS_NO_LIVE_INPUTS | (ps & RL_ORBIS_PS_MRT);
        } else if ((ps & ~RL_ORBIS_PS_DX10_CLAMP) == (RL_ORBIS_PS_QUAD_CONTROL | RL_ORBIS_PS_POSITION_XY)) {
            const rl_orbis_graphics *v = pair->pixel;
            if (param || v->ps_input_addr != 0x302 || v->user_sgprs != 4 || v->color_format != 4 ||
                v->wave_size != 64 || (v->rsrc1_mode & ~(1u << 21)) != 0xC0000 ||
                rl_orbis_pm4_reg(p, 0xA1B6) || (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
                issue(pair, "position quad requirements");
            single_sample_state(p, pair, false);
            ps = 0;
        } else if (discard || (ps & RL_ORBIS_PS_QUAD_CONTROL)) {
            const rl_orbis_graphics *v = pair->pixel;
            bool joined = discard || (ps & RL_ORBIS_PS_GUARDED_JOIN);
            unsigned required = RL_ORBIS_PS_PERSP_PARAM0 | (discard ? RL_ORBIS_PS_DISCARD : RL_ORBIS_PS_QUAD_CONTROL);
            if (joined)
                required |= RL_ORBIS_PS_GUARDED_JOIN | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER |
                            RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_DX10_CLAMP;
            bool mrt = joined && !discard && (ps & RL_ORBIS_PS_MRT);
            if (mrt && rl_orbis_color_count(v->color_format) > 1)
                required |= RL_ORBIS_PS_MRT;
            if (joined && !discard && declared > 1)
                required |= declared << 19;
            if (wide_quad)
                required |= quad_inputs;
            uint32_t vertex_flags = wide_quad ? gs & ~RL_ORBIS_GS_PARAM0_ZW : gs;
            if ((joined ? ps : ps & ~RL_ORBIS_PS_DX10_CLAMP) != required || !param ||
                vertex_flags != (RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0))
                issue(pair, ps & RL_ORBIS_PS_GUARDED_JOIN ? "quad requirements; guarded perspective requirements" : "quad requirements");
            /** @brief Mesa gfx103.json: FRONT_FACE_ALL_BITS has no consumer with
             * only PERSP_CENTER_ENA. Keep all interpolation controls at zero. */
            if (discard && ps == required)
                single_sample_state(p, pair, true);
            else if (joined && (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
                issue(pair, "quad SPI_BARYC_CNTL");
            if (discard ? v->user_sgprs < 2u || v->user_sgprs > 32u : joined ? v->user_sgprs < 2u : v->user_sgprs != 4u)
                issue(pair, "quad USER_SGPR");
            if (v->wave_size != 64)
                issue(pair, "quad wave");
            if ((v->rsrc1_mode & ~(1u << 21)) != 0xC0000)
                issue(pair, "quad RSRC1_MODE");
            unsigned colors = rl_orbis_color_count(v->color_format);
            if (mrt ? colors < 2 || v->color_format != (0x44444444u >> (4 * (8 - colors))) :
                      v->color_format != (joined ? 4u : 9u))
                issue(pair, "quad SPI_SHADER_COL_FORMAT");
            ps = RL_ORBIS_PS_PERSP_PARAM0 | (wide_quad ? quad_inputs & ~RL_ORBIS_PS_LAST_EXTRA_PARAM : 0);
        }
        bool inline_multi = false, inline_indexed = false, indexed_pair = false, layered = false;
        bool dense_sampler = false, inline_center = false;
        if (ps & RL_ORBIS_PS_INLINE_SAMPLER) {
            const rl_orbis_graphics *v = pair->pixel;
            size_t records = 0;
            unsigned version = 0;
            for (size_t i = 0; program->indirect && i < program->indirect_count; i++) {
                const rl_orbis_indirect *entry = &program->indirect[i];
                if (entry->row < program->graphics_count && &program->graphics[entry->row] == v) {
                    inline_center |= entry->version == 2 && !(ps & RL_ORBIS_PS_PARAM1);
                    ++records;
                    version = entry->version;
                    inline_multi |= entry->version == 3;
                    inline_indexed |= entry->version == 4 || entry->version == 5 || entry->version == 6;
                    layered |= entry->version == 5;
                    indexed_pair |= entry->version == 6;
                }
            }
            dense_sampler = inline_indexed && !layered && !indexed_pair && declared >= 3 && declared <= 8;
            if (dense_sampler) {
                if (stage != 2 || ngg_params < declared ||
                    (primitive != RL_ORBIS_PRIM_TRIANGLES && primitive != RL_ORBIS_PRIM_TRIANGLE_STRIP) ||
                    (declared < 8 && v->param_channels[0] >> (4 * declared)))
                    issue(pair, "indexed sampler requires dense NGG parameters");
                for (unsigned i = 2; i < declared; i++)
                    if (rl_orbis_pm4_reg(p, 0xA191 + i) != i)
                        issue(pair, "indexed sampler SPI_PS_INPUT_CNTL");
                ps &= ~RL_ORBIS_PS_DECLARED_PARAMS;
            }
            const uint32_t source = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_DX10_CLAMP |
                                    RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT;
            bool native_center = !inline_center && !dense_sampler && v->param_channels[0] == 0xFFu && v->local_native_center &&
                                 records == 1 && (version == 2 || version == 4 || version == 5) &&
                                 stage == 2 && ngg_params == 2 && filled_ngg(p, primitive, gs) &&
                                 rl_orbis_local_control("AgcFilledNgg");
            uint32_t params = inline_center ? 0 : RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1;
            uint32_t channels = inline_center ? 3u : inline_multi || indexed_pair ? 0xFFu : 0x3Fu;
            if (ps != (source | RL_ORBIS_PS_PERSP_PARAM0 | params) ||
                !param || (v->user_sgprs != (inline_indexed ? 5u : 2u) && !(inline_center && v->user_sgprs == 4)) ||
                v->wave_size != 64 ||
                (v->rsrc1_mode & ~(1u << 21)) != 0xC0000 || v->ps_input_addr != (layered ? 0x302u : 2u) ||
                (layered && v->rsrc1_mode != 0x2C0000) || v->color_format != 4 ||
                (!dense_sampler && !native_center && v->param_channels[0] != channels) ||
                v->param_channels[1] || v->param_channels[2] || v->param_channels[3] ||
                (inline_center ? (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)) : rl_orbis_pm4_reg(p, 0xA1B8) != (1u << 24)) ||
                rl_orbis_pm4_reg(p, 0xA203) != 0x10)
                issue(pair, "inline sampler two-parameter launch");
            single_sample_state(p, pair, false);
            ps &= ~source;
        }
        if (ps & RL_ORBIS_PS_GUARDED_JOIN) {
            const rl_orbis_graphics *v = pair->pixel;
            uint32_t format = v->color_format;
            bool mrt = format > 15;
            while (format > 15 && ((format & 15) == 4 || (format & 15) == 1))
                format >>= 4;
            if (format != 4 && format != 1)
                issue(pair, "guarded perspective SPI_SHADER_COL_FORMAT");
            if ((declared || v->color_format != 4) && (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
                issue(pair, "guarded perspective SPI_BARYC_CNTL");
            if (v->ps_input_addr == 0x302 || v->ps_input_addr == 0x402) {
                position_raster(p, pair, primitive);
                if (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24))
                    issue(pair, "guarded position SPI_BARYC_CNTL");
            }
            if ((v->ps_input_addr != 2 && v->ps_input_addr != 0x302 && v->ps_input_addr != 0x402) ||
                rl_orbis_pm4_reg(p, 0xA1B3) != v->ps_input_addr)
                issue(pair, "guarded perspective SPI_PS_INPUT_ADDR or ENA");
            if (declared == 1 || ps != (RL_ORBIS_PS_GUARDED_JOIN | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_TEXTURE |
                       RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT | (declared << 19) | (mrt ? RL_ORBIS_PS_MRT : 0)) ||
                gs != (RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0) || !param)
                issue(pair, "guarded perspective requirements");
            if (v->user_sgprs < 2)
                issue(pair, "guarded perspective USER_SGPR");
            if (v->wave_size != 64 || v->rsrc1_mode != 0xC0000)
                issue(pair, "guarded perspective wave or RSRC1_MODE");
            ps = RL_ORBIS_PS_PERSP_PARAM0;
        }
        if (ps & RL_ORBIS_PS_MRT) {
            if (rl_orbis_color_count(pair->pixel->color_format) == 1)
                issue(pair, "unsupported multiple render targets");
            ps &= ~RL_ORBIS_PS_MRT;
        }
        uint32_t mode = ps & (RL_ORBIS_PS_FLAT_PARAM0 | RL_ORBIS_PS_PERSP_PARAM0);
        if (param != !!mode || (!param && ((ps & RL_ORBIS_PS_PARAM0_ZW) || (gs & RL_ORBIS_GS_PARAM0_ZW))))
            issue(pair, "mismatched PARAM0 stages");
        bool second = (ps & RL_ORBIS_PS_PARAM1) != 0;
        bool inline_ngg = !inline_center && !snapshot && stage == 2 && (pair->pixel->requirements & RL_ORBIS_PS_INLINE_SAMPLER);
        if (inline_ngg && (ngg_params == 2 || dense_sampler)) {
            if (!inline_multi && primitive == RL_ORBIS_PRIM_RECTANGLES) {
                rl_orbis_graphics_rectangle_parameters(pair);
            } else if (parameter_channels(pair)) {
                const rl_orbis_graphics *v = pair->vertex;
                if (!v->param_spv || v->param_spv_bytes < 20 || v->param_spv_bytes % 4 || v->param_spv[0] != 0x07230203)
                    issue(pair, "missing NGG parameter module");
                else
                    pair->use_param_spv = true;
            }
        }
        bool missing_ngg = inline_ngg ? !dense_sampler && ngg_params != 2 : !linked || ngg_params < 2;
        if (second && (!param || (stage == 2 ? missing_ngg : !(gs & RL_ORBIS_VS_PARAM1))))
            issue(pair, "PARAM1 missing");
        if (param) {
            if ((stage == 2 && !(gs & RL_ORBIS_GS_VERTEX_PASSTHROUGH)) || (ps & ~(mode | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1)) ||
                (mode != RL_ORBIS_PS_FLAT_PARAM0 && mode != RL_ORBIS_PS_PERSP_PARAM0))
                issue(pair, "PARAM0 requirements");
            if ((ps & RL_ORBIS_PS_PARAM0_ZW) && !(gs & RL_ORBIS_GS_PARAM0_ZW))
                issue(pair, "PARAM0_ZW missing");
            uint32_t packed0 = packed_control(pair->pixel, 0);
            const char *input = input_zero_error(rl_orbis_pm4_reg(p, 0xA191) ^ packed0,
                                                  mode == RL_ORBIS_PS_FLAT_PARAM0 || (flat & 1));
            if (input && !(pair->rectangle_offset_one && pair->use_param_spv))
                issue(pair, input);
            uint32_t control1 = mode == RL_ORBIS_PS_FLAT_PARAM0 || (flat & 2) ? 1025u : 1u;
            if (second && rl_orbis_pm4_reg(p, 0xA192) != (control1 | packed_control(pair->pixel, 1)))
                issue(pair, "SPI_PS_INPUT_CNTL_1");
            if (parameter_control(p, pair->pixel) != (declared ? declared : second ? 2u : 1u))
                issue(pair, "SPI_PS_IN_CONTROL");
            bool guarded_join = !discard && (pair->pixel->requirements & RL_ORBIS_PS_GUARDED_JOIN);
            if (!declared && !guarded_join && !pair->pixel->depth_format && pair->pixel->ps_input_addr != (discard ? 0x2002u : layered ? 0x302u : 2u))
                issue(pair, "PARAM0 SPI_PS_INPUT_ADDR");
        }
    }
    if (!pixel || !vertex || pair->error[0]) {
        pair->pixel = pair->vertex = NULL;
        return pair->error;
    }
    if (pair->vrs_start && !atomic_exchange_explicit(&vrs_start_logged, true, memory_order_relaxed))
        rl_log(RL_LOG_WARN, "orbis-gfx10", "assuming unwritten PS5 VRS start state is 1x1 with no override");
    return NULL;
}

#ifdef RL_ORBIS_PIX1_DIAGNOSTIC
#include "pix1.h"

const char *rl_orbis_graphics_pix1(const rl_orbis_program *program, const rl_orbis_pm4 *p,
                                   const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_draw *draw,
                                   const rl_pix1_request *request, rl_pix1_link *out)
{
    if (!program || !program->gfx10 || !p || p->profile != &rl_orbis_pm4_gfx10 || !draw || !request || !out)
        return "PIX1 selector evidence";
    rl_orbis_graphics_pair pair = { 0 };
    if (select_stage(program, p, &pair, 1, draw->primitive, NULL))
        return "PIX1 ordinary pixel";
    static const char absent[] = "no AOT code match: pixel;", mismatch[] = "AOT state mismatch: pixel;";
    if (pair.diagnostic_pixel || (strncmp(pair.error, absent, sizeof absent - 1) &&
                                  strncmp(pair.error, mismatch, sizeof mismatch - 1)))
        return "PIX1 ordinary refusal";
    pair = (rl_orbis_graphics_pair){ 0 };
    if (!select_stage(program, p, &pair, 3, draw->primitive, NULL))
        return "PIX1 vertex selection";
    return rl_pix1_match(p, packet, draw, pair.vertex, request, out);
}
#endif
