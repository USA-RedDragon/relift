/**
 * @file ser.h
 * @brief Little-endian writer and reader for save states: a writer with no
 * buffer only counts bytes, so the same code sizes and saves a state.
 */
#ifndef RELIFT_ATARIST_SER_H
#define RELIFT_ATARIST_SER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct rl_stw {
    uint8_t *p;
    size_t n;
    size_t cap;
    bool bad;
} rl_stw;

typedef struct rl_str {
    const uint8_t *p;
    size_t n;
    size_t pos;
    bool bad;
} rl_str;

static inline void stw_bytes(rl_stw *w, const void *b, size_t n)
{
    if (w->p) {
        if (w->n + n <= w->cap)
            memcpy(w->p + w->n, b, n);
        else
            w->bad = true;
    }
    w->n += n;
}

static inline void stw_u8(rl_stw *w, uint8_t v) { stw_bytes(w, &v, 1); }

static inline void stw_u16(rl_stw *w, uint16_t v)
{
    uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    stw_bytes(w, b, 2);
}

static inline void stw_u32(rl_stw *w, uint32_t v)
{
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    stw_bytes(w, b, 4);
}

static inline void stw_u64(rl_stw *w, uint64_t v)
{
    stw_u32(w, (uint32_t)v);
    stw_u32(w, (uint32_t)(v >> 32));
}

static inline void str_bytes(rl_str *r, void *out, size_t n)
{
    if (r->bad || r->pos + n > r->n) {
        r->bad = true;
        memset(out, 0, n);
        return;
    }
    memcpy(out, r->p + r->pos, n);
    r->pos += n;
}

static inline uint8_t str_u8(rl_str *r)
{
    uint8_t v;
    str_bytes(r, &v, 1);
    return v;
}

static inline uint16_t str_u16(rl_str *r)
{
    uint8_t b[2];
    str_bytes(r, b, 2);
    return (uint16_t)(b[0] | b[1] << 8);
}

static inline uint32_t str_u32(rl_str *r)
{
    uint8_t b[4];
    str_bytes(r, b, 4);
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static inline uint64_t str_u64(rl_str *r)
{
    uint64_t lo = str_u32(r);
    return lo | (uint64_t)str_u32(r) << 32;
}

#endif
