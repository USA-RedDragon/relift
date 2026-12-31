/** @file fast_pair.c
 * @brief Pair sealed FAST and pixel emissions before any resource access. */
#include "fast_unit_draw_internal.h"
#include "fast_unit_pixel_internal.h"

#include <string.h>

static const char *raster_state(const rl_fast_pair_input *d)
{
    const rl_orbis_raster *r = &d->raster;
    if (d->topology != RL_ORBIS_PRIM_TRIANGLES || d->reversed || d->restart || d->base_vertex ||
        d->first_index || d->first_instance)
        return "triangle order";
    if (d->primitive_id)
        return "primitive ID";
    if (d->samples != 1 || d->sample_mask != 1 || d->sample_shading || d->alpha_to_coverage)
        return "samples";
    if (d->effects || d->queries || d->streamout || d->predication || d->logic_op)
        return "effects";
    if (r->provoking_last)
        return "provoking vertex";
    if (r->clockwise)
        return "winding";
    if (r->cull_front || r->cull_back)
        return "culling";
    if (!r->viewport_enabled || !r->w0_format || r->x != 0 || r->y != 0 || !d->width || !d->height ||
        d->width > 16384 || d->height > 16384 || r->width != (float)d->width || r->height != (float)d->height ||
        r->min_depth != 0 || r->max_depth != 1 || d->viewport_index)
        return "viewport";
    if (r->left || r->top || r->right != d->width || r->bottom != d->height)
        return "scissor";
    if (!r->dx_clip || r->wireframe || r->discard || r->depth_clamp || r->bias_constant != 0 ||
        r->bias_slope != 0 || d->vrs)
        return "raster";
    if (d->depth || d->stencil || d->depth_format || d->pixel->depth_format)
        return "depth";
    if (d->colors != 1 || d->color_format != 9 || d->target_mask != 15 || d->shader_mask != 15 ||
        d->pixel->color_format != 9 || d->unorm8 != 1 || d->blend || d->srgb || d->swap_rb || d->layer ||
        d->pixel->shader_mask != (d->profile == RL_FAST_PS_CATALOG ? 0u : 15u))
        return "color";
    return NULL;
}

static bool effects(const rl_orbis_graphics *p)
{
    for (unsigned i = 0; i < 8; ++i)
        if (p->typed_end[i])
            return true;
    for (unsigned i = 0; i < 7; ++i) {
        if (p->ngg_wide[i])
            return true;
        for (unsigned j = 0; j < 5; ++j)
            if (p->raw_extra[i][j])
                return true;
    }
    for (unsigned i = 0; i < 2; ++i) {
        const rl_orbis_pixel_write *w = &p->writes[i];
        if (w->sgpr || w->binding || w->op || w->width || w->dim)
            return true;
    }
    return p->pixel_store || p->write_count || p->store_pair || p->store_offset || p->checked || p->packed_inputs ||
           p->logexp_abi || p->trig || p->tables || p->pixel_load_count || p->pixel_loads || p->pixel_predicates ||
           p->pixel_predicate_count || p->pixel_eval || p->pixel_paths || p->pixel_path_count || p->param_spv ||
           p->param_spv_bytes || p->param_error || p->rect_param_spv || p->rect_param_spv_bytes || p->rect_param_error ||
           p->raw_pair || p->raw_base_lshift || p->raw_size_word || p->raw_size_lshift || p->raw_size_rshift ||
           p->raw_quads || p->formatted_fetch || p->multiplier.user_pair || p->multiplier.pointer_offset ||
           p->multiplier.value_offset || p->local_native_center || p->texture_explicit_lod || p->depth_compare_sample ||
           p->unit_depth_samples;
}

/** @brief The 2048-word bound covers originals beyond the former 260-word
 * fixture limit, including the 1176-word measured maximum. No guest reads. */
