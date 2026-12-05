/**
 * @file gorder.c
 * @brief The guest byte-order layer (gorder.h).
 */
#include "gorder.h"
#include "linux_priv.h"

#include <string.h>

bool lx_guest_big;

/** @brief Whether the host is big-endian. */
static bool host_big(void) { return __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__; }

/** @brief Whether guest numbers are stored the other way round from the host's. */
static bool swapped(void) { return lx_guest_big != host_big(); }

uint16_t lx_g16(uint16_t v) { return swapped() ? __builtin_bswap16(v) : v; }

uint32_t lx_g32(uint32_t v) { return swapped() ? __builtin_bswap32(v) : v; }

uint64_t lx_g64(uint64_t v) { return swapped() ? __builtin_bswap64(v) : v; }

bool lx_get_u16(uint64_t a, uint16_t *v)
{
    if (!lx_get(v, a, 2))
        return false;
    *v = lx_g16(*v);
    return true;
}

bool lx_get_u32(uint64_t a, uint32_t *v)
{
    if (!lx_get(v, a, 4))
        return false;
    *v = lx_g32(*v);
    return true;
}

bool lx_get_u64(uint64_t a, uint64_t *v)
{
    if (!lx_get(v, a, 8))
        return false;
    *v = lx_g64(*v);
    return true;
}

bool lx_put_u16(uint64_t a, uint16_t v)
{
    v = lx_g16(v);
    return lx_put(a, &v, 2);
}

bool lx_put_u32(uint64_t a, uint32_t v)
{
    v = lx_g32(v);
    return lx_put(a, &v, 4);
}

bool lx_put_u64(uint64_t a, uint64_t v)
{
    v = lx_g64(v);
    return lx_put(a, &v, 8);
}

bool lx_get_u32s(uint64_t a, uint32_t *v, size_t n)
{
    if (!lx_get(v, a, 4 * (uint64_t)n))
        return false;
    for (size_t i = 0; i < n; i++)
        v[i] = lx_g32(v[i]);
    return true;
}

bool lx_get_u64s(uint64_t a, uint64_t *v, size_t n)
{
    if (!lx_get(v, a, 8 * (uint64_t)n))
        return false;
    for (size_t i = 0; i < n; i++)
        v[i] = lx_g64(v[i]);
    return true;
}

bool lx_put_u32s(uint64_t a, const uint32_t *v, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!lx_put_u32(a + 4 * i, v[i]))
            return false;
    return true;
}

bool lx_put_u64s(uint64_t a, const uint64_t *v, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!lx_put_u64(a + 8 * i, v[i]))
            return false;
    return true;
}

/**
 * @brief Walks the layout, swapping each field of buf in place when buf is
 * set and the orders differ; returns the bytes covered, or 0 when the
 * layout is malformed.
 */
static size_t walk(const char *layout, uint8_t *buf)
{
    size_t at = 0;
    for (const char *p = layout; *p;) {
        size_t n = 0;
        bool counted = false;
        while (*p >= '0' && *p <= '9') {
            n = n * 10 + (size_t)(*p++ - '0');
            counted = true;
        }
        if (!counted)
            n = 1;
        size_t w;
        switch (*p++) {
        case 'b': w = 1; break;
        case 'h': w = 2; break;
        case 'w': w = 4; break;
        case 'q': w = 8; break;
        default: return 0;
        }
        if (buf && w > 1 && swapped()) {
            for (size_t i = 0; i < n; i++) {
                uint8_t *f = buf + at + i * w;
                for (size_t k = 0; k < w / 2; k++) {
                    uint8_t t = f[k];
                    f[k] = f[w - 1 - k];
                    f[w - 1 - k] = t;
                }
            }
        }
        at += n * w;
    }
    return at;
}

size_t lx_layout_bytes(const char *layout) { return walk(layout, NULL); }

void lx_order(void *buf, const char *layout) { walk(layout, buf); }

void lx_order_n(void *buf, const char *layout, size_t n)
{
    size_t size = lx_layout_bytes(layout);
    for (size_t i = 0; i < n; i++)
        walk(layout, (uint8_t *)buf + i * size);
}

bool lx_get_as(void *dst, uint64_t a, const char *layout)
{
    size_t n = lx_layout_bytes(layout);
    if (!n || !lx_get(dst, a, n))
        return false;
    lx_order(dst, layout);
    return true;
}

bool lx_put_as(uint64_t a, const void *src, const char *layout)
{
    uint8_t tmp[1024];
    size_t n = lx_layout_bytes(layout);
    if (!n || n > sizeof tmp)
        return false;
    memcpy(tmp, src, n);
    lx_order(tmp, layout);
    return lx_put(a, tmp, n);
}
