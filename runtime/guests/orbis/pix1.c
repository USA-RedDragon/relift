/** @file pix1.c
 * @brief Compare immutable PIX1 rows and an already decoded GFX10 draw.
 * Register conventions follow graphics.c and pm4_gfx10.c, not a console proof. */
#include "pix1.h"
#include "pix1_depth.h"
#include <string.h>

static bool words(rl_pix1_words a, rl_pix1_words b)
{
    return a.count == b.count && (!a.count || (a.data && b.data && a.count <= SIZE_MAX / 4 &&
                                               !memcmp(a.data, b.data, a.count * 4)));
}

static const char *key_diff(const rl_pix1_key *a, const rl_pix1_key *b)
{
    if (!words(a->original, b->original))
        return "PIX1 original";
    if (a->stage != b->stage)
        return "PIX1 stage";
    if (a->sh_count != b->sh_count)
        return "PIX1 SH extent";
    if (a->context_count != b->context_count)
        return "PIX1 context extent";
    for (size_t i = 0; i < a->sh_count; i++)
        if (a->sh[i].index != b->sh[i].index || a->sh[i].value != b->sh[i].value)
            return "PIX1 SH";
    for (size_t i = 0; i < a->context_count; i++)
        if (a->context[i].index != b->context[i].index || a->context[i].value != b->context[i].value)
            return "PIX1 context";
    if (!words(a->link, b->link))
        return "PIX1 link";
    if (a->user_mask != b->user_mask)
        return "PIX1 user mask";
    if (a->math_bank != b->math_bank)
        return "PIX1 math bank";
#define PIX1_FIELD(field) if (a->field != b->field) return "PIX1 " #field
    PIX1_FIELD(controls.users);
    PIX1_FIELD(controls.declared);
    PIX1_FIELD(controls.inputs);
    PIX1_FIELD(controls.colour);
    PIX1_FIELD(controls.shader_mask);
    PIX1_FIELD(controls.wave);
    PIX1_FIELD(controls.mode);
    PIX1_FIELD(limits.ranges);
    PIX1_FIELD(limits.slots);
    PIX1_FIELD(limits.fuel);
#undef PIX1_FIELD
    return NULL;
}

static const char *payload_diff(const rl_pix1_row *pin, const rl_pix1_row *row)
{
    const rl_pix1_requirements *a = &pin->requirements, *b = &row->requirements;
    if (a->shader_mask != b->shader_mask)
        return "PIX1 shader mask";
    if (memcmp(a->channels, b->channels, sizeof a->channels))
        return "PIX1 channels";
    if (a->barycentric != b->barycentric)
        return "PIX1 barycentric";
    if (a->site_count != b->site_count || (a->site_count && !b->sites))
        return "PIX1 site extent";
    if (a->use_count != b->use_count || (a->use_count && !b->uses))
        return "PIX1 use extent";
    if (a->hint_count != b->hint_count || (a->hint_count && !b->hints))
        return "PIX1 hint extent";
    for (size_t i = 0; i < a->site_count; i++) {
        const rl_pix1_site *x = &a->sites[i], *y = &b->sites[i];
        if (x->id != y->id || x->kind != y->kind || x->node != y->node || x->dwords != y->dwords)
            return "PIX1 site";
    }
    for (size_t i = 0; i < a->use_count; i++) {
        const rl_pix1_use *x = &a->uses[i], *y = &b->uses[i];
        if (x->id != y->id || x->site != y->site || x->opcode != y->opcode || x->dmask != y->dmask ||
            x->image_sgpr != y->image_sgpr || x->sampler_sgpr != y->sampler_sgpr)
            return "PIX1 use";
    }
    for (size_t i = 0; i < a->hint_count; i++) {
        const rl_pix1_hint *x = &a->hints[i], *y = &b->hints[i];
        if (x->site != y->site || x->pair != y->pair || x->bytes != y->bytes)
            return "PIX1 hint";
    }
    if (!words(pin->fragment, row->fragment))
        return "PIX1 fragment";
    return NULL;
}