static const char *binding(const rl_fast_pair_input *d, const rl_fast_ps_pin **result)
{
    if (!d->pins || !d->pin_count || d->pin_count > 1024)
        return "PS pins";
    const uint32_t *h = d->header.data;
    if (!h || d->header.count < 24 || d->header.count > 1024 || h[0] != 0x34333231 || h[1] != 24 ||
        h[4] || h[5] || ((h[22] >> 16) & 255) != 1 || h[16] != 4 * d->header.count)
        return "PS header";
    if (!d->original.data || d->original.count < 4 || d->original.count > 2048 || h[17] != 4 * d->original.count)
        return "PS extent";
    const rl_fast_ps_pin *found = NULL;
    for (size_t i = 0; i < d->pin_count; ++i) {
        const rl_fast_ps_pin *pin = &d->pins[i];
        if (!pin->header.data || !pin->payload.data)
            return "PS pins";
        if (pin->header.count != d->header.count || pin->payload.count != d->original.count ||
            memcmp(pin->header.data, h, h[16]) || memcmp(pin->payload.data, d->original.data, h[17]))
            continue;
        if (found)
            return "PS duplicate";
        found = pin;
    }
    if (!found)
        return "PS original";
    if (found->pixel != d->pixel)
        return "PS row";
    const rl_orbis_graphics *p = d->pixel;
    rl_fast_words body = found->reachable;
    if (!p->code || !body.data || body.count < 4 || body.count > d->original.count ||
        p->code_bytes != 4 * body.count || memcmp(p->code, body.data, p->code_bytes) ||
        memcmp(body.data, d->original.data, p->code_bytes))
        return "PS code";
    *result = found;
    return NULL;
}

/** @brief Legacy independent rows omit channel metadata. Prove a complete
 * straight-line subset: inline moves, optional flat P0.x (exact channels
 * only with a separate linked unit seal), one RGBA export.
 * No source memory, branches, user data, discard or shader writes. */
static const char *catalog(const rl_fast_pair_input *d, uint32_t unit_mask)
{
    const rl_orbis_graphics *p = d->pixel;
    size_t n = p->code_bytes / 4;
    if (d->int64 != 1 || d->fragment_atomics != 1 || d->private_abi != 1)
        return "PS capability";
    const uint32_t *code = p->code;
    bool flat = d->input_count != 0;
    uint32_t flags = flat ? RL_ORBIS_PS_FLAT_PARAM0 : RL_ORBIS_PS_NO_LIVE_INPUTS;
    if (unit_mask & 12)
        flags |= RL_ORBIS_PS_PARAM0_ZW;
    if (d->input_count > 1 || p->requirements != flags ||
        p->flat_params || (flat && code[0] != 0xbefc0300u))
        return "PS flags";
    for (unsigned i = 0; i < 4; ++i)
        if (p->param_channels[i])
            return "channels";
    bool defined[256] = { false };
    uint32_t read = 0;
    for (size_t i = flat ? 1 : 0; i < n - 3; ++i) {
        uint32_t word = code[i], src = word & 511;
        uint32_t fields = unit_mask ? 0x03fc0300u : 0x03fc0000u;
        if (flat && (word & ~fields) == 0xc8020002u) {
            read |= 1u << ((word >> 8) & 3);
            defined[(word >> 18) & 255] = true;
        } else if ((word & ~0x01fe01ffu) == 0x7e000200u &&
                   ((src >= 128 && src <= 192) || (src >= 240 && src <= 248))) {
            defined[(word >> 17) & 255] = true;
        } else {
            return "PS instruction";
        }
    }
    if (unit_mask && read != unit_mask)
        return "FAST unit channel mask";
    if (flat != !!read || code[n - 3] != 0xf800180fu || code[n - 1] != 0xbf810000u)
        return "PS export";
    for (unsigned i = 0; i < 4; ++i)
        if (!defined[(code[n - 2] >> (8 * i)) & 255])
            return "PS undefined source";
    return NULL;
}

