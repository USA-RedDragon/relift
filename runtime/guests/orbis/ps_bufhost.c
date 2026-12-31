#include "ps_bufhost.h"
#include "ps_desc_record.h"

#include <string.h>

enum { HEADER = 5, SLOT = 28 };

typedef struct buffer_slot {
    rl_ps_buf_need need;
    rl_ps_buf_error error;
    uint32_t base;
} buffer_slot;

static unsigned format_width(unsigned format)
{
    switch (format) {
    case 1: case 2: case 5: case 6:
    case 11: case 12: case 14: case 15: case 18: case 19:
    case 20: case 21: case 22: case 27: case 28:
    case 56: case 57: case 60: case 61:
        return 4;
    case 62: case 63: case 64: case 69: case 70:
        return 8;
    case 72: case 73: case 74:
        return 12;
    case 75: case 76: case 77:
        return 16;
    default:
        return 0;
    }
}

static rl_ps_buf_error extent(const rl_ps_buf_recipe *r, rl_ps_buf_need *need)
{
    const uint32_t *d = need->descriptor;
    if (!d[2])
        return RL_PS_BUF_EMPTY;
    if (d[1] >> 30)
        return RL_PS_BUF_SWIZZLE;
    if (d[3] & 0xcef80000u)
        return RL_PS_BUF_CONTROL;
    if (r->kind == 3 && !(d[3] & 0x0007f000u))
        return RL_PS_BUF_CONTROL;
    for (unsigned i = 0; r->kind != 3 && i < 4; ++i) {
        unsigned sel = (d[3] >> (3 * i)) & 7;
        if (sel == 2 || sel == 3)
            return RL_PS_BUF_CONTROL;
    }
    unsigned stride = d[1] >> 16, oob = d[3] >> 28;
    uint64_t span = d[2];
    if (oob != 3 || r->kind) {
        unsigned end = r->kind == 2 ? format_width((d[3] >> 12) & 127) : r->end;
        if (oob > 1 || !end || stride < end || (stride & 3))
            return RL_PS_BUF_LAYOUT;
        span = (uint64_t)stride * (d[2] - 1) + end;
    } else if (stride) {
        return RL_PS_BUF_LAYOUT;
    }
    need->va = ((uint64_t)(d[1] & 65535) << 32) | d[0];
    if (!need->va || (d[0] & 3) || span > (UINT64_C(1) << 48) - need->va)
        return RL_PS_BUF_ADDRESS;
    if (span > UINT32_MAX)
        return RL_PS_BUF_LIMIT;
    need->bytes = (uint32_t)span;
    return RL_PS_BUF_OK;
}

static rl_ps_buf_error describe(const rl_ps_buf_view *v, const rl_ps_buf_recipe *r, rl_ps_buf_need *need)
{
    const uint32_t *h = v->data;
    const uint32_t *source;
    if (r->descriptor > 104 || (r->descriptor & 3) || (r->end & 3) || r->end > 4108 ||
        !(r->kind == 0 || (r->kind == 2 && !r->end) || (r->kind == 3 && r->end)))
        return RL_PS_BUF_SOURCE;
    if (r->source.producer) {
        if (r->source.producer > v->sites || r->source.word > RL_PS_WORD_LIMIT - 4)
            return RL_PS_BUF_SOURCE;
        unsigned site = r->source.producer - 1;
        const uint32_t *p = h + HEADER + SLOT * site;
        static const uint32_t empty[SLOT] = { 0 };
        if (!memcmp(p, empty, sizeof empty))
            return RL_PS_BUF_MISSING;
        if (p[0] != 1 || p[1] != RL_PS_NEED_BYTES || p[2] != h[0] || p[3] != h[1] ||
            p[4] != h[2] || p[5] != site || p[7] != h[3] || p[11] > RL_PS_WORD_LIMIT ||
            (p[11] & (p[11] - 1)) || p[11] < 4u + r->source.word)
            return RL_PS_BUF_SOURCE;
        source = p + 12 + r->source.word;
    } else {
        if (r->source.word || !v->launch || r->descriptor + 4 > v->user_words)
            return RL_PS_BUF_SOURCE;
        source = v->launch + r->descriptor;
    }
    need->epoch = ((uint64_t)h[1] << 32) | h[0];
    need->attempt = h[2];
    need->site = r->site;
    need->version = h[3];
    memcpy(need->descriptor, source, sizeof need->descriptor);
    return extent(r, need);
}

