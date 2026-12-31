/** @file choose.h
 * @brief Private tail of graphics.c in the authored harness. */
#include "plan.h"

const char *rl_fast_ps_choose(const rl_orbis_program *program, const rl_orbis_pm4 *p, rl_orbis_graphics_pair *pair)
{
    *pair = (rl_orbis_graphics_pair){ 0 };
    if (!select_stage(program, p, pair, 1, RL_ORBIS_PRIM_TRIANGLES, NULL) || pair->error[0] || p->isolated_draw->stop)
        return "PS selection";
    const rl_orbis_graphics *ps = pair->pixel;
    if (ps->pixel_store || ps->write_count || ps->depth_format || ps->depth_compare_sample || ps->unit_depth_samples)
        return "PS effects";
    if (ps->packed_inputs || ps->flat_params || ps->param_channels[1] || ps->param_channels[2] || ps->param_channels[3] ||
        ps->multiplier.user_pair || ps->tables || ps->ngg_wide[0] || ps->formatted_fetch || ps->local_native_center)
        return "PS mixed requirements";
    uint32_t req = ps->requirements;
    bool flat = req == RL_ORBIS_PS_FLAT_PARAM0;
    if (parameter_control(p, ps) != (unsigned)flat || rl_orbis_pm4_reg(p, 0xA191) != (flat ? 1024u : 0u) ||
        ps->param_channels[0] != (unsigned)flat || (rl_orbis_pm4_reg(p, 0xA1B8) & ~(1u << 24)))
        return "PS interpolation";
    const uint32_t material = RL_ORBIS_PS_ARITHMETIC | RL_ORBIS_PS_DX10_CLAMP;
    const uint32_t images = RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT;
    const uint32_t kill = RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_DX10_CLAMP;
    bool snapshot = req == material || req == (material | images);
    if (!!ps->pixel_load_count != (snapshot || req == kill) || !!ps->pixel_loads != !!ps->pixel_load_count ||
        (!ps->pixel_load_count && (ps->pixel_paths || ps->pixel_path_count || ps->pixel_eval || ps->pixel_predicates || ps->pixel_predicate_count)))
        return "PS snapshot metadata";
    if (snapshot || req == kill) {
        if (ps->pixel_load_count > RL_FAST_PS_WORDS)
            return "PS shadow capacity";
        unsigned available = RL_FAST_PS_WORDS;
        for (unsigned i = 0; i < ps->pixel_load_count; ++i) {
            if (ps->pixel_loads[i].words > available)
                return "PS shadow capacity";
            available -= ps->pixel_loads[i].words;
        }
        if (ps->wave_size != 64 || (ps->rsrc1_mode & ~(1u << 21)) != 0xc0000 || ps->shader_mask ||
            ps->color_format != (snapshot ? 4u : 9u) || ps->ps_input_addr != (snapshot ? 2u : 0u))
            return "PS snapshot profile";
        /** @brief Only the unlinked arithmetic branch returns before the vertex-dependent sample checks. */
        if (snapshot) {
            if (snapshot_requirements(program, p, pair, false) != material || pair->error[0] ||
                (pair->pixel_snapshot_images && (pair->pixel_snapshot_images->version != 7 ||
                 pair->pixel_snapshot_images->load_count > RL_FAST_PS_IMAGES)))
                return "PS snapshot metadata";
        } else if (program->indirect_count) {
            return "PS discard descriptor";
        }
    } else if (req == (RL_ORBIS_PS_POSITION_XY | RL_ORBIS_PS_TEXTURE)) {
        if (ps->user_sgprs < 12 || ps->ps_input_addr != 0x302 || ps->color_format != 4)
            return "PS private texture";
    } else if (flat || !req || req == RL_ORBIS_PS_NO_LIVE_INPUTS) {
        if (ps->ps_input_addr != (flat ? 2u : 0u) || (ps->color_format != 9 && ps->color_format != 4))
            return "PS input profile";
    } else {
        return "PS unsupported requirements";
    }
    return NULL;
}