static const char *lookup(const rl_pix1_request *q)
{
    if (!q->rows || !q->count || q->count > SIZE_MAX / sizeof *q->rows || q->bytes != q->count * sizeof *q->rows)
        return "PIX1 row extent";
    const rl_pix1_row *pin = q->pin;
    if (!pin || pin->key.layout_version != 1)
        return "PIX1 version";
    const rl_pix1_key *key = &pin->key;
    if (key->stage != 1 || key->sh_count != 4 || key->context_count != 6 ||
        key->link.count != key->controls.declared || key->link.count > 31 || (key->link.count && !key->link.data))
        return "PIX1 key shape";
    if (!key->original.count || key->original.count > UINT32_MAX / 4 || !words(key->original, q->code))
        return "PIX1 code copy";
    const rl_pix1_requirements *r = &pin->requirements;
    if (!pin->fragment.data || pin->fragment.count < 5 || pin->fragment.count > UINT32_MAX / 4 ||
        pin->fragment.data[0] != 0x07230203 || pin->fragment.data[1] != 0x10500 ||
        !pin->fragment.data[3] || pin->fragment.data[4])
        return "PIX1 fragment header";
    if (r->site_count > 4096 || r->use_count > r->site_count || r->hint_count > r->site_count * 31 ||
        (r->site_count && !r->sites) || (r->use_count && !r->uses) || (r->hint_count && !r->hints))
        return "PIX1 manifest extent";
    rl_pix1_limits limits = key->limits;
    if (limits.ranges > 64 || limits.slots > 16 || !limits.fuel || limits.fuel > 65536 ||
        !!limits.slots != !!r->use_count || !!limits.ranges != (r->site_count > r->use_count))
        return "PIX1 limits";
    const char *miss = "PIX1 no key", *difference = NULL;
    bool found = false;
    for (size_t i = 0; i < q->count; i++) {
        const rl_pix1_row *row = &q->rows[i];
        if (row->key.layout_version != 1)
            return "PIX1 version";
        const char *reason = key_diff(key, &row->key);
        if (reason) {
            if (q->count == 1)
                miss = reason;
            continue;
        }
        const char *payload = payload_diff(pin, row);
        if (found)
            return difference || payload ? "PIX1 conflict" : "PIX1 duplicate";
        difference = payload;
        found = true;
    }
    return found ? difference : miss;
}

static bool written(const rl_orbis_pm4 *p, uint32_t reg)
{
    unsigned s = reg < 0xA000 ? RL_PM4_SH : reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
    rl_orbis_pm4_range range = p->profile->ranges[s];
    return p->written[s] && p->regs[s] && reg - range.first < range.count && p->written[s][reg - range.first];
}

static bool exact(const rl_orbis_pm4 *p, uint32_t reg, uint32_t value)
{
    return written(p, reg) && rl_orbis_pm4_reg(p, reg) == value;
}

static bool program_address(const rl_orbis_pm4 *p, uint32_t base, uint64_t address)
{
    return !(address & 255) && exact(p, base, (uint32_t)(address >> 8)) && exact(p, base + 1, (uint32_t)(address >> 40));
}

