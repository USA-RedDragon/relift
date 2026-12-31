/** @file fast_store_owner_impl.h
 * @brief Included by mem.c so neither backing pointer escapes the VM lock. */
#include "fast_store_owner.h"
#include "ps_packed_locked.h"

struct rl_fast_store_owner {
    rl_ps_draw_owner owner;
    rl_fast_store_plan plan;
    unsigned buffer, picture, count;
    ps_change runs[128];
    uint32_t data[128][3];
};

static const char *fast_store_grants(rl_fast_store_owner *s, const rl_ps_draw_range *ranges, unsigned count)
{
    const rl_fast_store_plan *p = &s->plan;
    if (p->groups != 1 || !p->waves || p->waves > 2 || (p->waves == 1 && p->mask[1]) ||
        !p->capacity || p->capacity > 128 || !p->bytes || ((p->picture | p->bytes) & 3))
        return "FAST store shape";
    const uint32_t *d = p->descriptor;
    uint64_t base = d[0] | ((uint64_t)(d[1] & 65535) << 32);
    uint32_t stride = d[1] >> 16;
    uint64_t extent = (uint64_t)stride * d[2];
    if ((base & 3) || (stride & 3) || stride < 12 || stride >= (1u << 14) || !d[2] ||
        d[3] != 0x14fac || extent > (UINT64_C(1) << 48) - base)
        return "FAST store descriptor";
    s->buffer = s->picture = count;
    for (unsigned i = 0; i < count; ++i) {
        if (!ranges[i].target)
            continue;
        if (ranges[i].addr == base && ranges[i].bytes == extent && s->buffer == count)
            s->buffer = i;
        else if (ranges[i].addr == p->picture && ranges[i].bytes == p->bytes && s->picture == count)
            s->picture = i;
        else
            return "FAST store grant";
    }
    return s->buffer == count || s->picture == count ? "FAST store grant" : NULL;
}

const char *rl_fast_store_begin(rl_fast_store_owner **out, rl_ps_ownership mode, const rl_fast_store_plan *plan,
                                const rl_ps_draw_range *ranges, unsigned count)
{
    if (!out || *out || mode != RL_PS_ISOLATED_FIXTURE || !plan || !ranges || count < 3 || count > RL_PS_DRAW_RANGES)
        return "FAST store isolated draw";
    rl_fast_store_owner *s = calloc(1, sizeof *s);
    if (!s)
        return "FAST store allocation";
    s->plan = *plan;
    const char *why = fast_store_grants(s, ranges, count);
    if (!why) {
        if (!rl_ps_versions_lock())
            why = "FAST store writers";
        else {
            why = rl_ps_draw_own_locked(&s->owner, ranges, count);
            rl_ps_versions_unlock();
        }
    }
    if (why)
        free(s);
    else
        *out = s;
    return why;
}

static const char *fast_store_stage(rl_fast_store_owner *s, const uint32_t *tail, size_t words)
{
    const rl_fast_store_plan *p = &s->plan;
    if (!tail || words != 1 + p->capacity * 11 || tail[0] > p->capacity)
        return "FAST store capacity";
    unsigned n = 0;
    for (unsigned slot = 0; slot < 64 * p->waves; ++slot) {
        unsigned wave = slot / 64, lane = slot % 64;
        if (!(p->mask[wave] & (UINT64_C(1) << lane)))
            continue;
        if (n >= tail[0])
            return "FAST store missing issue";
        const uint32_t *row = tail + 1 + 11 * n;
        const rl_fast_issue *pin = &p->issue[slot];
        if (row[0] != 1 || row[9] != wave || row[10] != lane || memcmp(row + 1, p->descriptor, 16) ||
            row[5] != pin->index || memcmp(row + 6, pin->data, 12))
            return "FAST store issue";
        if (row[5] >= p->descriptor[2])
            return "FAST store index";
        size_t offset = (size_t)row[5] * (p->descriptor[1] >> 16);
        for (unsigned j = 0; j < n; ++j)
            if (s->runs[j].start == offset)
                return "FAST store collision";
        s->runs[n] = (ps_change){ offset, 12 };
        memcpy(s->data[n], row + 6, 12);
        ++n;
    }
    s->count = n;
    return n == tail[0] ? NULL : "FAST store extra issue";
}

static void fast_store_run(uint8_t *guest, uint64_t addr, void *data, size_t bytes)
{
    ps_change change = { 0, bytes };
    ps_plane plane = { .image.address = addr, .packed = data, .changes = &change, .count = 1 };
    ps_plane_store_locked(&plane, guest);
}

static const char *fast_store_commit_locked(rl_fast_store_owner *s, const atomic_bool *cancelled,
                                            uint8_t *pixels)
{
    const rl_ps_draw_range buffer = s->owner.ranges[s->buffer].range;
    ps_plane planes[2] = {
        { .image.address = buffer.addr, .bytes = buffer.bytes },
        { .image.address = s->plan.picture, .bytes = s->plan.bytes }
    };
    uint8_t *guest[2] = { NULL, NULL };
    const char *why = pix1_targets_locked(&s->owner, planes, 2, guest);
    if (why && !strcmp(why, "PIX1 cold backing"))
        return guest[0] ? "FAST store cold picture" : "FAST store cold buffer";
    if (why)
        return why;
    if (atomic_load_explicit(cancelled, memory_order_acquire))
        return "FAST store cancelled";
    if (rl_vkdev_lost())
        return "FAST store device lost";
    for (unsigned i = 0; i < s->count; ++i) {
        ps_change run = s->runs[i];
        fast_store_run(guest[0] + run.start, buffer.addr + run.start, s->data[i], run.bytes);
    }
    fast_store_run(guest[1], s->plan.picture, pixels, s->plan.bytes);
    return NULL;
}

const char *rl_fast_store_finish(rl_fast_store_owner **handle, bool clean, const atomic_bool *cancelled,
                                 const uint32_t *tail, size_t words, const void *picture, size_t bytes)
{
    if (!handle || !*handle)
        return "FAST store closed";
    rl_fast_store_owner *s = *handle;
    *handle = NULL;
    const char *why = !clean || !cancelled || !picture || bytes != s->plan.bytes
                          ? "FAST store incomplete" : fast_store_stage(s, tail, words);
    uint8_t *pixels = NULL;
    if (!why) {
        pixels = malloc(bytes);
        if (!pixels)
            why = "FAST store allocation";
    }
    if (!why) {
        memcpy(pixels, picture, bytes);
        why = pix1_lock();
        if (!why) {
            why = fast_store_commit_locked(s, cancelled, pixels);
            rl_ps_versions_unlock();
        }
    }
    free(pixels);
    free(s);
    return why;
}
