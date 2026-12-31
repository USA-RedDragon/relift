/** @file fast_unit_pixel.c
 * @brief Join a sealed POS0 reader to a separately checked ordinary PS. */
#include "fast_unit_pixel_internal.h"
#include <string.h>

/** @brief The uncompressed center subset of graphics.rs::perspective.
 * Binding already checked the complete payload and reachable length. */
static const char *smooth_reads(const rl_orbis_graphics *p, const rl_fast_unit_pixel_reads *reads, uint32_t count)
{
    uint32_t flags = RL_ORBIS_PS_PERSP_PARAM0;
    if (reads->channels[0] & 12)
        flags |= RL_ORBIS_PS_PARAM0_ZW;
    if (count >= 2)
        flags |= RL_ORBIS_PS_PARAM1;
    if (count > 2)
        flags |= (count << 19) | ((count - 1) << 24);
    if (p->requirements != flags || p->flat_params)
        return "PS flags";
    const uint32_t *code = p->code;
    size_t end = p->code_bytes / 4 - 3;
    if (code[0] != 0xbefc0300u || end < 3 || !(end & 1) || code[end] != 0xf800180fu || code[end + 2] != 0xbf810000u)
        return "unit pixel smooth body";
    uint32_t channels[4] = { 0 };
    bool defined[256] = { false };
    for (size_t i = 1; i < end; i += 2) {
        uint32_t word = code[i], attr = (word >> 10) & 63, dst = (word >> 18) & 255;
        if ((word & 0xfc0300ffu) != 0xc8000000u || attr >= count || dst < 2 || code[i + 1] != (word | 0x10001u))
            return "unit pixel smooth pair";
        channels[attr / 8] |= 1u << (4 * (attr % 8) + ((word >> 8) & 3));
        defined[dst] = true;
    }
    for (unsigned i = 0; i < 4; ++i)
        if (!defined[(code[end + 1] >> (8 * i)) & 255])
            return "PS undefined source";
    const uint32_t absent[4] = { 0 };
    if (memcmp(channels, reads->channels, sizeof channels) ||
        (memcmp(p->param_channels, absent, sizeof absent) && memcmp(p->param_channels, channels, sizeof channels)))
        return "unit pixel smooth reads";
    return NULL;
}

const char *rl_fast_unit_pixel(rl_fast_unit_pixel_link link, rl_fast_unit_pixel_reads reads,
                               const struct rl_fast_unit_event_token *event, rl_fast_pair_input draw)
{
    if (!event || link.event != event || reads.event != event)
        return "unit pixel event";
    if (draw.version != RL_FAST_PAIR_VERSION || draw.complete != 1 || draw.unknown ||
        draw.profile != RL_FAST_PS_CATALOG || draw.match || draw.pixel_count != 1 || draw.pin_count != 1)
        return "unit pixel schema";
    const rl_fast_candidate *c = link.candidate;
    const rl_orbis_graphics *p = draw.pixel;
    if (!c || c != draw.candidate || !reads.pin || reads.pin != draw.pins || !p || p != reads.pin->pixel)
        return "unit pixel identity";
    if (c->version != 1 || c->stage != 2 || c->wave_size != 64 || c->subgroup != 1 || c->idx_format != 1 ||
        c->pos_format != 4 || c->vs_out_cntl || c->link_key[1] || draw.clip)
        return "unit pixel geometry";
    if (c->link_key[2] != c->link_key[5])
        return "unit pixel extra outputs";
    if (link.count != draw.input_count || link.count > 31)
        return "input count";
    if (link.packed || p->packed_inputs)
        return "unit pixel packing";
    if (link.provoking_last || draw.raster.provoking_last)
        return "provoking vertex";
    if (draw.reader.data != c->reader.data || draw.reader.count != c->reader.count)
        return "unit pixel reader";
    if (draw.fragment.data != p->spv || p->spv_bytes % 4 || draw.fragment.count != p->spv_bytes / 4)
        return "unit pixel fragment";
    if (p->stage != 1 || p->wave_size != 64 || p->user_sgprs || p->rsrc1_mode != 0xc0000 || p->dx10_clamp_key ||
        draw.rsrc1 != p->rsrc1_mode || draw.rsrc2 || draw.input_addr != (link.count ? 2u : 0u) ||
        draw.input_addr != draw.input_ena || p->ps_input_addr != draw.input_addr || draw.baryc)
        return "pixel launch";
    if (draw.int64 != 1 || draw.fragment_atomics != 1 || draw.private_abi != 1)
        return "PS capability";
    const char *why = rl_fast_unit_pixel_layout(&draw, &reads, link.store);
    if (why)
        return why;
    if (memcmp(link.controls, draw.controls, sizeof link.controls))
        return "unit pixel controls";
    return link.count && !reads.flat ? smooth_reads(p, &reads, link.count) : NULL;
}