static const char *launch(const rl_orbis_pm4 *p, const rl_pix1_request *q, rl_pix1_link *result)
{
    const rl_pix1_key *key = &q->pin->key;
    const rl_pix1_requirements *req = &q->pin->requirements;
    const rl_orbis_graphics *vs = result->vertex;
    rl_pix1_controls c = key->controls;
    if (q->inputs[0].bytes != q->code.count * 4 || !program_address(p, 0x2C08, q->inputs[0].address))
        return "PIX1 PS address";
    for (unsigned i = 0; i < 4; i++) {
        rl_pix1_reg sh = key->sh[i];
        if (sh.index != 8 + i || (i < 2 ? sh.value != 0 : !exact(p, 0x2C08 + i, sh.value)))
            return "PIX1 PS resource";
    }
    uint32_t mode = key->sh[2].value, r2 = key->sh[3].value;
    if ((mode & 0xDFF000) != 0xC0000 || (mode & 0xAFF000) != c.mode || key->math_bank)
        return "PIX1 numeric mode";
    if (c.users < 2 || c.users > 32 || key->user_mask != UINT32_MAX >> (32 - c.users) ||
        r2 != (((c.users & 31) << 1) | ((c.users & 32) << 22)))
        return "PIX1 users";
    for (unsigned i = 0; i < c.users; i++) {
        if (!written(p, 0x2C0C + i))
            return "PIX1 unwritten user";
        result->users[i] = rl_orbis_pm4_reg(p, 0x2C0C + i);
        result->written |= 1u << i;
    }
    if ((c.inputs & ~0xF00u) != 2 || (c.wave != 32 && c.wave != 64) || c.colour != 4 ||
        c.shader_mask != 15 || req->shader_mask != 15)
        return "PIX1 center export";
    if (q->depth.bytes && (c.inputs != 2 || c.declared || req->site_count))
        return "PIX1 depth profile";
    const rl_pix1_reg expected[] = {
        { 0x1B3, c.inputs }, { 0x1B4, c.inputs }, { 0x1B6, c.declared | (c.wave == 32 ? 0x8000u : 0) },
        { 0x1B8, 0 }, { 0x1C4, !!q->depth.bytes }, { 0x1C5, c.colour },
    };
    for (unsigned i = 0; i < 6; i++) {
        rl_pix1_reg ctx = key->context[i];
        if (ctx.index != expected[i].index || ctx.value != expected[i].value || !exact(p, 0xA000 + ctx.index, ctx.value))
            return "PIX1 PS control";
    }
    if (vs->stage != 3 || vs->user_sgprs || vs->wave_size != 64 || vs->rsrc1_mode != 0xC0000 ||
        !vs->code || !vs->code_bytes || (vs->code_bytes & 3) || vs->code_bytes != q->inputs[1].bytes ||
        !program_address(p, 0x2C48, q->inputs[1].address) || !exact(p, 0x2C4A, vs->rsrc1_mode) || !exact(p, 0x2C4B, 0))
        return "PIX1 vertex launch";
    if (vs->raw_pair || vs->raw_quads || vs->tables || vs->formatted_fetch || vs->ngg_wide[0] || vs->pixel_store ||
        vs->write_count || vs->pixel_load_count || vs->pixel_loads || vs->logexp_abi || vs->trig || vs->checked)
        return "PIX1 vertex effects";
    uint32_t flags = (c.declared + 1) << 8;
    if (c.declared)
        flags |= RL_ORBIS_GS_PARAM0 | (vs->param_channels[0] & 12 ? RL_ORBIS_GS_PARAM0_ZW : 0);
    if (c.declared > 1)
        flags |= RL_ORBIS_VS_PARAM1;
    if (c.declared > 2)
        flags |= RL_ORBIS_VS_DENSE_PARAMS;
    if (vs->requirements != flags || req->barycentric != !!c.declared ||
        !exact(p, 0xA1B1, c.declared ? 2 * (c.declared - 1) : 0x80))
        return "PIX1 parameter layout";
    for (unsigned i = 0; i < 32; i++) {
        unsigned shift = (i % 8) * 4;
        uint32_t read = (req->channels[i / 8] >> shift) & 15, supplied = (vs->param_channels[i / 8] >> shift) & 15;
        if (!!read != (i < c.declared) || (read & ~supplied) || (i >= c.declared && supplied))
            return "PIX1 parameter channels";
        if (i < c.declared && (key->link.data[i] != i || !exact(p, 0xA191 + i, i)))
            return "PIX1 parameter mapping";
    }
    return NULL;
}

static const char *depth_state(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, rl_pix1_span span)
{
    const char *why = pix1_depth_shape(&d->depth, &d->color[0].image);
    if (why)
        return why;
    const rl_orbis_attachment *a = &d->depth.image;
    if (span.address != a->address || span.bytes != (uint64_t)a->pitch * a->height)
        return "PIX1 depth extent";
    if (!exact(p, 0xA203, 1))
        return "PIX1 depth early or discard";
    if (!exact(p, 0xA200, 0x76))
        return "PIX1 depth compare";
    if (!exact(p, 0xA010, 3) || !exact(p, 0xA002, 0) || !exact(p, 0xA007, ((a->height - 1) << 16) | (a->width - 1)))
        return "PIX1 linear D32";
    if (!exact(p, 0xA003, 0) || !exact(p, 0xA004, 0) || !exact(p, 0xA005, 0) || !exact(p, 0xA01E, 0))
        return "PIX1 depth metadata";
    if (!exact(p, 0xA011, 0) || !exact(p, 0xA013, 0) || !exact(p, 0xA015, 0) ||
        !exact(p, 0xA01B, 0) || !exact(p, 0xA01D, 0))
        return "PIX1 depth stencil";
    for (unsigned i = 0; i <= 2; i += 2)
        if (!exact(p, 0xA012 + i, (uint32_t)(a->address >> 8)) || !exact(p, 0xA01A + i, (uint32_t)(a->address >> 40)))
            return "PIX1 depth base";
    return NULL;
}

