/**
 * @file fxpreset.c
 * @brief Reading a ReShade-style INI preset: see relift/fxpreset.h.
 */
#include <relift/fxpreset.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static void put(char *dst, const char *src, size_t n)
{
    size_t k = n < RL_FX_TEXT - 1 ? n : RL_FX_TEXT - 1;
    memcpy(dst, src, k);
    dst[k] = 0;
}

static void trim(const char **s, size_t *n)
{
    while (*n && isspace((unsigned char)**s))
        (*s)++, (*n)--;
    while (*n && isspace((unsigned char)(*s)[*n - 1]))
        (*n)--;
}

static bool add_technique(rl_fx_preset *p, const char *item, size_t n, size_t order)
{
    trim(&item, &n);
    const char *at = memchr(item, '@', n);
    if (!n || !at)
        return true;
    rl_fx_technique *t = realloc(p->techniques, (p->ntechniques + 1) * sizeof *t);
    if (!t)
        return false;
    p->techniques = t;
    t = &p->techniques[p->ntechniques++];
    memset(t, 0, sizeof *t);
    put(t->name, item, (size_t)(at - item));
    put(t->file, at + 1, n - (size_t)(at - item) - 1);
    t->order = order;
    return true;
}

static int by_order(const void *a, const void *b)
{
    const rl_fx_technique *x = a, *y = b;
    return x->order < y->order ? -1 : x->order > y->order;
}

bool rl_fx_preset_parse(const char *text, rl_fx_preset *out)
{
    memset(out, 0, sizeof *out);
    char file[RL_FX_TEXT] = "";
    char *sorting = NULL, *techs = NULL;
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        size_t n = end ? (size_t)(end - line) : strlen(line);
        const char *s = line;
        line = end ? end + 1 : line + n;
        trim(&s, &n);
        if (!n || *s == '#' || *s == ';')
            continue;
        if (*s == '[') {
            const char *close = memchr(s, ']', n);
            if (close)
                put(file, s + 1, (size_t)(close - s - 1));
            continue;
        }
        const char *eq = memchr(s, '=', n);
        if (!eq)
            continue;
        const char *k = s, *v = eq + 1;
        size_t kn = (size_t)(eq - s), vn = n - kn - 1;
        trim(&k, &kn);
        trim(&v, &vn);
        if (!file[0]) {
            char **dst = kn == 10 && !strncmp(k, "Techniques", 10) ? &techs
                         : kn == 16 && !strncmp(k, "TechniqueSorting", 16) ? &sorting : NULL;
            if (dst) {
                free(*dst);
                *dst = malloc(vn + 1);
                if (!*dst)
                    goto fail;
                memcpy(*dst, v, vn);
                (*dst)[vn] = 0;
            }
            continue;
        }
        rl_fx_value *nv = realloc(out->values, (out->nvalues + 1) * sizeof *nv);
        if (!nv)
            goto fail;
        out->values = nv;
        nv = &out->values[out->nvalues++];
        put(nv->file, file, strlen(file));
        put(nv->key, k, kn);
        put(nv->text, v, vn);
    }
    if (techs) {
        size_t order = 0;
        for (const char *c = techs; *c;) {
            const char *comma = strchr(c, ',');
            size_t n = comma ? (size_t)(comma - c) : strlen(c);
            size_t rank = order;
            if (sorting) {
                rank = (size_t)-1;
                size_t pos = 0;
                for (const char *q = sorting; *q;) {
                    const char *qc = strchr(q, ',');
                    size_t qn = qc ? (size_t)(qc - q) : strlen(q);
                    const char *a = q, *b = c;
                    size_t an = qn, bn = n;
                    trim(&a, &an);
                    trim(&b, &bn);
                    if (an == bn && !strncmp(a, b, an)) {
                        rank = pos;
                        break;
                    }
                    pos++;
                    q = qc ? qc + 1 : q + qn;
                }
                if (rank == (size_t)-1)
                    rank = 1000000 + order;
            }
            if (!add_technique(out, c, n, rank))
                goto fail;
            order++;
            c = comma ? comma + 1 : c + n;
        }
        qsort(out->techniques, out->ntechniques, sizeof *out->techniques, by_order);
    }
    free(techs);
    free(sorting);
    return true;
fail:
    free(techs);
    free(sorting);
    rl_fx_preset_free(out);
    return false;
}

const char *rl_fx_preset_get(const rl_fx_preset *p, const char *file, const char *key)
{
    for (size_t i = p->nvalues; i-- > 0;)
        if (!strcmp(p->values[i].file, file) && !strcmp(p->values[i].key, key))
            return p->values[i].text;
    return NULL;
}

size_t rl_fx_floats(const char *text, float *out, size_t max)
{
    size_t n = 0;
    for (const char *c = text; c && *c && n < max;) {
        char *end;
        float f = strtof(c, &end);
        if (end == c)
            break;
        out[n++] = f;
        c = *end == ',' ? end + 1 : end;
    }
    return n;
}

void rl_fx_preset_free(rl_fx_preset *p)
{
    free(p->techniques);
    free(p->values);
    memset(p, 0, sizeof *p);
}