static rl_ps_buf_error plan(const rl_ps_buf_view *v, buffer_slot *slots, size_t *used)
{
    if (!v || !v->data || !v->memory || !v->recipe || !v->copies)
        return RL_PS_BUF_LENGTH;
    if (!v->sites || v->sites > RL_PS_SITE_LIMIT || !v->uses || v->uses > RL_PS_BUF_USES ||
        v->capacity < RL_PS_BUF_DIRECTORY || v->capacity > UINT32_MAX / 4 || v->user_words > 32)
        return RL_PS_BUF_LIMIT;
    if (v->data_words != HEADER + SLOT * v->sites + RL_PS_BUF_RECORD * v->uses)
        return RL_PS_BUF_LENGTH;
    if (v->data[2] > v->repeats || v->repeats > RL_PS_REPEATS)
        return RL_PS_BUF_LIMIT;
    if (!(v->data[0] | v->data[1]))
        return RL_PS_BUF_STALE;
    *used = RL_PS_BUF_DIRECTORY;
    uint32_t attempts = 0;
    for (size_t i = 0; i < v->uses; ++i) {
        const rl_ps_buf_recipe *r = &v->recipe[i];
        if (i && v->recipe[i - 1].site >= r->site)
            return RL_PS_BUF_DUPLICATE;
        buffer_slot *s = &slots[i];
        s->error = describe(v, r, &s->need);
        if (s->error == RL_PS_BUF_SOURCE)
            return s->error;
        const rl_ps_buf_copy *copy = &v->copies[i];
        const rl_ps_buf_need *old = &copy->need;
        if (!old->bytes && !copy->data && !copy->length)
            continue;
        if (s->error || copy->validated_attempt != s->need.attempt ||
            old->attempt >= s->need.attempt || old->epoch != s->need.epoch ||
            old->site != r->site || old->version != s->need.version || old->va != s->need.va ||
            old->bytes != s->need.bytes || memcmp(old->descriptor, s->need.descriptor, sizeof old->descriptor))
            return RL_PS_BUF_STALE;
        uint32_t bit = 1u << old->attempt;
        if (attempts & bit)
            return RL_PS_BUF_DUPLICATE;
        attempts |= bit;
        if (!copy->data)
            return RL_PS_BUF_UNMAPPED;
        if (copy->length != old->bytes)
            return RL_PS_BUF_LENGTH;
        if (copy->length > (v->capacity - *used) * 4)
            return RL_PS_BUF_LIMIT;
        s->base = (uint32_t)*used;
        *used += (copy->length + 3) / 4;
    }
    return RL_PS_BUF_OK;
}

rl_ps_buf_error rl_ps_buf_request(const rl_ps_buf_view *v, const rl_ps_request *q, rl_ps_buf_need *need)
{
    buffer_slot slots[RL_PS_BUF_USES] = { 0 };
    size_t used;
    rl_ps_buf_error err = plan(v, slots, &used);
    if (err)
        return err;
    if (!need || !q || q->claimed != 1 || q->kind != RL_PS_NEED_DESCRIPTOR ||
        q->epoch_lo != v->data[0] || q->epoch_hi != v->data[1] || q->attempt != v->data[2] ||
        q->root || q->version || q->offset || q->lo || q->hi || q->words)
        return RL_PS_BUF_CLAIM;
    for (size_t i = 0; i < v->uses; ++i) {
        if (v->recipe[i].site != q->site)
            continue;
        if (slots[i].base)
            return RL_PS_BUF_DUPLICATE;
        if (slots[i].error)
            return slots[i].error;
        if (v->repeats == RL_PS_REPEATS || slots[i].need.bytes > (v->capacity - used) * 4)
            return RL_PS_BUF_LIMIT;
        *need = slots[i].need;
        return RL_PS_BUF_OK;
    }
    return RL_PS_BUF_CLAIM;
}

rl_ps_buf_error rl_ps_buf_pack(rl_ps_buf_view *v)
{
    if (!v)
        return RL_PS_BUF_LENGTH;
    v->used = 0;
    buffer_slot slots[RL_PS_BUF_USES] = { 0 };
    size_t used;
    rl_ps_buf_error err = plan(v, slots, &used);
    if (err)
        return err;
    memset(v->memory, 0, RL_PS_BUF_DIRECTORY * sizeof(uint32_t));
    uint32_t *record = v->data + HEADER + SLOT * v->sites;
    for (size_t i = 0; i < v->uses; ++i, record += RL_PS_BUF_RECORD) {
        buffer_slot *s = &slots[i];
        const rl_ps_buf_need *n = &s->need;
        memset(record, 0, RL_PS_BUF_RECORD * sizeof(uint32_t));
        if (!s->base && (!s->error || s->error == RL_PS_BUF_MISSING))
            continue;
        rl_ps_desc_write(record, s->base ? RL_PS_DESC_READY : RL_PS_DESC_INVALID,
                         n->epoch, n->attempt, n->site, n->version);
        memcpy(record + 6, n->descriptor, sizeof n->descriptor);
        if (!s->base)
            continue;
        uint32_t dir[] = { s->base, n->bytes, n->descriptor[1] >> 16, n->descriptor[2] };
        memcpy(v->memory + 4 * i, dir, sizeof dir);
        memcpy(record + 10, dir, sizeof dir);
        uint32_t *dst = v->memory + s->base;
        dst[(n->bytes - 1) / 4] = 0;
        memcpy(dst, v->copies[i].data, n->bytes);
    }
    v->used = used;
    return RL_PS_BUF_OK;
}