static const char *direct(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d,
                          rl_pix1_span depth)
{
    if (!k || !d || !k->body || k->header != 0xC0012D00 || k->opcode != RL_PM4_DRAW_INDEX_AUTO || k->count != 2 ||
        k->predicate || k->compute || k->addr != d->addr || k->opcode != d->opcode || k->body[0] != d->count ||
        k->body[1] != d->initiator || d->initiator != 2 || d->index_addr || d->index_max || d->index_stride || d->restart)
        return "PIX1 direct packet";
    if (d->instances != 1 || !d->count || d->count % 3 || d->primitive != RL_ORBIS_PRIM_TRIANGLES ||
        !exact(p, 0xC242, RL_ORBIS_PRIM_TRIANGLES) || !exact(p, 0xC24D, 1))
        return "PIX1 primitive";
    const rl_orbis_depth *z = &d->depth;
    if (depth.bytes) {
        const char *why = depth_state(p, d, depth);
        if (why)
            return why;
    } else if (z->test || z->write || z->bounds || z->stencil_test || z->stencil_write || z->image.address ||
               z->stencil.address || z->htile.address || z->htile_zs || z->htile_tc || z->extra_layers) {
        return "PIX1 depth stencil";
    } else if (!exact(p, 0xA010, 0) || !exact(p, 0xA200, 0) || !exact(p, 0xA203, 0)) {
        return "PIX1 depth state";
    }
    static const struct { uint32_t reg, value; const char *reason; } state[] = {
        { 0xA000, 0, "PIX1 depth state" },
        { 0xA2DC, 0, "PIX1 depth state" },
        { 0xA019, 0, "PIX1 sample state" },
        { 0xA201, 0, "PIX1 sample state" },
        { 0xA212, 0, "PIX1 sample state" },
        { 0xA292, 0, "PIX1 sample state" },
        { 0xA293, 0, "PIX1 sample state" },
        { 0xA2A6, 0, "PIX1 sample state" },
        { 0xA2AF, 0, "PIX1 sample state" },
        { 0xA2F8, 0, "PIX1 sample state" },
        { 0xC263, 0, "PIX1 sample state" },
        { 0xA102, 0, "PIX1 vertex state" },
        { 0xA1C2, 0, "PIX1 vertex state" },
        { 0xA1C3, 0x4, "PIX1 vertex state" },
        { 0xA207, 0, "PIX1 vertex state" },
        { 0xA210, 0, "PIX1 vertex state" },
        { 0xA2D5, 0, "PIX1 vertex state" },
        { 0xA2E5, 0, "PIX1 vertex state" },
        { 0xC24A, 0, "PIX1 vertex state" },
        { 0xC24B, 0, "PIX1 vertex state" },
        { 0xC25A, 0, "PIX1 vertex state" },
        { 0xC25F, 0, "PIX1 vertex state" },
        { 0xC262, 0, "PIX1 vertex state" },
        { 0xA00C, 0, "PIX1 raster state" },
        { 0xA080, 0, "PIX1 raster state" },
        { 0xA081, 0, "PIX1 raster state" },
        { 0xA090, 0, "PIX1 raster state" },
        { 0xA204, 0x80000, "PIX1 raster state" },
        { 0xA205, 0, "PIX1 raster state" },
        { 0xA206, 0x3F, "PIX1 raster state" },
        { 0xA113, 0x3F800000, "PIX1 raster state" },
        { 0xA114, 0, "PIX1 raster state" },
        { 0xA08E, 0xF, "PIX1 target state" },
        { 0xA08F, 0xF, "PIX1 target state" },
        { 0xA1E0, 0, "PIX1 target state" },
        { 0xA202, 0xCC0010, "PIX1 target state" },
        { 0xA31B, 0, "PIX1 target state" },
        { 0xA31D, 0, "PIX1 target state" },
        { 0xA31E, 0, "PIX1 target state" },
        { 0xA325, 0, "PIX1 target state" },
        { 0xA3A8, 0, "PIX1 target state" },
        { 0xA3B8, 0x1000000, "PIX1 target state" },
    };
    for (size_t i = 0; i < sizeof state / sizeof *state; i++)
        if (!exact(p, state[i].reg, state[i].value))
            return state[i].reason;
    return NULL;
}

static bool valid_span(rl_pix1_span s)
{
    uint64_t end = UINT64_C(1) << 48;
    return s.backing && s.bytes && s.address < end && s.bytes <= end - s.address && s.bytes <= UINT64_MAX - s.offset;
}

static bool depth_alias(rl_pix1_span a, rl_pix1_span b)
{
    return (a.address < b.address + b.bytes && b.address < a.address + a.bytes) ||
           (a.backing == b.backing && a.offset < b.offset + b.bytes && b.offset < a.offset + a.bytes);
}

