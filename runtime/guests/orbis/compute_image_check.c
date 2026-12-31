#include "compute_image_check.h"

#include <string.h>

/** @brief Mesa gfx10-rsrc.json, SQ_IMG_RSRC_WORD0..7. Single-channel
 * X,0,0,1. Preserve all raw words separately from the normalized level. */
static const char *decode_level(const uint32_t *t, rl_orbis_gfx10_level *level)
{
    uint32_t type = t[3] >> 28;
    if (type == 14 || type == 15)
        return "image_samples";
    if (type != 9)
        return "image_type";
    if (((t[1] >> 20) & 511) != 20)
        return "image_format";
    if ((t[3] & 4095) != 0x204)
        return "image_selectors";
    if ((t[3] & 0xff000) || (t[5] & 0xf0))
        return "image_mip_tail";
    if (t[6] || t[7])
        return "image_metadata";
    if ((t[1] & 0x200fff00) || (t[2] & 0xf0003000u) != 0x80000000u ||
        (t[3] & 0xe000000) || t[4] || t[5])
        return "image_control";
    rl_orbis_gfx10_view v = {
        .address = ((uint64_t)(t[1] & 255) << 40) | ((uint64_t)t[0] << 8),
        .format = 20, .mode = (t[3] >> 20) & 31,
        .width = 1 + ((t[1] >> 30) | ((t[2] & 4095) << 2)),
        .height = 1 + ((t[2] >> 14) & 16383)
    };
    if (v.mode == RL_ORBIS_64KB_R_X) {
        v.pipe_bank_xor = t[0] & 255;
        v.address &= ~UINT64_C(65535);
    }
    return rl_orbis_gfx10_describe(&v, SIZE_MAX, level);
}

static const uint64_t address_limit = UINT64_C(1) << 48;

static const char *source_range(const rl_ci_plan *p, rl_ci_site s, rl_ps_draw_range *range)
{
    if (!s.words) {
        if (s.user > 8 || s.user % 4 || s.user + 8 > p->users || s.offset || s.first)
            return "image_source";
        return NULL;
    }
    if (!s.reached)
        return "image_source_unreached";
    if (s.user >= p->users || s.user % 2 || s.user + 1 >= p->users ||
        (s.words != 4 && s.words != 8 && s.words != 16) || s.first % 4 || s.first > (s.words == 16 ? 8u : 0u) ||
        s.offset % 4 || s.offset >= (1u << 20) || (s.words == 4 && s.offset + 16 >= (1u << 20)))
        return "image_source";
    uint64_t root = p->user[s.user] | ((uint64_t)p->user[s.user + 1] << 32);
    size_t bytes = s.words == 16 ? 64 : 32;
    if (root % 4 || root >= address_limit || s.offset + bytes > address_limit - root)
        return "image_source_address";
    *range = (rl_ps_draw_range){ root + s.offset, bytes, false };
    return NULL;
}

enum { MAX_RANGES = 2 * RL_CI_BUFFERS + 4 };
_Static_assert((unsigned)MAX_RANGES <= RL_PS_DRAW_RANGES, "compute range budget");

typedef struct {
    rl_ps_draw_range range[MAX_RANGES];
    unsigned count, descriptors;
} ci_ranges;

static const char *append(ci_ranges *r, rl_ps_draw_range next, bool image)
{
    if (!next.bytes || next.addr >= address_limit || next.bytes > address_limit - next.addr)
        return "image_range";
    for (unsigned i = 0; i < r->count; ++i) {
        rl_ps_draw_range prev = r->range[i];
        if ((prev.target || next.target) && next.addr < prev.addr + prev.bytes && prev.addr < next.addr + next.bytes) {
            if (i < r->descriptors)
                return "image_descriptor_alias";
            return image ? "image_feedback" : "image_buffer_alias";
        }
    }
    r->range[r->count++] = next;
    return NULL;
}

/** @brief Collapse only overlapping reads. Distinct adjacent views must
 * stay separate for the VM's one-inverse-run proof. */