static const char *links(const rl_fast_pair_input *d, uint32_t unit_mask, bool store,
                         const rl_fast_unit_pixel_reads *checked, const rl_fast_unit_pixel_store *log)
{
    const rl_fast_candidate *c = d->candidate;
    const uint32_t *k = c->link_key, *e = c->link_extension;
    const rl_orbis_graphics *p = d->pixel;
    uint32_t n = k[2], inputs = k[5];
    if (n > 32 || inputs > n || (!inputs && n))
        return "link count";
    uint32_t planes = n + !!k[1];
    uint32_t version = !planes ? 1 : n <= 9 ? 2 : 3;
    uint32_t words = !planes ? 901 : (version == 2 ? 910 : 914) + 512 * planes;
    if ((store && planes) || (log && (!checked || store || k[1] || n < 2)))
        return "FAST store link";
    uint32_t scratch = 16 + 640 * (3 + (n < 9 ? 9 : n));
    if (log) {
        if (log->log_start != words || log->scratch_words[0] != scratch + RL_FAST_STORE_SCRATCH ||
            log->scratch_words[1] != scratch + 2 * RL_FAST_STORE_SCRATCH)
            return "ABI";
        words += 1 + 128 * 11;
    } else if (store) {
        words += RL_FAST_STORE_TAIL;
    }
    if (c->publication_abi != version || k[0] != (planes ? version : 0) ||
        c->publication_words != words || c->scratch_words != scratch + (store || log ? RL_FAST_STORE_SCRATCH : 0))
        return "ABI";
    if (c->out_config != (n ? 2 * (n - 1) : 0x80))
        return "geometry";
    uint32_t mask = inputs == 32 ? UINT32_MAX : (1u << inputs) - 1;
    if (inputs != d->input_count || d->input_written != mask)
        return "input count";
    if (rl_fast_vertex_components(inputs, d->clip) > d->max_outputs)
        return "FAST maxVertexOutputComponents";
    if (4 * inputs > d->max_inputs)
        return "device";
    bool legacy = d->profile == RL_FAST_PS_CATALOG;
    uint32_t flat = legacy ? (inputs ? 1u : 0u) : p->flat_params;
    if (checked)
        flat = checked->flat;
    if (flat != k[6] || (flat & ~mask))
        return "FLAT_SHADE";
    uint32_t writes[] = { k[3], k[4], e[0], e[1] };
    uint32_t reads[] = { k[7], k[8], e[2], e[3] };
    for (unsigned i = 0; i < 32; ++i) {
        unsigned s = 4 * (i % 8);
        unsigned w = (writes[i / 8] >> s) & 15, r = (reads[i / 8] >> s) & 15;
        unsigned actual = legacy ? (i == 0 && inputs) : (p->param_channels[i / 8] >> s) & 15;
        if (checked)
            actual = (checked->channels[i / 8] >> s) & 15;
        if (unit_mask && i == 0)
            actual = unit_mask;
        if (!!w != (i < n) || !!r != (i < inputs) || r != actual || (r & ~w))
            return "channels";
        unsigned control = d->controls[i];
        if (i >= inputs) {
            if (control)
                return "undeclared control";
            continue;
        }
        if (control & 0x320)
            return "DEFAULT_VAL";
        if ((control & 31) != i)
            return "OFFSET";
        if (((control >> 10) & 1) != ((flat >> i) & 1))
            return "FLAT_SHADE";
        if (control & ~0x41fu)
            return "input mode";
    }
    return NULL;
}

/** @brief Reflect direct decorations of trusted, validated compiler output.
 * Not a SPIR-V verifier. No external bytecode or decoration groups. */
typedef struct {
    uint32_t id, storage, location, builtin, set, binding, type;
    bool flat, readonly, per_vertex;
} interface_var;

/** @brief After the instruction extent pass, check the generated Output pointer,
 * fixed array and scalar length against the independently sealed clip mask. */