static const char *isolation(const rl_pix1_request *q)
{
    if (!q->ticket)
        return "PIX1 ticket";
    if ((q->proof & 15) != 15)
        return "PIX1 capabilities";
    if (!(q->proof & RL_PIX1_NO_QUERY))
        return "PIX1 query";
    if (!(q->proof & RL_PIX1_NO_EFFECTS))
        return "PIX1 effects";
    if (!(q->proof & RL_PIX1_PRIVATE) || !(q->proof & RL_PIX1_NO_REUSE))
        return "PIX1 private target";
    if (!(q->proof & RL_PIX1_CENTER))
        return "PIX1 center proof";
    rl_pix1_span t = q->target;
    if (q->depth.bytes && !(q->proof & RL_PIX1_NO_DISCARD))
        return "PIX1 depth discard";
    uint32_t required = RL_PIX1_REQUIRED | (q->depth.bytes ? RL_PIX1_NO_DISCARD : 0);
    if (q->proof != required || !q->inputs || q->input_count < 2 || q->input_count > SIZE_MAX / sizeof *q->inputs ||
        !valid_span(t) || (q->depth.bytes && !valid_span(q->depth)))
        return "PIX1 span evidence";
    if (q->depth.bytes && depth_alias(q->depth, t))
        return "PIX1 depth alias";
    for (size_t i = 0; i < q->input_count; i++) {
        rl_pix1_span s = q->inputs[i];
        if (!valid_span(s))
            return "PIX1 input span";
        if (q->depth.bytes && depth_alias(q->depth, s))
            return "PIX1 depth alias";
        if (s.address < t.address + t.bytes && t.address < s.address + s.bytes)
            return "PIX1 address alias";
        if (s.backing == t.backing && s.offset < t.offset + t.bytes && t.offset < s.offset + s.bytes)
            return "PIX1 backing alias";
    }
    return NULL;
}

static uint32_t float_word(float value)
{
    uint32_t word;
    memcpy(&word, &value, sizeof word);
    return word;
}

static const char *target(const rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, rl_pix1_span span)
{
    const rl_orbis_color *c = d->color;
    const rl_orbis_attachment *a = &c->image;
    const char *reason = pix1_linear_color(c);
    if (reason)
        return reason;
    if (!exact(p, 0xA31C, pix1_color_info(c)))
        return "PIX1 target state";
    for (unsigned i = 1; i < 8; i++)
        if (c[i].write_mask || c[i].image.address || c[i].dcc_base || c[i].dcc_bytes || c[i].blend)
            return "PIX1 extra target";
    uint32_t w = a->width, h = a->height;
    if (!pix1_color_extent(a) ||
        a->address != span.address || span.bytes != (uint64_t)a->pitch * h || (span.address & 255) ||
        !exact(p, 0xA318, (uint32_t)(span.address >> 8)) || !exact(p, 0xA390, (uint32_t)(span.address >> 40)) ||
        !exact(p, 0xA3B0, ((w - 1) << 14) | (h - 1)))
        return "PIX1 target extent";
    const rl_orbis_raster *r = &d->raster;
    if (r->cull_front || r->cull_back || r->clockwise || !r->dx_clip || !r->viewport_enabled || r->w0_format ||
        r->wireframe || r->discard || r->provoking_last || r->bias_constant != 0 || r->bias_slope != 0 || r->depth_clamp ||
        r->x != 0 || r->y != 0 || r->width != (float)w || r->height != (float)h || r->min_depth != 0 || r->max_depth != 1 ||
        r->left || r->top || r->right != w || r->bottom != h)
        return "PIX1 raster";
    uint32_t end = (h << 16) | w;
    if (!exact(p, 0xA00D, end) || !exact(p, 0xA082, end) || !exact(p, 0xA091, end))
        return "PIX1 scissor";
    for (unsigned i = 0; i < 4; i++)
        if (!exact(p, 0xA10F + i, float_word((float)(i < 2 ? w : h) * 0.5f)))
            return "PIX1 viewport";
    return NULL;
}

const char *rl_pix1_match(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_draw *draw,
                          const rl_orbis_graphics *vertex, const rl_pix1_request *request, rl_pix1_link *out)
{
    if (!p || p->profile != &rl_orbis_pm4_gfx10 || p->error[0] || !vertex || !request || !out)
        return "PIX1 draw evidence";
    rl_pix1_link result = { .row = request->pin, .vertex = vertex, .ticket = request->ticket };
    const char *stop = direct(p, packet, draw, request->depth);
    if (!stop)
        stop = lookup(request);
    if (!stop)
        stop = isolation(request);
    if (!stop)
        stop = launch(p, request, &result);
    if (!stop)
        stop = target(p, draw, request->target);
    if (!stop) {
        result.color_info = pix1_color_info(draw->color);
        if (request->depth.bytes) {
            result.depth_address = draw->depth.image.address;
            result.paired_color_address = draw->color[0].image.address;
        }
        *out = result;
    }
    return stop;
}
