/** @file resources.h
 * @brief Private tail of draw.c in the authored harness. */
#include "plan.h"

_Static_assert((unsigned)SHADOW_WORDS == RL_FAST_PS_WORDS, "legacy PS snapshot extent");
_Static_assert((unsigned)MAX_SAMPLED == RL_FAST_PS_IMAGES, "legacy PS bindings");

static bool fast_ps_written(const rl_orbis_pm4 *p, unsigned reg)
{
    rl_orbis_pm4_space space = reg < 0xA000 ? RL_PM4_SH : reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
    return p->written[space][reg - p->profile->ranges[space].first] != 0;
}

/** @brief Require explicit fine state instead of invoking the producer-dependent VRS start inference. */
static const char *fast_ps_state(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d)
{
    static const unsigned launch[] = { 0x2C08, 0x2C09, 0x2C0A, 0x2C0B, 0xA08E, 0xA08F, 0xA191,
        0xA1B3, 0xA1B4, 0xA1B6, 0xA1B8, 0xA1C4, 0xA1C5, 0xA202, 0xA203 };
    static const unsigned zero[] = { 0xA000, 0xA010, 0xA019, 0xA1E0, 0xA200, 0xA201, 0xA207, 0xA212,
        0xA292, 0xA293, 0xA2A6, 0xA2AF, 0xA2DC, 0xA2F8, 0xA31D, 0xC263 };
    for (unsigned i = 0; i < sizeof launch / sizeof *launch; ++i)
        if (!fast_ps_written(p, launch[i]))
            return "PS launch unwritten";
    for (unsigned i = 0; i < sizeof zero / sizeof *zero; ++i)
        if (!fast_ps_written(p, zero[i]) || rl_orbis_pm4_reg(p, zero[i]))
            return "PS sample state";
    if (d->primitive != RL_ORBIS_PRIM_TRIANGLES || !d->count || d->count % 3 || d->instances != 1 || d->restart ||
        d->raster.provoking_last || d->raster.wireframe || d->raster.discard || d->raster.depth_clamp ||
        d->depth.test || d->depth.write || d->depth.stencil_test || d->depth.stencil_write || d->depth.bounds || d->depth.extra_layers)
        return "PS raster";
    const rl_orbis_color *c = d->color;
    if (c->format != RL_ORBIS_RGBA8 || c->write_mask != 15 || c->blend || c->srgb || c->dcc_bytes ||
        c->image.mode || c->image.bytes_per_pixel != 4 || rl_orbis_pm4_reg(p, 0xA08E) != 15 ||
        rl_orbis_pm4_reg(p, 0xA08F) != 15 || rl_orbis_pm4_reg(p, 0xA202) != 0xCC0010)
        return "PS target";
    for (unsigned i = 0; i < 8; ++i)
        if (c[i].extra_layers || (i && (c[i].image.bytes_per_pixel || c[i].write_mask)))
            return "PS attachments";
    return NULL;
}

static bool fast_ps_rows(const rl_ps_inputs *inputs, rl_ps_input_kind kind, const rl_orbis_attachment *a)
{
    if (!a->width || !a->height || a->height > RL_PS_INPUT_RANGES || a->width > a->pitch / 4 ||
        a->height > a->storage_rows || a->address >= (UINT64_C(1) << 48) ||
        (uint64_t)a->pitch * a->height > (UINT64_C(1) << 48) - a->address)
        return false;
    for (unsigned y = 0; y < a->height; ++y) {
        const uint8_t *copy;
        rl_ps_input key = { kind, a->address + (uint64_t)y * a->pitch, a->width * 4 };
        if (rl_ps_inputs_get(inputs, key, &copy))
            return false;
    }
    return true;
}