static const char *observe(ci_ranges *r, rl_ps_draw_owner *owner)
{
    for (unsigned i = 1; i < r->count; ++i) {
        rl_ps_draw_range x = r->range[i];
        unsigned j = i;
        while (j && r->range[j - 1].addr > x.addr) {
            r->range[j] = r->range[j - 1];
            --j;
        }
        r->range[j] = x;
    }
    unsigned n = 0;
    for (unsigned i = 0; i < r->count; ++i) {
        rl_ps_draw_range x = r->range[i];
        if (n && r->range[n - 1].addr + r->range[n - 1].bytes > x.addr) {
            rl_ps_draw_range *prev = &r->range[n - 1];
            if (prev->addr + prev->bytes < x.addr + x.bytes)
                prev->bytes = (size_t)(x.addr + x.bytes - prev->addr);
        } else {
            r->range[n++] = x;
        }
    }
    r->count = n;
    return rl_ps_draw_own_locked(owner, r->range, n);
}

static const char *prepare(const rl_ci_plan *p, rl_ci_witness *w)
{
    if (!p || p->users > 16 || !p->count || p->count > RL_CI_SITES ||
        p->buffers > RL_CI_BUFFERS || p->descriptions > RL_CI_BUFFERS)
        return "image_plan";
    const rl_ci_site *binding[2] = {0};
    rl_ps_draw_range source[2] = {0};
    ci_ranges r = {0};
    memcpy(w->input, p->user, p->users * sizeof *p->user);
    for (unsigned i = 0; i < p->count; ++i) {
        const rl_ci_site *s = &p->sites[i];
        unsigned k = s->store;
        const char *why = source_range(p, *s, &source[k]);
        if (why)
            return why;
        const rl_ci_site *prior = binding[k];
        if (prior && (prior->user != s->user || prior->offset != s->offset ||
                      prior->words != s->words || prior->first != s->first))
            return "image_binding";
        binding[k] = s;
    }
    for (unsigned k = 0; k < 2; ++k)
        if (source[k].bytes)
            r.range[r.count++] = source[k];
    for (unsigned i = 0; i < p->descriptions; ++i) {
        if (p->description[i].target)
            return "image_plan";
        const char *why = append(&r, p->description[i], false);
        if (why)
            return why;
    }
    if (r.count) {
        const char *why = observe(&r, &w->owner);
        if (why)
            return why;
    }
    r.descriptors = r.count;
    uint32_t raw[2][8];
    for (unsigned k = 0; k < 2; ++k) {
        const rl_ci_site *s = binding[k];
        if (!s)
            continue;
        if (s->words) {
            uint32_t load[16];
            if (!rl_orbis_compute_view_read_locked(source[k].addr, load, source[k].bytes))
                return "image_source_copy";
            memcpy(raw[k], load + s->first, sizeof raw[k]);
        } else {
            memcpy(raw[k], w->input + s->user, sizeof raw[k]);
        }
        rl_orbis_gfx10_level *level = &w->level[k];
        const char *why = decode_level(raw[k], level);
        if (why)
            return why;
        why = append(&r, (rl_ps_draw_range){ level->view.address, level->slice_stride, s->store }, true);
        if (why)
            return why;
    }
    for (unsigned i = 0; i < p->buffers; ++i) {
        const char *why = append(&r, p->buffer[i], false);
        if (why)
            return why;
    }
    for (unsigned i = 0; i < p->count; ++i)
        memcpy(w->input + 16 + 8 * i, raw[p->sites[i].store], sizeof raw[0]);
    w->input_words = 16 + 8 * p->count;
    if (r.descriptors) {
        const char *why = rl_ps_draw_owned_locked(&w->owner);
        if (why)
            return why;
    }
    return observe(&r, &w->owner);
}

const char *rl_ci_check_locked(const rl_ci_plan *p, rl_ci_witness *w)
{
    if (!w)
        return "image_plan";
    w->input_words = 0;
    memset(w->input, 0, 16 * sizeof *w->input);
    memset(w->level, 0, sizeof w->level);
    const char *why = prepare(p, w);
    if (why) {
        w->owner.count = 0;
        w->input_words = 0;
    }
    return why;
}

const char *rl_ci_recheck_locked(const rl_ci_witness *w)
{
    return w ? rl_ps_draw_owned_locked(&w->owner) : "image_plan";
}
