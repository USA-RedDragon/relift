/**
 * @file nvn_mirror_index.h
 * @brief Find the mirrors a dirty guest run intersects without changing upload order.
 */
#ifndef NVN_MIRROR_INDEX_H
#define NVN_MIRROR_INDEX_H

#include <stdint.h>
#include <stdlib.h>

/** @brief Guest bytes [lo, hi), largest end through this entry, and index in the live mirror list. */
typedef struct nvn_mirror_range {
    uint64_t lo, hi, through;
    uint32_t index;
} nvn_mirror_range;

static inline int nvn_mirror_range_cmp(const void *a, const void *b)
{
    const nvn_mirror_range *x = a, *y = b;
    return (x->lo > y->lo) - (x->lo < y->lo);
}

/** @brief Sort by start; the running maximum of ends keeps even a long enclosing alias searchable. */
static inline void nvn_mirror_index_build(nvn_mirror_range *v, uint32_t n)
{
    qsort(v, n, sizeof *v, nvn_mirror_range_cmp);
    uint64_t end = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (v[i].hi > end)
            end = v[i].hi;
        v[i].through = end;
    }
}

/** @brief Returns live list indices in their original order, or UINT32_MAX to use the full walk. */
static inline uint32_t nvn_mirror_index_find(const nvn_mirror_range *v, uint32_t n, uint64_t lo, uint64_t hi,
                                             uint32_t *hits, uint32_t cap)
{
    uint32_t l = 0, r = n;
    while (l < r) {
        uint32_t mid = l + (r - l) / 2;
        if (v[mid].through <= lo)
            l = mid + 1;
        else
            r = mid;
    }
    uint32_t count = 0;
    for (; l < n && v[l].lo < hi; l++) {
        if (v[l].hi <= lo)
            continue;
        if (count == cap)
            return UINT32_MAX;
        uint32_t j = count++;
        while (j && hits[j - 1] > v[l].index) {
            hits[j] = hits[j - 1];
            j--;
        }
        hits[j] = v[l].index;
    }
    return count;
}

#endif