static const char *fast_ps_pack(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                                const rl_orbis_pm4_draw *d, rl_fast_ps_plan *out)
{
    const char *stop = fast_ps_state(p, d);
    if (stop)
        return stop;
    rl_orbis_graphics_pair pair;
    stop = rl_fast_ps_choose(program, p, &pair);
    if (stop)
        return stop;
    const rl_orbis_graphics *ps = pair.pixel;
    out->rsrc1 = rl_orbis_pm4_reg(p, 0x2C0A);
    out->rsrc2 = rl_orbis_pm4_reg(p, 0x2C0B);
    if (out->rsrc2 & ~(0x3Eu | (1u << 27)))
        return "PS resources";
    out->enable = rl_orbis_pm4_reg(p, 0xA1B3);
    out->address = rl_orbis_pm4_reg(p, 0xA1B4);
    out->control = rl_orbis_pm4_reg(p, 0xA1B6);
    out->barycentric = rl_orbis_pm4_reg(p, 0xA1B8);
    out->parameter = rl_orbis_pm4_reg(p, 0xA191);
    out->shader_mask = rl_orbis_pm4_reg(p, 0xA08F);
    out->target_mask = rl_orbis_pm4_reg(p, 0xA08E);
    out->db = rl_orbis_pm4_reg(p, 0xA203);
    if (out->db != ((ps->requirements & RL_ORBIS_PS_DISCARD) ? 0x40u : 0u))
        return "PS kill";
    if (ps->shader_mask && ps->shader_mask != out->shader_mask)
        return "PS export mask";
    if (!writable_stages)
        return "PS graphics stores";
    const uint32_t fp = RL_DRAW_VK12 | RL_DRAW_RTE | RL_DRAW_PRESERVE;
    if (pair.pixel_snapshot_images && (!shader_int64 || (draw_features & fp) != fp))
        return "PS sampled FP";
    if (!logexp_matches(ps->spv, ps->spv_bytes, ps->logexp_abi))
        return "PS math ABI";
    for (unsigned i = 0; i < ps->user_sgprs; ++i) {
        if (!fast_ps_written(p, 0x2C0C + i))
            return "PS user unwritten";
        out->written |= 1u << i;
        out->users[i] = rl_orbis_pm4_reg(p, 0x2C0C + i);
        out->abi[1][i] = out->users[i];
    }
    check_targets(p, k, d, 1);
    if (p->error[0])
        return "PS target layout";
    uint32_t count = 0, raw = 0;
    bool direct = ps->requirements == (RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_TEXTURE);
    if (ps->pixel_load_count && !rl_orbis_pixel_snapshot(p, k, d, &pair, out->abi[1], out->textures, out->shadow, &count))
        return "PS snapshot";
    if (count > RL_FAST_PS_IMAGES || (count && direct))
        return "PS binding capacity";
    if (direct)
        sampled_image(p, k, out->abi[1], d, out->textures, false, false);
    if (p->error[0] || p->isolated_draw->stop)
        return "PS descriptors";
    if (!rl_orbis_draw_window(p, k, d, ps, out->abi[1], &raw) || raw)
        return "PS window";
    out->inputs = p->isolated_draw->inputs;
    for (unsigned i = 0; i < (direct ? 1u : count); ++i) {
        const rl_orbis_texture *t = out->textures + i;
        if (t->image.mode || t->image.bytes_per_pixel != 4 || t->sampled_format != VK_FORMAT_R8G8B8A8_UNORM ||
            t->depth != 1 || t->mip_levels > 1 || t->dcc_base || t->internal_zero || t->block_format || t->anisotropy > 1 ||
            t->volume || t->array || t->line || t->face_stride || t->depth_compare || !texture_lod_fixed(t))
            return "PS texture layout";
        if (!fast_ps_rows(out->inputs, RL_PS_TEXTURE, &t->image))
            return "PS texture bytes";
    }
    if (!fast_ps_rows(out->inputs, RL_PS_COLOR, &d->color[0].image))
        return "PS seed bytes";
    out->row = ps;
    out->draw = *d;
    out->programs = (rl_orbis_draw_programs){ .pixel = ps->spv, .pixel_bytes = ps->spv_bytes,
        .device = rl_vkdev(), .abi = out->abi, .texture = direct || count ? out->textures : NULL,
        .texture_count = count, .texture_version = pair.pixel_snapshot_images ? pair.pixel_snapshot_images->version : 0,
        .fragment_shadow = ps->pixel_load_count ? out->shadow : NULL, .logexp_abi = ps->logexp_abi, .trig = ps->trig };
    return NULL;
}

const char *rl_fast_ps_derive(const rl_orbis_program *program, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k,
                              const rl_orbis_pm4_draw *draw, rl_fast_ps_plan *out)
{
    if (!out)
        return "PS output";
    *out = (rl_fast_ps_plan){ 0 };
    if (!program || !program->gfx10 || !k || !draw || !p || p->profile != &rl_orbis_pm4_gfx10 || p->error[0] ||
        !p->ordered_memory || !p->read || p->write || p->versioned_input || !p->isolated_draw ||
        !p->isolated_draw->replay || p->isolated_draw->stop || !p->isolated_draw->inputs || !rl_vkdev())
        return "PS replay state";
    const char *stop = fast_ps_pack(program, p, k, draw, out);
    if (stop)
        *out = (rl_fast_ps_plan){ 0 };
    return stop;
}