static bool clip_array(rl_fast_words module, uint32_t type, uint32_t count)
{
    uint32_t array = 0, length = 0, element = 0;
    bool size_ok = false, float_ok = false;
    for (unsigned pass = 0; pass < 3; ++pass) {
        for (size_t at = 5; at < module.count; at += module.data[at] >> 16) {
            const uint32_t *a = module.data + at;
            if (pass == 0 && a[0] == (4u << 16 | 32u) && a[1] == type && a[2] == 3)
                array = a[3];
            if (pass == 1 && a[0] == (4u << 16 | 28u) && a[1] == array) {
                element = a[2];
                length = a[3];
            }
            if (pass == 2 && a[0] == (4u << 16 | 43u) && a[2] == length && a[3] == count)
                size_ok = true;
            if (pass == 2 && a[0] == (3u << 16 | 22u) && a[1] == element && a[2] == 32)
                float_ok = true;
        }
    }
    return array && element && length && size_ok && float_ok;
}

static const char *reflect(rl_fast_words module, bool vertex, const rl_fast_pair_input *d, bool center)
{
    const uint32_t *w = module.data;
    size_t end = module.count;
    if (!w || end < 6 || end > 1048576 || w[0] != 0x07230203 || !w[3] || w[4])
        return "module header";
    interface_var vars[36];
    size_t count = 0;
    uint32_t main_id = 0, mode = 0;
    bool legacy = !vertex && d->profile == RL_FAST_PS_CATALOG;
    bool clip = vertex && d->clip, clip_cap = false;
    uint32_t center_caps = 0, center_modes = 0;
    bool extension = false;
    for (size_t at = 5; at < end; at += w[at] >> 16) {
        const uint32_t *a = w + at;
        uint32_t size = a[0] >> 16, op = a[0] & 65535;
        if (!size || size > end - at)
            return "module extent";
        if (op == 15) {
            if (main_id || size < 5 || a[1] != (vertex ? 0u : 4u) || a[3] != 0x6e69616d || a[4])
                return "module entry";
            main_id = a[2];
        } else if (center && op == 10) {
            static const char name[] = "SPV_KHR_fragment_shader_barycentric";
            if (extension || size != 1 + (sizeof name + 3) / 4 || memcmp(a + 1, name, sizeof name))
                return "PS center extension";
            extension = true;
        } else if (center && op == 16 && size == 4 && (a[2] == 4461 || a[2] == 4462)) {
            unsigned bit = 1u << (a[2] - 4461);
            if (a[1] != main_id || a[3] != 32 || (center_modes & bit))
                return "PS center float mode";
            center_modes |= bit;
        } else if (op == 16) {
            if (vertex || mode || size != 3 || a[2] != 7)
                return "execution mode";
            mode = a[1];
        } else if (center && op == 17 && size == 2 && (a[1] == 5284 || a[1] == 4466 || a[1] == 4467)) {
            unsigned bit = a[1] == 5284 ? 4u : 1u << (a[1] - 4466);
            if (center_caps & bit)
                return "PS center capability";
            center_caps |= bit;
        } else if (op == 17) {
            if (size == 2 && a[1] == 32 && clip && !clip_cap)
                clip_cap = true;
            else if (size != 2 || (a[1] != 1 && !(legacy && a[1] == 11)))
                return "module capability";
        } else if (op == 59) {
            if (size < 4)
                return "variable";
            if (a[3] == 7)
                continue;
            if ((a[3] != 1 && a[3] != 3 && a[3] != 12) || count == 36 || !a[2])
                return "variable class";
            vars[count++] = (interface_var){
                a[2], a[3], UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, a[1], false, false, false
            };
        } else if (op == 10 || (op >= 73 && op <= 75) || op == 331 || op == 332 || op == 99 ||
                   (op >= 227 && op <= 242 && !(legacy && op == 241)) || (op == 252 && !legacy)) {
            return "module effects";
        }
    }
    if (center && (!extension || center_caps != 7 || center_modes != 3))
        return "PS center profile";
    if (!main_id || (!vertex && mode != main_id))
        return "module entry";
    for (size_t at = 5; at < end; at += w[at] >> 16) {
        const uint32_t *a = w + at;
        if ((a[0] & 65535) != 71)
            continue;
        unsigned size = a[0] >> 16;
        if (size < 3)
            return "decoration";
        for (size_t i = 0; i < count; ++i) {
            interface_var *v = &vars[i];
            if (v->id != a[1])
                continue;
            if (a[2] == 14 && size == 3 && !v->flat)
                v->flat = true;
            else if (center && a[2] == 5285 && size == 3 && !v->per_vertex)
                v->per_vertex = true;
            else if (a[2] == 24 && size == 3 && !v->readonly)
                v->readonly = true;
            else {
                uint32_t *field = a[2] == 11 ? &v->builtin : a[2] == 30 ? &v->location :
                                  a[2] == 33 ? &v->binding : a[2] == 34 ? &v->set : NULL;
                if (!field || size != 4 || *field != UINT32_MAX || a[3] == UINT32_MAX)
                    return "decoration";
                *field = a[3];
            }
        }
    }
    uint32_t locations = 0, bindings = 0, builtins = 0, color = 0;
    for (size_t i = 0; i < count; ++i) {
        const interface_var *v = &vars[i];
        if (v->per_vertex != (center && v->storage == 1 && v->builtin == UINT32_MAX))
            return "PS per-vertex input";
        if (v->storage == 12) {
            if (v->location != UINT32_MAX || v->builtin != UINT32_MAX || v->flat)
                return "descriptor interface";
            if (vertex && (v->set || v->binding != 2 || !v->readonly))
                return "reader descriptor";
            if (!vertex && !v->set && v->binding == 2)
                return "descriptor collision";
            if (!vertex && (!legacy || v->set != 1 || v->binding > 1))
                return "PS descriptor";
            if (bindings & (1u << v->binding))
                return "duplicate descriptor";
            bindings |= 1u << v->binding;
        } else if (v->set != UINT32_MAX || v->binding != UINT32_MAX || v->readonly) {
            return "IO descriptor";
        } else if (center && v->builtin == 5286 && v->storage == 1 && v->location == UINT32_MAX &&
                   !v->flat && !builtins) {
            builtins = 1;
        } else if (v->builtin != UINT32_MAX) {
            unsigned bit = v->storage == 1 ? 1 : clip && v->builtin == 3 ? 4 : 2;
            if (!vertex || v->location != UINT32_MAX || v->flat || (builtins & bit) ||
                v->builtin != (bit == 1 ? 42u : bit == 4 ? 3u : 0u))
                return "builtin";
            if (bit == 4 && !clip_array(module, v->type, d->clip == 1 ? 1 : 4))
                return "clip array";
            builtins |= bit;
        } else if (!vertex && v->storage == 3) {
            if (color || v->flat || v->location)
                return "fragment color";
            color = 1;
        } else {
            if (v->storage != (vertex ? 3u : 1u) || v->location >= d->input_count ||
                (locations & (1u << v->location)))
                return "location";
            if (v->flat != ((d->candidate->link_key[6] >> v->location) & 1))
                return "module interpolation";
            locations |= 1u << v->location;
        }
    }
    uint32_t expected_builtins = clip ? 7u : vertex ? 3u : center ? 1u : 0u;
    if (bindings != (vertex ? 4u : legacy ? 3u : 0u) || locations != d->input_written ||
        clip_cap != clip || builtins != expected_builtins || color != (vertex ? 0u : 1u))
        return "incomplete interface";
    return NULL;
}

