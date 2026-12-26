/**
 * @file image.c
 * @brief The load image of a XEX: "RLX3", version 1, base, size, entry, stack
 * size, TLS, the sections, the imports, the image bytes. All big-endian.
 */
#include "xbox360.h"

#include <stdlib.h>
#include <string.h>

struct rd {
    const uint8_t *p;
    size_t n, at;
    int bad;
};

static uint32_t u32(struct rd *r)
{
    if (r->at + 4 > r->n) {
        r->bad = 1;
        return 0;
    }
    const uint8_t *b = r->p + r->at;
    r->at += 4;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static const uint8_t *bytes(struct rd *r, uint32_t n)
{
    if (r->at + n > r->n || r->at + n < r->at) {
        r->bad = 1;
        return NULL;
    }
    const uint8_t *b = r->p + r->at;
    r->at += n;
    return b;
}

int rl_xbox360_image_parse(rl_xbox360_image *out, const uint8_t *p, size_t len)
{
    memset(out, 0, sizeof *out);
    struct rd r = {p, len, 0, 0};
    if (len < 8 || memcmp(p, "RLX3", 4) != 0)
        return -1;
    r.at = 4;
    if (u32(&r) != 1)
        return -1;
    out->base = u32(&r);
    out->size = u32(&r);
    out->entry = u32(&r);
    out->stack = u32(&r);
    for (int i = 0; i < 4; i++)
        out->tls[i] = u32(&r);
    out->nsec = u32(&r);
    if (r.bad || out->nsec > 256)
        return -1;
    out->sec = calloc(out->nsec ? out->nsec : 1, sizeof *out->sec);
    if (!out->sec)
        return -1;
    for (uint32_t i = 0; i < out->nsec; i++) {
        out->sec[i].addr = u32(&r);
        out->sec[i].size = u32(&r);
        out->sec[i].flags = u32(&r);
    }
    out->nimp = u32(&r);
    if (r.bad || out->nimp > 65536 || out->nimp > len) {
        rl_xbox360_image_free(out);
        return -1;
    }
    out->imp = calloc(out->nimp ? out->nimp : 1, sizeof *out->imp);
    out->names = malloc(len + 1);
    if (!out->imp || !out->names) {
        rl_xbox360_image_free(out);
        return -1;
    }
    char *pool = out->names;
    for (uint32_t i = 0; i < out->nimp; i++) {
        rl_xbox360_import *m = &out->imp[i];
        m->at = u32(&r);
        m->thunk = u32(&r);
        m->ordinal = u32(&r);
        uint32_t n = u32(&r);
        const uint8_t *b = bytes(&r, n);
        if (!b)
            break;
        memcpy(pool, b, n);
        pool[n] = 0;
        m->library = pool;
        pool += n + 1;
    }
    out->memory_len = u32(&r);
    out->memory = bytes(&r, out->memory_len);
    if (r.bad || !out->memory || out->memory_len > out->size || out->entry < out->base ||
        out->entry - out->base >= out->size) {
        rl_xbox360_image_free(out);
        return -1;
    }
    return 0;
}

void rl_xbox360_image_free(rl_xbox360_image *im)
{
    free(im->sec);
    free(im->imp);
    free(im->names);
    memset(im, 0, sizeof *im);
}
