/**
 * @file image.c
 * @brief The load image of an RPX: "RLWU", version 1, entry, r13, r2, stack
 * size, the segments, the imports, the exports. All big-endian.
 */
#include "wiiu.h"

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

static char *text(struct rd *r, char **pool)
{
    uint32_t n = u32(r);
    const uint8_t *b = bytes(r, n);
    if (!b)
        return NULL;
    char *s = *pool;
    memcpy(s, b, n);
    s[n] = 0;
    *pool += n + 1;
    return s;
}

int rl_wiiu_image_parse(rl_wiiu_image *out, const uint8_t *p, size_t len)
{
    memset(out, 0, sizeof *out);
    struct rd r = {p, len, 0, 0};
    if (len < 8 || memcmp(p, "RLWU", 4) != 0)
        return -1;
    r.at = 4;
    if (u32(&r) != 1)
        return -1;
    out->entry = u32(&r);
    out->sda = u32(&r);
    out->sda2 = u32(&r);
    out->stack = u32(&r);
    out->nseg = u32(&r);
    if (r.bad || out->nseg > 4096)
        return -1;
    out->seg = calloc(out->nseg ? out->nseg : 1, sizeof *out->seg);
    /* Strings are copied into one pool the size of the image: names never outgrow it. */
    out->names = malloc(len + 1);
    char *pool = out->names;
    if (!out->seg || !out->names)
        goto fail;
    for (uint32_t i = 0; i < out->nseg; i++) {
        rl_wiiu_segment *s = &out->seg[i];
        s->addr = u32(&r);
        s->size = u32(&r);
        s->flags = u32(&r);
        s->data = bytes(&r, s->size);
        if (r.bad)
            goto fail;
    }
    out->nimp = u32(&r);
    if (r.bad || out->nimp > 1u << 20)
        goto fail;
    out->imp = calloc(out->nimp ? out->nimp : 1, sizeof *out->imp);
    if (!out->imp)
        goto fail;
    for (uint32_t i = 0; i < out->nimp; i++) {
        out->imp[i].at = u32(&r);
        out->imp[i].func = u32(&r);
        out->imp[i].module = text(&r, &pool);
        out->imp[i].name = text(&r, &pool);
        if (r.bad)
            goto fail;
    }
    uint32_t nexp = u32(&r);
    for (uint32_t i = 0; i < nexp && !r.bad; i++) {
        uint32_t at = u32(&r);
        char *name = text(&r, &pool);
        if (name && strcmp(name, "__preinit_user") == 0)
            out->preinit = at;
    }
    if (r.bad)
        goto fail;
    return 0;
fail:
    rl_wiiu_image_free(out);
    return -1;
}

void rl_wiiu_image_free(rl_wiiu_image *im)
{
    free(im->seg);
    free(im->imp);
    free(im->names);
    memset(im, 0, sizeof *im);
}