static const char *pair_stages(const rl_fast_match *match, const rl_fast_unit_match *unit,
                               uint32_t unit_mask, const rl_fast_pair_input *d, rl_fast_pair *out)
{
    if (!d || !out || d->version != RL_FAST_PAIR_VERSION || d->complete != 1 || d->unknown)
        return "schema";
    if ((!unit && !match) || match != d->match || !d->candidate || !d->variant || !d->pixel || d->pixel_count != 1)
        return "identity";
    const rl_fast_candidate *c = unit ? &unit->pin->candidate : match->candidate;
    const rl_fast_variant *v = unit ? unit->variant : match->variant;
    const rl_orbis_fast_launch *l = unit ? &unit->snapshot.launch : &match->launch;
    if (c != d->candidate || v != d->variant)
        return "identity";
    const rl_orbis_graphics *p = d->pixel;
    if ((v != &c->variants[0] && v != &c->variants[1]) || d->reader.data != c->reader.data ||
        d->reader.count != c->reader.count || d->fragment.data != p->spv || p->spv_bytes % 4 ||
        d->fragment.count != p->spv_bytes / 4)
        return "identity";
    if (c->version != 1 || c->stage != 2 || c->wave_size != 64 || v->waves != (v == &c->variants[0] ? 1u : 2u) ||
        l->wave_size != 64 || l->stages != 0x82030 ||
        (!unit && (l->primitive != RL_ORBIS_PRIM_POINTS || l->count != 1)) ||
        l->instances != 1 || l->out_primitive != 2 || c->idx_format != 1 || l->idx_format != 1 ||
        (l->pos_format != 4 && l->pos_format != 0x44) || l->out_config != c->out_config)
        return "geometry";
    if (c->pos_format != l->pos_format || c->pos_format != (d->clip ? 0x44u : 4u) ||
        c->link_key[1] != d->clip ||
        (d->clip && d->clip != 1 && d->clip != 15) || c->vs_out_cntl != (d->clip ? 0x400000u | d->clip : 0))
        return "clip";
    uint32_t distances = d->clip == 1 ? 1 : 4;
    if (d->clip && (d->clip_distance != 1 || d->max_clip < distances || d->max_combined < distances))
        return "clip device";
    bool legacy = d->profile == RL_FAST_PS_CATALOG;
    if (!legacy && (d->profile != RL_FAST_PS_AUTHORED || p->requirements != RL_ORBIS_PS_PERSP_PARAM0 ||
                    !d->input_count || p->code || p->code_bytes || d->original.data || d->original.count ||
                    d->header.data || d->header.count || d->pins || d->pin_count))
        return "PS flags";
    /** @brief Flat P0.x has no live barycentric operand in the module, but
     * ordinary PARAM0 launch still requires perspective center ADDR and ENA. */
    bool center = !legacy || (p->requirements & RL_ORBIS_PS_FLAT_PARAM0);
    if (p->stage != 1 || p->wave_size != 64 || p->user_sgprs || p->rsrc1_mode != 0xc0000 || p->dx10_clamp_key ||
        d->rsrc1 != p->rsrc1_mode || d->rsrc2 || d->input_addr != (center ? 2u : 0u) ||
        d->input_addr != d->input_ena || p->ps_input_addr != d->input_addr || d->baryc)
        return "pixel launch";
    if (effects(p))
        return "PS side effects";
    const char *stop = raster_state(d);
    if (!stop)
        stop = links(d, unit_mask, unit && unit->pin->adapter == RL_FAST_UNIT_STORE, NULL, NULL);
    const rl_fast_ps_pin *pin = NULL;
    if (!stop && legacy)
        stop = binding(d, &pin);
    if (!stop && legacy)
        stop = catalog(d, unit_mask);
    if (!stop)
        stop = reflect(d->reader, true, d, false);
    if (!stop)
        stop = reflect(d->fragment, false, d, false);
    if (stop)
        return stop;
    *out = (rl_fast_pair){ c, v, p, d->reader, d->fragment, d->input_count, d->profile, d->width, d->height, pin };
    return NULL;
}

