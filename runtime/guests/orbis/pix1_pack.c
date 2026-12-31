/** @file pix1_pack.c
 * @brief Encode PIX1 metadata and retained FAST v2 copies without guest access. */
#include "pix1_pack.h"
#include <string.h>

static const char *ranges(const rl_pix1_source *s, uint32_t *bytes)
{
    const uint64_t limit = UINT64_C(1) << 48;
    uint64_t end = 0, total = 0;
    for (uint32_t i = 0; i < s->range_count; ++i) {
        const rl_pix1_range *r = s->ranges + i;
        if (!r->bytes)
            return "PIX1 empty";
        if ((r->addr | r->bytes) & 3)
            return "PIX1 misaligned";
        if (r->addr >= limit || r->bytes > limit - r->addr)
            return "PIX1 past 48 bits";
        if (i && r->addr < s->ranges[i - 1].addr)
            return "PIX1 unsorted";
        if (r->addr < end)
            return "PIX1 overlap";
        if (!r->copy)
            return "PIX1 missing copy";
        end = r->addr + r->bytes;
        total += r->bytes;
        if (total > 0xfffffffc)
            return "PIX1 packed overflow";
    }
    *bytes = total ? (uint32_t)total : 4;
    return NULL;
}

static const char *slots(const rl_pix1_source *s, const rl_pix1_pair **list, uint32_t *count)
{
    for (uint32_t i = 0; i < s->pair_count; ++i) {
        const rl_pix1_pair *p = s->pairs + i;
        if (!p->use_id || p->use_id > s->use_count)
            return "PIX1 use ID";
        if (!p->view)
            return "PIX1 missing view";
        uint32_t j = 0;
        while (j < *count && list[j]->use_id != p->use_id)
            ++j;
        if (j == *count) {
            if (j == s->slot_capacity)
                return "PIX1 slot limit";
            list[(*count)++] = p;
        } else {
            const rl_pix1_pair *old = list[j];
            if (old->view != p->view || old->version != p->version ||
                memcmp(old->image, p->image, sizeof p->image) ||
                memcmp(old->sampler, p->sampler, sizeof p->sampler))
                return "PIX1 duplicate use";
        }
    }
    return NULL;
}

const char *rl_pix1_pack(const rl_pix1_source *s, void *memory, size_t capacity, rl_pix1_packed *out)
{
    if (!s || !out || (s->range_count && !s->ranges) || (s->pair_count && !s->pairs))
        return "PIX1 missing input";
    if (s->range_capacity > RL_PIX1_ROWS || s->range_count > s->range_capacity)
        return "PIX1 row limit";
    if (s->range_capacity && !s->range_count)
        return "PIX1 empty";
    if (s->slot_capacity > RL_PIX1_SLOTS || (!s->slot_capacity && s->pair_count))
        return "PIX1 slot limit";
    if (!!s->slot_capacity != !!s->use_count)
        return "PIX1 use ID";
    for (unsigned i = 0; i < 32; ++i)
        if (!(s->written & (UINT32_C(1) << i)) && s->users[i])
            return "PIX1 nonzero padding";
    uint32_t words = RL_PIX1_PREFIX + RL_PIX1_ROW_WORDS * s->range_capacity;
    uint32_t directory = RL_PIX1_PAIR_WORDS * s->slot_capacity;
    uint32_t bytes = 0;
    const char *why = ranges(s, &bytes);
    if (why)
        return why;
    if (4 * words > s->max_storage_bytes || 4 * directory > s->max_storage_bytes || bytes > s->max_storage_bytes)
        return "PIX1 device limit";
    if (!memory || capacity < bytes)
        return "PIX1 short buffer";
    const rl_pix1_pair *list[RL_PIX1_SLOTS];
    uint32_t count = 0;
    why = slots(s, list, &count);
    if (why)
        return why;

    uint32_t *h = out->header;
    memcpy(h, s->users, sizeof s->users);
    memset(h + 32, 0, (words - 32) * sizeof *h);
    h[34] = s->range_count;
    h[35] = s->range_capacity;
    h[36] = s->range_capacity ? RL_PIX1_PREFIX : 0;
    h[42] = 2;
    h[43] = words;
    h[44] = 1;
    h[45] = s->slot_capacity;
    uint32_t offset = 0;
    if (!s->range_count)
        memset(memory, 0, 4);
    for (uint32_t i = 0; i < s->range_count; ++i) {
        const rl_pix1_range *r = s->ranges + i;
        uint32_t *row = h + RL_PIX1_PREFIX + RL_PIX1_ROW_WORDS * i;
        row[0] = (uint32_t)r->addr;
        row[1] = (uint32_t)(r->addr >> 32);
        row[2] = (uint32_t)r->bytes;
        row[3] = 7;
        row[4] = offset;
        out->versions[i] = r->version;
        memcpy((uint8_t *)memory + offset, r->copy, row[2]);
        offset += row[2];
    }
    memset(out->directory, 0, directory * sizeof(uint32_t));
    memset(out->slots, 0, s->slot_capacity * sizeof out->slots[0]);
    for (uint32_t i = 0; i < count; ++i) {
        const rl_pix1_pair *p = list[i];
        uint32_t *row = out->directory + RL_PIX1_PAIR_WORDS * i;
        row[0] = p->use_id;
        row[1] = 1;
        memcpy(row + 2, p->image, sizeof p->image);
        memcpy(row + 10, p->sampler, sizeof p->sampler);
        out->slots[i].view = p->view;
        out->slots[i].version = p->version;
    }
    out->header_words = words;
    out->directory_words = directory;
    out->memory_bytes = bytes;
    out->slot_count = count;
    out->fault = 0;
    return NULL;
}
