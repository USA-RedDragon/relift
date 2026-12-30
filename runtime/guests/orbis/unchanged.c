#include "unchanged.h"

#include <stdlib.h>

enum { WINDOW = 4096, ALIASES = 262144, INDEX_BYTES = 13 * 1024 * 1024 };

typedef struct interval {
    struct interval *child[2];
    uint64_t start, end, maximum;
    unsigned slot;
    int height;
} interval;

typedef struct {
    uint64_t addr, version;
    size_t bytes, count;
    interval *aliases;
} observation;

typedef struct {
    observation entries[WINDOW];
    interval *root;
    size_t used;
    unsigned cursor;
} version_index;

_Static_assert(sizeof(version_index) + ALIASES * sizeof(interval) <= INDEX_BYTES, "version index budget");

static version_index *records;
static uint64_t serial;

static uint64_t advance(unsigned slot)
{
    return serial == UINT64_MAX / WINDOW ? 0 : ++serial * WINDOW + slot;
}

void rl_versions_reset_locked(void)
{
    if (!records)
        return;
    for (unsigned i = 0; i < WINDOW && records->entries[i].aliases; ++i)
        free(records->entries[i].aliases);
    free(records);
    records = NULL;
}

static int height(const interval *s) { return s ? s->height : 0; }

static void refresh(interval *s)
{
    int l = height(s->child[0]), r = height(s->child[1]);
    s->height = 1 + (l > r ? l : r);
    s->maximum = s->end;
    for (unsigned i = 0; i < 2; ++i)
        if (s->child[i] && s->child[i]->maximum > s->maximum)
            s->maximum = s->child[i]->maximum;
}

static interval *promote(interval *s, unsigned side)
{
    interval *top = s->child[side];
    s->child[side] = top->child[!side];
    top->child[!side] = s;
    refresh(s);
    refresh(top);
    return top;
}

static interval *balance(interval *s)
{
    refresh(s);
    int skew = height(s->child[1]) - height(s->child[0]);
    if (skew >= -1 && skew <= 1)
        return s;
    unsigned side = skew > 0;
    interval *heavy = s->child[side];
    if (height(heavy->child[!side]) > height(heavy->child[side]))
        s->child[side] = promote(heavy, !side);
    return promote(s, side);
}

static unsigned direction(const interval *root, const interval *node)
{
    return node->start != root->start ? node->start > root->start : node->slot > root->slot;
}

static interval *insert(interval *root, interval *node)
{
    if (!root)
        return node;
    unsigned side = direction(root, node);
    root->child[side] = insert(root->child[side], node);
    return balance(root);
}

static interval *erase(interval *root, interval *node)
{
    if (root == node) {
        if (!root->child[0] || !root->child[1])
            return root->child[0] ? root->child[0] : root->child[1];
        interval *next = root->child[1];
        while (next->child[0])
            next = next->child[0];
        next->child[1] = erase(root->child[1], next);
        next->child[0] = root->child[0];
        return balance(next);
    }
    unsigned side = direction(root, node);
    root->child[side] = erase(root->child[side], node);
    return balance(root);
}

static void invalidate(const interval *node, uint64_t addr, uint64_t end)
{
    if (!node || node->maximum <= addr)
        return;
    invalidate(node->child[0], addr, end);
    if (node->start >= end)
        return;
    if (node->end > addr)
        records->entries[node->slot].version = advance(node->slot);
    invalidate(node->child[1], addr, end);
}

void rl_versions_write_locked(uint64_t addr, size_t bytes)
{
    if (!records || !bytes)
        return;
    invalidate(records->root, addr, bytes > UINT64_MAX - addr ? UINT64_MAX : addr + bytes);
}

uint64_t rl_versions_record_locked(uint64_t addr, size_t bytes, const rl_fragment_projection *pages)
{
    size_t n = pages->count[0];
    if (!pages->epoch || !n || pages->count[1] || serial == UINT64_MAX / WINDOW)
        return 0;
    if (!records)
        records = calloc(1, sizeof *records);
    if (!records || n > ALIASES - records->used)
        return 0;
    interval *aliases = malloc(n * sizeof *aliases);
    if (!aliases)
        return 0;
    unsigned slot = records->cursor;
    records->cursor = (slot + 1) % WINDOW;
    observation *entry = &records->entries[slot];
    for (size_t i = 0; i < entry->count; ++i)
        records->root = erase(records->root, &entry->aliases[i]);
    records->used -= entry->count;
    free(entry->aliases);
    for (size_t i = 0; i < n; ++i) {
        const rl_orbis_direct_run *r = &pages->inverse[0][i];
        aliases[i] = (interval){ .start = r->addr, .end = r->addr + r->size,
                                 .maximum = r->addr + r->size, .slot = slot, .height = 1 };
        records->root = insert(records->root, &aliases[i]);
    }
    records->used += n;
    *entry = (observation){ addr, advance(slot), bytes, n, aliases };
    return entry->version;
}

static observation *lookup(uint64_t version)
{
    if (!records || !version)
        return NULL;
    observation *entry = &records->entries[version % WINDOW];
    return entry->version == version ? entry : NULL;
}

bool rl_versions_match_locked(uint64_t addr, size_t bytes, uint64_t version)
{
    const observation *entry = lookup(version);
    return entry && entry->addr == addr && entry->bytes == bytes;
}

const char *rl_versions_publish_locked(uint64_t *version, uint64_t addr, const uint8_t *before,
                                       const uint8_t *after, size_t bytes)
{
    observation *owner = lookup(*version);
    bool within = owner && bytes && addr >= owner->addr && bytes <= owner->bytes &&
                  addr - owner->addr <= owner->bytes - bytes;
    const char *reason = rl_orbis_draw_publish(addr, before, after, bytes, true);
    *version = !reason && within && owner->version != *version ? owner->version : 0;
    return reason;
}