const char *rl_orbis_fast_pair(const rl_fast_match *match, const rl_fast_pair_input *d, rl_fast_pair *out)
{
    return pair_stages(match, NULL, 0, d, out);
}

const char *rl_fast_unit_pair(const rl_fast_unit_draw_input *unit, const rl_fast_unit_linked_match *linked,
                              rl_fast_pair *pair)
{
    const rl_fast_unit_match *m = unit->match;
    const rl_fast_pair_input *d = &unit->raster;
    if (!m || !m->pin || m->open != RL_FAST_UNIT_SEPARATE_OBSERVATIONS)
        return "FAST unit observations";
    if (rl_fast_unit_mixed(m->pin, m->pin, linked != NULL))
        return "FAST unit linked plus store";
    const rl_orbis_fast_launch *l = &m->snapshot.launch;
    const char *why = rl_fast_unit_shape(&m->snapshot.group);
    if (!why)
        why = rl_fast_unit_bounds(&m->snapshot);
    if (why)
        return why;
    if (m->variant != &m->pin->candidate.variants[0] || l->subgroup != 1 || l->initiator != 2)
        return "FAST unit pair launch";
    if (l->count != 3)
        return "FAST unit input count";
    if (l->primitive != RL_ORBIS_PRIM_TRIANGLES)
        return "FAST unit input topology";
    if (l->out_primitive != 2 || d->topology != RL_ORBIS_PRIM_TRIANGLES)
        return "FAST unit output topology";
    if (d->layer)
        return "FAST layer";
    if (linked) {
        if (m != &linked->unit || d->clip || d->profile != RL_FAST_PS_CATALOG)
            return "FAST unit linked profile";
        why = rl_fast_unit_link_check(&linked->link, m->pin);
        if (why)
            return why;
        if (d->input_count != 1 || d->input_written != 1)
            return "FAST unit input count";
        why = rl_fast_unit_control(d->controls[0], d->raster.provoking_last);
        if (why)
            return why;
        if (d->controls[0] != linked->link.control || d->raster.provoking_last != linked->link.provoking_last)
            return "FAST unit input control";
        if (!linked->seal || linked->seal->pixel != linked->link.pixel ||
            unit->pixel != linked->link.pixel || d->pins != linked->link.pixel ||
            d->pixel != linked->link.pixel->pixel)
            return "FAST unit pixel identity";
    } else if (m->pin->candidate.publication_abi != 1 || d->clip || d->input_count || d->profile != RL_FAST_PS_CATALOG) {
        return "FAST unit POS0 catalog only";
    }
    if (!unit->pixel || d->pin_count != 1 || d->pins != unit->pixel || d->pixel != unit->pixel->pixel)
        return "FAST unit pixel pin";
    return pair_stages(NULL, m, linked ? linked->link.key[3] : 0, d, pair);
}

const char *rl_orbis_fast_pair_record(const rl_fast_pair *pair, rl_fast_words record)
{
    if (!pair || !pair->candidate || !record.data || record.count != pair->candidate->publication_words)
        return "record extent";
    const rl_fast_candidate *c = pair->candidate;
    if (c->publication_abi == 1)
        return record.count == 901 && !pair->count ? NULL : "record extent";
    if ((c->publication_abi != 2 && c->publication_abi != 3) || record.count < (c->publication_abi == 2 ? 910u : 914u))
        return "record extent";
    if (memcmp(record.data + 901, c->link_key, sizeof c->link_key) ||
        (c->publication_abi == 3 && memcmp(record.data + 910, c->link_extension, sizeof c->link_extension)))
        return "record key";
    return NULL;
}

const char *rl_fast_unit_pixel_layout(const rl_fast_pair_input *d, const rl_fast_unit_pixel_reads *reads,
                                      const rl_fast_unit_pixel_store *store)
{
    if (effects(d->pixel))
        return "PS side effects";
    const char *why = raster_state(d);
    if (!why)
        why = links(d, 0, false, reads, store);
    const rl_fast_ps_pin *pin = NULL;
    if (!why)
        why = binding(d, &pin);
    bool center = d->input_count && !reads->flat;
    if (!why && !center)
        why = catalog(d, reads->channels[0]);
    if (!why)
        why = reflect(d->reader, true, d, false);
    if (!why)
        why = reflect(d->fragment, false, d, center);
    return why;
}
