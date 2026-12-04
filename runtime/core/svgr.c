/**
 * @file svgr.c
 * @brief The small SVG rasterizer (svgr.h): a tolerant XML reader, a CSS subset, a path flattener, an antialiased
 * scanline fill (8 sub-scanlines a row, exact coverage along each), a stroker made of pieces filled together, gradients and
 * clip masks.
 */
#include <relift/svgr.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SUB 8
#define MAX_DEPTH 48
#define FLAT_TOL 0.08f
#define MASK_CACHE 6

typedef struct vec {
    void *p;
    size_t n, cap, sz;
} vec;

static bool vec_push(vec *v, const void *item)
{
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 64;
        void *p = realloc(v->p, cap * v->sz);
        if (!p)
            return false;
        v->p = p;
        v->cap = cap;
    }
    memcpy((char *)v->p + v->n++ * v->sz, item, v->sz);
    return true;
}

enum { T_OTHER, T_SVG, T_G, T_PATH, T_CIRCLE, T_RECT, T_TEXT, T_STYLE, T_CLIP, T_LGRAD, T_STOP, T_DEFS };

typedef struct attr {
    const char *name, *val;
} attr;

typedef struct node {
    int tag, parent, first, last, next;
    int attr0, nattr;
    const char *text;
} node;

typedef struct sel_compound {
    const char *tag;
    const char *cls[4];
    int ncls;
} sel_compound;

typedef struct rule {
    sel_compound chain[4];
    int n, spec, order;
    const char *decl;
} rule;

typedef struct mat {
    float a, b, c, d, e, f;
} mat;

typedef struct paint {
    /** @brief 0 none, 1 color, 2 gradient, 3 currentColor. */
    int kind;
    uint32_t rgb;
    float a;
    int grad;
} paint;

typedef struct style {
    paint fill, stroke;
    float sw, opacity, fopacity, sopacity;
    uint32_t color;
    bool evenodd, clip_evenodd;
    int cap, join;
    float miter, font_size;
    int anchor;
    bool bold;
} style;

typedef struct mask {
    int node;
    mat m;
    uint8_t *px;
} mask;

typedef struct ctx {
    char *buf;
    vec nodes, attrs, rules, strs;
    const rl_svgr_opts *o;
    mat base;
    int depth;
    const char *only_id;
    bool inside, measure;
    float maxext;
    mask cache[MASK_CACHE];
    int cache_next;
    float *acc, *run;
    uint32_t accw;
    vec cross;
} ctx;

static node *N(ctx *c, int i) { return (node *)c->nodes.p + i; }
static const attr *A(ctx *c, int i) { return (const attr *)c->attrs.p + i; }

static const char *get(ctx *c, int n, const char *name)
{
    node *nd = N(c, n);
    for (int i = 0; i < nd->nattr; i++)
        if (!strcmp(A(c, nd->attr0 + i)->name, name))
            return A(c, nd->attr0 + i)->val;
    return NULL;
}

static int tag_of(const char *s)
{
    static const struct {
        const char *n;
        int t;
    } t[] = { { "svg", T_SVG }, { "g", T_G }, { "path", T_PATH }, { "circle", T_CIRCLE }, { "rect", T_RECT },
              { "text", T_TEXT }, { "style", T_STYLE }, { "clipPath", T_CLIP }, { "linearGradient", T_LGRAD },
              { "stop", T_STOP }, { "defs", T_DEFS } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(s, t[i].n))
            return t[i].t;
    return T_OTHER;
}

static bool is_name(char ch) { return isalnum((unsigned char)ch) || ch == '-' || ch == '_' || ch == ':' || ch == '.'; }

/** @brief Keeps a copy of s that lives as long as the document. */
static const char *keep(ctx *c, const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (!d)
        return "";
    memcpy(d, s, n);
    d[n] = 0;
    if (!vec_push(&c->strs, &d)) {
        free(d);
        return "";
    }
    return d;
}

/** @brief Reads the markup into nodes (attribute names and values are cut with NULs in place). */
static bool parse_xml(ctx *c, size_t len)
{
    char *s = c->buf, *end = c->buf + len;
    int cur = -1;
    while (s < end) {
        if (*s != '<') {
            char *t = s;
            while (s < end && *s != '<')
                s++;
            if (cur >= 0 && !N(c, cur)->text)
                N(c, cur)->text = keep(c, t, (size_t)(s - t));
            continue;
        }
        if (!strncmp(s, "<!--", 4)) {
            char *e = strstr(s + 4, "-->");
            if (!e)
                return false;
            s = e + 3;
            continue;
        }
        if (s[1] == '?' || s[1] == '!') {
            char *e = strchr(s, '>');
            if (!e)
                return false;
            s = e + 1;
            continue;
        }
        if (s[1] == '/') {
            char *e = strchr(s, '>');
            if (!e)
                return false;
            if (cur >= 0)
                cur = N(c, cur)->parent;
            s = e + 1;
            continue;
        }
        s++;
        char name[48];
        size_t nl = 0;
        while (s < end && is_name(*s)) {
            if (nl + 1 < sizeof name)
                name[nl++] = *s;
            s++;
        }
        name[nl] = 0;
        node nd = { tag_of(name), cur, -1, -1, -1, (int)c->attrs.n, 0, NULL };
        bool selfclose = false;
        while (s < end && *s != '>') {
            while (s < end && isspace((unsigned char)*s))
                s++;
            if (s >= end || *s == '>')
                break;
            if (*s == '/') {
                selfclose = true;
                s++;
                continue;
            }
            char *an = s;
            while (s < end && is_name(*s))
                s++;
            if (s == an) {
                s++;
                continue;
            }
            attr at = { an, "" };
            char *ae = s;
            while (s < end && isspace((unsigned char)*s))
                s++;
            if (s < end && *s == '=') {
                *ae = 0;
                s++;
                while (s < end && isspace((unsigned char)*s))
                    s++;
                if (s < end && (*s == '"' || *s == '\'')) {
                    char q = *s++;
                    at.val = s;
                    while (s < end && *s != q)
                        s++;
                    if (s >= end)
                        return false;
                    *s++ = 0;
                } else {
                    at.val = s;
                    while (s < end && !isspace((unsigned char)*s) && *s != '>' && *s != '/')
                        s++;
                    at.val = keep(c, at.val, (size_t)(s - at.val));
                }
            } else
                at.name = keep(c, an, (size_t)(ae - an));
            if (!vec_push(&c->attrs, &at))
                return false;
            nd.nattr++;
        }
        if (s >= end)
            return false;
        s++;
        int me = (int)c->nodes.n;
        if (!vec_push(&c->nodes, &nd))
            return false;
        if (cur >= 0) {
            node *p = N(c, cur);
            if (p->last >= 0)
                N(c, p->last)->next = me;
            else
                p->first = me;
            p->last = me;
        }
        if (!selfclose)
            cur = me;
    }
    return c->nodes.n > 0;
}

static const char *skip_ws(const char *s)
{
    while (*s && (isspace((unsigned char)*s) || *s == ','))
        s++;
    return s;
}

static bool num(const char **ps, float *out)
{
    const char *s = skip_ws(*ps);
    const char *b = s;
    if (*s == '+' || *s == '-')
        s++;
    bool digits = false;
    float v = 0;
    while (isdigit((unsigned char)*s)) {
        v = v * 10 + (float)(*s++ - '0');
        digits = true;
    }
    if (*s == '.') {
        s++;
        float f = 0.1f;
        while (isdigit((unsigned char)*s)) {
            v += f * (float)(*s++ - '0');
            f *= 0.1f;
            digits = true;
        }
    }
    if (!digits)
        return false;
    if ((*s == 'e' || *s == 'E') && (isdigit((unsigned char)s[1]) || ((s[1] == '-' || s[1] == '+') && isdigit((unsigned char)s[2])))) {
        s++;
        int sg = 1, e = 0;
        if (*s == '-' || *s == '+')
            sg = *s++ == '-' ? -1 : 1;
        while (isdigit((unsigned char)*s))
            e = e * 10 + (*s++ - '0');
        v *= powf(10.0f, (float)(sg * e));
    }
    *out = *b == '-' ? -v : v;
    *ps = s;
    return true;
}

static float fnum(const char *s, float def)
{
    float v;
    if (!s)
        return def;
    const char *p = s;
    if (!num(&p, &v))
        return def;
    if (*p == '%')
        v /= 100.0f;
    return v;
}

static bool starts(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }

static int hexv(char ch)
{
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

/** @brief A paint value: none, a color, currentColor, url(#id) (the id is returned in *url) or var(--x, fallback). */
static bool parse_paint(const char *s, paint *p, const char **url)
{
    while (isspace((unsigned char)*s))
        s++;
    if (starts(s, "var(")) {
        const char *q = strchr(s, ',');
        if (!q)
            return false;
        return parse_paint(q + 1, p, url);
    }
    if (starts(s, "none") || starts(s, "transparent")) {
        *p = (paint){ 0, 0, 0, -1 };
        return true;
    }
    if (starts(s, "currentColor")) {
        *p = (paint){ 3, 0, 1, -1 };
        return true;
    }
    if (starts(s, "url(")) {
        const char *q = s + 4;
        while (*q == ' ' || *q == '\'' || *q == '"')
            q++;
        if (*q == '#')
            q++;
        *url = q;
        *p = (paint){ 2, 0, 1, -1 };
        return true;
    }
    if (*s == '#') {
        int d[8], n = 0;
        while (n < 8 && hexv(s[1 + n]) >= 0) {
            d[n] = hexv(s[1 + n]);
            n++;
        }
        uint32_t rgb;
        float a = 1;
        if (n == 3)
            rgb = (uint32_t)((d[0] * 17) << 16 | (d[1] * 17) << 8 | d[2] * 17);
        else if (n == 6 || n == 8) {
            rgb = (uint32_t)((d[0] << 4 | d[1]) << 16 | (d[2] << 4 | d[3]) << 8 | (d[4] << 4 | d[5]));
            if (n == 8)
                a = (float)(d[6] << 4 | d[7]) / 255.0f;
        } else
            return false;
        *p = (paint){ 1, rgb, a, -1 };
        return true;
    }
    if (starts(s, "rgb")) {
        const char *q = strchr(s, '(');
        if (!q)
            return false;
        q++;
        float v[4] = { 0, 0, 0, 1 };
        int n = 0;
        while (n < 4 && num(&q, &v[n])) {
            if (*q == '%')
                v[n] = v[n] * 255.0f / 100.0f, q++;
            n++;
        }
        if (n < 3)
            return false;
        uint32_t rgb = (uint32_t)(fminf(255, fmaxf(0, v[0])) + 0.5f) << 16 | (uint32_t)(fminf(255, fmaxf(0, v[1])) + 0.5f) << 8 |
                       (uint32_t)(fminf(255, fmaxf(0, v[2])) + 0.5f);
        *p = (paint){ 1, rgb, v[3], -1 };
        return true;
    }
    static const struct {
        const char *n;
        uint32_t rgb;
    } named[] = { { "white", 0xffffff }, { "black", 0 }, { "red", 0xff0000 }, { "green", 0x008000 }, { "blue", 0x0000ff } };
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (starts(s, named[i].n)) {
            *p = (paint){ 1, named[i].rgb, 1, -1 };
            return true;
        }
    return false;
}

static mat mul(mat p, mat q)
{
    return (mat){ p.a * q.a + p.c * q.b, p.b * q.a + p.d * q.b, p.a * q.c + p.c * q.d, p.b * q.c + p.d * q.d,
                  p.a * q.e + p.c * q.f + p.e, p.b * q.e + p.d * q.f + p.f };
}

static void apply(const mat *m, float x, float y, float *ox, float *oy)
{
    *ox = m->a * x + m->c * y + m->e;
    *oy = m->b * x + m->d * y + m->f;
}

static bool invert(const mat *m, mat *r)
{
    float det = m->a * m->d - m->b * m->c;
    if (fabsf(det) < 1e-12f)
        return false;
    float id = 1 / det;
    r->a = m->d * id;
    r->b = -m->b * id;
    r->c = -m->c * id;
    r->d = m->a * id;
    r->e = (m->c * m->f - m->d * m->e) * id;
    r->f = (m->b * m->e - m->a * m->f) * id;
    return true;
}

static mat parse_transform(const char *s)
{
    mat m = { 1, 0, 0, 1, 0, 0 };
    while (s && *s) {
        s = skip_ws(s);
        const char *p = strchr(s, '(');
        if (!p)
            break;
        float v[6] = { 0 };
        int n = 0;
        const char *q = p + 1;
        while (n < 6 && num(&q, &v[n]))
            n++;
        mat t = { 1, 0, 0, 1, 0, 0 };
        if (starts(s, "translate"))
            t.e = v[0], t.f = n > 1 ? v[1] : 0;
        else if (starts(s, "scale"))
            t.a = v[0], t.d = n > 1 ? v[1] : v[0];
        else if (starts(s, "matrix") && n == 6)
            t = (mat){ v[0], v[1], v[2], v[3], v[4], v[5] };
        else if (starts(s, "rotate")) {
            float r = v[0] * 3.14159265f / 180.0f, cs = cosf(r), sn = sinf(r);
            t = (mat){ cs, sn, -sn, cs, 0, 0 };
            if (n == 3)
                t = mul(mul((mat){ 1, 0, 0, 1, v[1], v[2] }, t), (mat){ 1, 0, 0, 1, -v[1], -v[2] });
        }
        m = mul(m, t);
        const char *e = strchr(p, ')');
        s = e ? e + 1 : "";
    }
    return m;
}

static void parse_css(ctx *c, char *css)
{
    int order = (int)c->rules.n;
    char *s = css;
    while (*s) {
        while (*s && isspace((unsigned char)*s))
            s++;
        if (!*s)
            break;
        char *brace = strchr(s, '{');
        if (!brace)
            break;
        char *close = strchr(brace, '}');
        if (!close)
            break;
        *brace = 0;
        *close = 0;
        const char *decl = brace + 1;
        char *sel = s;
        while (sel && *sel) {
            char *comma = strchr(sel, ',');
            if (comma)
                *comma = 0;
            rule r;
            memset(&r, 0, sizeof r);
            r.decl = decl;
            r.order = order++;
            char *t = sel;
            while (*t && r.n < 4) {
                while (*t && isspace((unsigned char)*t))
                    t++;
                if (!*t)
                    break;
                sel_compound *sc = &r.chain[r.n++];
                if (*t != '.' && *t != '*') {
                    sc->tag = t;
                    while (*t && *t != '.' && !isspace((unsigned char)*t))
                        t++;
                    r.spec += 1;
                } else if (*t == '*')
                    t++;
                while (*t && !isspace((unsigned char)*t)) {
                    if (*t == '.') {
                        *t++ = 0;
                        if (sc->ncls < 4)
                            sc->cls[sc->ncls++] = t;
                        r.spec += 10;
                        continue;
                    }
                    t++;
                }
                if (*t) {
                    *t++ = 0;
                }
            }
            if (r.n)
                vec_push(&c->rules, &r);
            sel = comma ? comma + 1 : NULL;
        }
        s = close + 1;
    }
}

static bool has_class(ctx *c, int n, const char *cls)
{
    const char *list = get(c, n, "class");
    size_t l = strlen(cls);
    while (list && *list) {
        while (*list == ' ')
            list++;
        const char *e = list;
        while (*e && *e != ' ')
            e++;
        if ((size_t)(e - list) == l && !strncmp(list, cls, l))
            return true;
        list = e;
    }
    return false;
}

static bool compound_matches(ctx *c, int n, const sel_compound *sc)
{
    if (sc->tag && tag_of(sc->tag) != N(c, n)->tag)
        return false;
    for (int i = 0; i < sc->ncls; i++)
        if (!has_class(c, n, sc->cls[i]))
            return false;
    return true;
}

static bool rule_matches(ctx *c, int n, const rule *r)
{
    if (!compound_matches(c, n, &r->chain[r->n - 1]))
        return false;
    int at = N(c, n)->parent;
    for (int i = r->n - 2; i >= 0; i--) {
        while (at >= 0 && !compound_matches(c, at, &r->chain[i]))
            at = N(c, at)->parent;
        if (at < 0)
            return false;
        at = N(c, at)->parent;
    }
    return true;
}

static int find_id(ctx *c, const char *id);

static void set_prop(ctx *c, style *st, const char *name, const char *val)
{
    while (isspace((unsigned char)*val))
        val++;
    if (!strcmp(name, "fill") || !strcmp(name, "stroke")) {
        paint p;
        const char *u = NULL;
        if (parse_paint(val, &p, &u)) {
            if (u) {
                char id[96];
                size_t i = 0;
                while (u[i] && u[i] != ')' && u[i] != '\'' && u[i] != '"' && i + 1 < sizeof id) {
                    id[i] = u[i];
                    i++;
                }
                id[i] = 0;
                p.grad = find_id(c, id);
                if (p.grad < 0)
                    p.kind = 0;
            }
            if (!strcmp(name, "fill"))
                st->fill = p;
            else
                st->stroke = p;
        }
    } else if (!strcmp(name, "stroke-width"))
        st->sw = fnum(val, st->sw);
    else if (!strcmp(name, "opacity"))
        st->opacity = fnum(val, 1);
    else if (!strcmp(name, "fill-opacity"))
        st->fopacity = fnum(val, 1);
    else if (!strcmp(name, "stroke-opacity"))
        st->sopacity = fnum(val, 1);
    else if (!strcmp(name, "fill-rule"))
        st->evenodd = starts(val, "evenodd");
    else if (!strcmp(name, "clip-rule"))
        st->clip_evenodd = starts(val, "evenodd");
    else if (!strcmp(name, "stroke-linecap"))
        st->cap = starts(val, "round") ? 1 : starts(val, "square") ? 2 : 0;
    else if (!strcmp(name, "stroke-linejoin"))
        st->join = starts(val, "round") ? 1 : starts(val, "bevel") ? 2 : 0;
    else if (!strcmp(name, "font-size"))
        st->font_size = fnum(val, st->font_size);
    else if (!strcmp(name, "font-weight"))
        st->bold = starts(val, "bold") || fnum(val, 400) >= 600;
    else if (!strcmp(name, "text-anchor"))
        st->anchor = starts(val, "middle") ? RL_SVGR_TEXT_MIDDLE : starts(val, "end") ? RL_SVGR_TEXT_END : RL_SVGR_TEXT_START;
}

static void apply_decls(ctx *c, style *st, const char *decl, bool color_only)
{
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", decl);
    char *s = tmp;
    while (*s) {
        char *semi = s;
        int depth = 0;
        while (*semi && (*semi != ';' || depth)) {
            depth += *semi == '(' ? 1 : *semi == ')' ? -1 : 0;
            semi++;
        }
        char *colon = memchr(s, ':', (size_t)(semi - s));
        if (colon) {
            char nm[40];
            const char *ns = s;
            while (isspace((unsigned char)*ns))
                ns++;
            size_t nl = (size_t)(colon - ns);
            while (nl && isspace((unsigned char)ns[nl - 1]))
                nl--;
            if (nl < sizeof nm) {
                memcpy(nm, ns, nl);
                nm[nl] = 0;
                char saved = *semi;
                *semi = 0;
                if (!strcmp(nm, "color")) {
                    if (color_only) {
                        paint p;
                        const char *u = NULL;
                        if (parse_paint(colon + 1, &p, &u) && p.kind == 1)
                            st->color = p.rgb;
                    }
                } else if (!color_only)
                    set_prop(c, st, nm, colon + 1);
                *semi = saved;
            }
        }
        s = *semi ? semi + 1 : semi;
    }
}

static int cmp_rule(const void *a, const void *b)
{
    const rule *x = *(const rule *const *)a, *y = *(const rule *const *)b;
    return x->spec != y->spec ? x->spec - y->spec : x->order - y->order;
}

/** @brief The computed style of node n from its parent's: attributes, then the sheet by specificity, then `style`. */
static void compute_style(ctx *c, int n, const style *parent, style *st)
{
    *st = *parent;
    st->opacity = 1;
    const rule *hit[64];
    int nh = 0;
    rule *rules = c->rules.p;
    for (size_t i = 0; i < c->rules.n && nh < 64; i++)
        if (rule_matches(c, n, &rules[i]))
            hit[nh++] = &rules[i];
    qsort(hit, (size_t)nh, sizeof hit[0], cmp_rule);
    const char *inline_style = get(c, n, "style");
    for (int pass = 0; pass < 2; pass++) {
        node *nd = N(c, n);
        for (int i = 0; i < nd->nattr; i++) {
            const attr *a = A(c, nd->attr0 + i);
            if (pass == 0) {
                if (!strcmp(a->name, "color")) {
                    paint p;
                    const char *u = NULL;
                    if (parse_paint(a->val, &p, &u) && p.kind == 1)
                        st->color = p.rgb;
                }
            } else if (strcmp(a->name, "style") && strcmp(a->name, "class"))
                set_prop(c, st, a->name, a->val);
        }
        for (int i = 0; i < nh; i++)
            apply_decls(c, st, hit[i]->decl, pass == 0);
        if (inline_style)
            apply_decls(c, st, inline_style, pass == 0);
    }
}

typedef struct pt {
    float x, y;
} pt;

typedef struct subpath {
    size_t start, n;
    bool closed;
} subpath;

typedef struct geom {
    vec pts, subs;
} geom;

static void g_free(geom *g)
{
    free(g->pts.p);
    free(g->subs.p);
}

static void g_init(geom *g)
{
    g->pts = (vec){ NULL, 0, 0, sizeof(pt) };
    g->subs = (vec){ NULL, 0, 0, sizeof(subpath) };
}

static void g_move(geom *g)
{
    subpath s = { g->pts.n, 0, false };
    vec_push(&g->subs, &s);
}

static void g_line(geom *g, float x, float y)
{
    if (!g->subs.n)
        g_move(g);
    pt p = { x, y };
    vec_push(&g->pts, &p);
    ((subpath *)g->subs.p)[g->subs.n - 1].n++;
}

static void g_close(geom *g)
{
    if (g->subs.n)
        ((subpath *)g->subs.p)[g->subs.n - 1].closed = true;
}

static void g_cubic(geom *g, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, float tol)
{
    float dd = fmaxf(hypotf(x0 - 2 * x1 + x2, y0 - 2 * y1 + y2), hypotf(x1 - 2 * x2 + x3, y1 - 2 * y2 + y3));
    int n = (int)ceilf(sqrtf(0.75f * dd / tol));
    n = n < 1 ? 1 : n > 160 ? 160 : n;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        float a = u * u * u, b = 3 * u * u * t, cc = 3 * u * t * t, d = t * t * t;
        g_line(g, a * x0 + b * x1 + cc * x2 + d * x3, a * y0 + b * y1 + cc * y2 + d * y3);
    }
}

static void g_quad(geom *g, float x0, float y0, float x1, float y1, float x2, float y2, float tol)
{
    float dd = hypotf(x0 - 2 * x1 + x2, y0 - 2 * y1 + y2);
    int n = (int)ceilf(sqrtf(dd / (4 * tol)));
    n = n < 1 ? 1 : n > 160 ? 160 : n;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        g_line(g, u * u * x0 + 2 * u * t * x1 + t * t * x2, u * u * y0 + 2 * u * t * y1 + t * t * y2);
    }
}

static void g_arc(geom *g, float x0, float y0, float rx, float ry, float rot, bool large, bool sweep, float x1, float y1,
                  float tol)
{
    if (x0 == x1 && y0 == y1)
        return;
    rx = fabsf(rx);
    ry = fabsf(ry);
    if (rx < 1e-6f || ry < 1e-6f) {
        g_line(g, x1, y1);
        return;
    }
    float ph = rot * 3.14159265f / 180.0f, cp = cosf(ph), sp = sinf(ph);
    float dx = (x0 - x1) / 2, dy = (y0 - y1) / 2;
    float xp = cp * dx + sp * dy, yp = -sp * dx + cp * dy;
    float lam = xp * xp / (rx * rx) + yp * yp / (ry * ry);
    if (lam > 1) {
        rx *= sqrtf(lam);
        ry *= sqrtf(lam);
    }
    float num_ = rx * rx * ry * ry - rx * rx * yp * yp - ry * ry * xp * xp;
    float den = rx * rx * yp * yp + ry * ry * xp * xp;
    float co = den > 0 ? sqrtf(fmaxf(0, num_ / den)) : 0;
    if (large == sweep)
        co = -co;
    float cxp = co * rx * yp / ry, cyp = -co * ry * xp / rx;
    float cx = cp * cxp - sp * cyp + (x0 + x1) / 2, cy = sp * cxp + cp * cyp + (y0 + y1) / 2;
    float th1 = atan2f((yp - cyp) / ry, (xp - cxp) / rx);
    float th2 = atan2f((-yp - cyp) / ry, (-xp - cxp) / rx);
    float dth = th2 - th1;
    if (sweep && dth < 0)
        dth += 6.2831853f;
    else if (!sweep && dth > 0)
        dth -= 6.2831853f;
    float r = fmaxf(rx, ry);
    float step = r > tol ? 2 * acosf(fmaxf(0, 1 - tol / r)) : 1.0f;
    int n = (int)ceilf(fabsf(dth) / fmaxf(step, 0.02f));
    n = n < 2 ? 2 : n > 400 ? 400 : n;
    for (int i = 1; i < n; i++) {
        float t = th1 + dth * (float)i / (float)n;
        float ex = rx * cosf(t), ey = ry * sinf(t);
        g_line(g, cp * ex - sp * ey + cx, sp * ex + cp * ey + cy);
    }
    g_line(g, x1, y1);
}

static void flat_path(geom *g, const char *d, float tol)
{
    float cx = 0, cy = 0, sx = 0, sy = 0, lx = 0, ly = 0;
    char cmd = 0, prev = 0;
    const char *s = d;
    while (*(s = skip_ws(s))) {
        if (isalpha((unsigned char)*s)) {
            cmd = *s++;
            if (cmd == 'Z' || cmd == 'z') {
                g_close(g);
                cx = sx;
                cy = sy;
                prev = cmd;
                continue;
            }
        } else if (!cmd)
            break;
        bool rel = islower((unsigned char)cmd);
        char up = (char)toupper((unsigned char)cmd);
        float v[7];
        int need = up == 'M' || up == 'L' || up == 'T' ? 2 : up == 'H' || up == 'V' ? 1 : up == 'C' ? 6 : up == 'S' || up == 'Q' ? 4 : up == 'A' ? 7 : 0;
        if (!need)
            break;
        for (int i = 0; i < need; i++) {
            if (up == 'A' && (i == 3 || i == 4)) {
                s = skip_ws(s);
                if (*s != '0' && *s != '1')
                    return;
                v[i] = (float)(*s++ - '0');
            } else if (!num(&s, &v[i]))
                return;
        }
        float ox = rel ? cx : 0, oy = rel ? cy : 0;
        if (up != 'M' && g->subs.n && ((subpath *)g->subs.p)[g->subs.n - 1].closed) {
            g_move(g);
            g_line(g, cx, cy);
        }
        switch (up) {
        case 'M':
            cx = v[0] + ox;
            cy = v[1] + oy;
            sx = cx;
            sy = cy;
            g_move(g);
            g_line(g, cx, cy);
            cmd = rel ? 'l' : 'L';
            break;
        case 'L':
            cx = v[0] + ox;
            cy = v[1] + oy;
            g_line(g, cx, cy);
            break;
        case 'H':
            cx = v[0] + ox;
            g_line(g, cx, cy);
            break;
        case 'V':
            cy = v[0] + oy;
            g_line(g, cx, cy);
            break;
        case 'C':
            g_cubic(g, cx, cy, v[0] + ox, v[1] + oy, v[2] + ox, v[3] + oy, v[4] + ox, v[5] + oy, tol);
            lx = v[2] + ox;
            ly = v[3] + oy;
            cx = v[4] + ox;
            cy = v[5] + oy;
            break;
        case 'S': {
            float x1 = prev == 'C' || prev == 'S' ? 2 * cx - lx : cx, y1 = prev == 'C' || prev == 'S' ? 2 * cy - ly : cy;
            g_cubic(g, cx, cy, x1, y1, v[0] + ox, v[1] + oy, v[2] + ox, v[3] + oy, tol);
            lx = v[0] + ox;
            ly = v[1] + oy;
            cx = v[2] + ox;
            cy = v[3] + oy;
            break;
        }
        case 'Q':
            g_quad(g, cx, cy, v[0] + ox, v[1] + oy, v[2] + ox, v[3] + oy, tol);
            lx = v[0] + ox;
            ly = v[1] + oy;
            cx = v[2] + ox;
            cy = v[3] + oy;
            break;
        case 'T': {
            float x1 = prev == 'Q' || prev == 'T' ? 2 * cx - lx : cx, y1 = prev == 'Q' || prev == 'T' ? 2 * cy - ly : cy;
            g_quad(g, cx, cy, x1, y1, v[0] + ox, v[1] + oy, tol);
            lx = x1;
            ly = y1;
            cx = v[0] + ox;
            cy = v[1] + oy;
            break;
        }
        case 'A':
            g_arc(g, cx, cy, v[0], v[1], v[2], v[3] != 0, v[4] != 0, v[5] + ox, v[6] + oy, tol);
            cx = v[5] + ox;
            cy = v[6] + oy;
            break;
        default:
            break;
        }
        prev = up;
    }
}

static void shape_circle(geom *g, float cx, float cy, float r, float tol)
{
    g_move(g);
    g_line(g, cx + r, cy);
    g_arc(g, cx + r, cy, r, r, 0, false, true, cx - r, cy, tol);
    g_arc(g, cx - r, cy, r, r, 0, false, true, cx + r, cy, tol);
    g_close(g);
}

static void shape_rect(geom *g, float x, float y, float w, float h, float rx, float ry, float tol)
{
    rx = fminf(rx, w / 2);
    ry = fminf(ry, h / 2);
    g_move(g);
    if (rx <= 0 || ry <= 0) {
        g_line(g, x, y);
        g_line(g, x + w, y);
        g_line(g, x + w, y + h);
        g_line(g, x, y + h);
    } else {
        g_line(g, x + rx, y);
        g_line(g, x + w - rx, y);
        g_arc(g, x + w - rx, y, rx, ry, 0, false, true, x + w, y + ry, tol);
        g_line(g, x + w, y + h - ry);
        g_arc(g, x + w, y + h - ry, rx, ry, 0, false, true, x + w - rx, y + h, tol);
        g_line(g, x + rx, y + h);
        g_arc(g, x + rx, y + h, rx, ry, 0, false, true, x, y + h - ry, tol);
        g_line(g, x, y + ry);
        g_arc(g, x, y + ry, rx, ry, 0, false, true, x + rx, y, tol);
    }
    g_close(g);
}

typedef struct crossing {
    int line;
    float x;
    int dir;
} crossing;

static int cmp_cross(const void *a, const void *b)
{
    const crossing *x = a, *y = b;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    return x->x < y->x ? -1 : x->x > y->x ? 1 : 0;
}

typedef void (*row_fn)(void *user, int y, int x0, int x1, const float *cov);

static void flush_row(ctx *c, row_fn row, void *user, int y, int x0, int x1)
{
    float s = 0;
    for (int x = x0; x < x1; x++) {
        s += c->run[x];
        float v = c->acc[x] + s;
        c->acc[x] = v > 1 ? 1 : v;
    }
    row(user, y, x0, x1, c->acc);
}

/**
 * @brief Fills the subpaths of g (device pixels), each closed, with the rule; calls row for every pixel row it
 * touches with its coverage 0..1 over [x0, x1).
 */
static void fill_geom(ctx *c, const geom *g, bool evenodd, row_fn row, void *user)
{
    uint32_t W = c->o->w, H = c->o->h;
    c->cross.n = 0;
    const pt *p = g->pts.p;
    const subpath *sp = g->subs.p;
    for (size_t si = 0; si < g->subs.n; si++) {
        size_t n = sp[si].n;
        if (n < 2)
            continue;
        for (size_t i = 0; i < n; i++) {
            pt a = p[sp[si].start + i], b = p[sp[si].start + (i + 1) % n];
            if (a.y == b.y)
                continue;
            int dir = 1;
            if (a.y > b.y) {
                pt t = a;
                a = b;
                b = t;
                dir = -1;
            }
            if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(b.x) || !isfinite(b.y))
                continue;
            float top = fmaxf(a.y * SUB - 0.5f, 0), bottom = fminf(b.y * SUB - 0.5f, (float)(H * SUB));
            long l0 = (long)ceilf(top), l1 = (long)ceilf(bottom) - 1;
            float slope = (b.x - a.x) / (b.y - a.y);
            for (long l = l0; l <= l1; l++) {
                float sy = ((float)l + 0.5f) / SUB;
                crossing cr = { (int)l, a.x + (sy - a.y) * slope, dir };
                if (!vec_push(&c->cross, &cr))
                    return;
            }
        }
    }
    if (!c->cross.n)
        return;
    if (c->accw < W + 2) {
        free(c->acc);
        free(c->run);
        c->acc = malloc(sizeof(float) * (W + 2));
        c->run = malloc(sizeof(float) * (W + 2));
        c->accw = W + 2;
        if (!c->acc || !c->run) {
            c->accw = 0;
            return;
        }
    }
    crossing *cr = c->cross.p;
    qsort(cr, c->cross.n, sizeof *cr, cmp_cross);
    float *acc = c->acc, *run = c->run;
    size_t i = 0, total = c->cross.n;
    int cur_row = -1, rx0 = 0, rx1 = 0;
    const float inv = 1.0f / SUB;
    while (i < total) {
        int row_y = cr[i].line / SUB;
        if (row_y != cur_row) {
            if (cur_row >= 0)
                flush_row(c, row, user, cur_row, rx0, rx1);
            cur_row = row_y;
            rx0 = (int)W;
            rx1 = 0;
            memset(acc, 0, sizeof(float) * (W + 2));
            memset(run, 0, sizeof(float) * (W + 2));
        }
        int line = cr[i].line, wind = 0;
        bool in = false;
        float xa = 0;
        size_t k = i;
        for (; k < total && cr[k].line == line; k++) {
            wind += cr[k].dir;
            bool now = evenodd ? (wind & 1) != 0 : wind != 0;
            if (!in && now) {
                in = true;
                xa = cr[k].x;
            } else if (in && !now) {
                in = false;
                float fa = fmaxf(xa, 0), fb = fminf(cr[k].x, (float)W);
                if (fb <= fa)
                    continue;
                int ia = (int)floorf(fa), ib = (int)floorf(fb);
                if (ia < rx0)
                    rx0 = ia;
                if (ib + 1 > rx1)
                    rx1 = ib + 1 > (int)W ? (int)W : ib + 1;
                if (ia == ib)
                    acc[ia] += (fb - fa) * inv;
                else {
                    acc[ia] += ((float)(ia + 1) - fa) * inv;
                    run[ia + 1] += inv;
                    run[ib] -= inv;
                    acc[ib] += (fb - (float)ib) * inv;
                }
            }
        }
        i = k;
    }
    if (cur_row >= 0)
        flush_row(c, row, user, cur_row, rx0, rx1);
}

static void add_poly(geom *out, const pt *q, int n)
{
    float area = 0;
    for (int i = 0; i < n; i++)
        area += q[i].x * q[(i + 1) % n].y - q[(i + 1) % n].x * q[i].y;
    g_move(out);
    if (area >= 0)
        for (int i = 0; i < n; i++)
            g_line(out, q[i].x, q[i].y);
    else
        for (int i = n - 1; i >= 0; i--)
            g_line(out, q[i].x, q[i].y);
    g_close(out);
}

static void add_disc(geom *out, pt c, float r)
{
    int n = (int)fminf(48, fmaxf(8, ceilf(3.14159f / acosf(fmaxf(0, 1 - 0.06f / fmaxf(r, 0.06f))))));
    pt q[48];
    for (int i = 0; i < n; i++) {
        float a = 6.2831853f * (float)i / (float)n;
        q[i] = (pt){ c.x + r * cosf(a), c.y + r * sinf(a) };
    }
    add_poly(out, q, n);
}

static void stroke_geom(const geom *g, float width, int cap, int join, float miter, geom *out)
{
    float hw = width / 2;
    const pt *p = g->pts.p;
    const subpath *sp = g->subs.p;
    for (size_t si = 0; si < g->subs.n; si++) {
        pt v[2048];
        size_t n = 0;
        for (size_t i = 0; i < sp[si].n && n < 2048; i++) {
            pt a = p[sp[si].start + i];
            if (n && hypotf(a.x - v[n - 1].x, a.y - v[n - 1].y) < 1e-4f)
                continue;
            v[n++] = a;
        }
        bool closed = sp[si].closed;
        if (closed && n > 1 && hypotf(v[0].x - v[n - 1].x, v[0].y - v[n - 1].y) < 1e-4f)
            n--;
        if (n == 1) {
            if (cap == 1)
                add_disc(out, v[0], hw);
            else if (cap == 2 || closed) {
                pt q[4] = { { v[0].x - hw, v[0].y - hw }, { v[0].x + hw, v[0].y - hw }, { v[0].x + hw, v[0].y + hw }, { v[0].x - hw, v[0].y + hw } };
                add_poly(out, q, 4);
            }
            continue;
        }
        if (n < 2)
            continue;
        size_t segs = closed ? n : n - 1;
        for (size_t i = 0; i < segs; i++) {
            pt a = v[i], b = v[(i + 1) % n];
            float dx = b.x - a.x, dy = b.y - a.y, l = hypotf(dx, dy);
            float ux = dx / l, uy = dy / l, nx = -uy * hw, ny = ux * hw;
            pt ea = a, eb = b;
            if (!closed && cap == 2) {
                if (i == 0)
                    ea = (pt){ a.x - ux * hw, a.y - uy * hw };
                if (i == segs - 1)
                    eb = (pt){ b.x + ux * hw, b.y + uy * hw };
            }
            pt q[4] = { { ea.x + nx, ea.y + ny }, { eb.x + nx, eb.y + ny }, { eb.x - nx, eb.y - ny }, { ea.x - nx, ea.y - ny } };
            add_poly(out, q, 4);
        }
        if (!closed && cap == 1) {
            add_disc(out, v[0], hw);
            add_disc(out, v[n - 1], hw);
        }
        size_t j0 = closed ? 0 : 1, j1 = closed ? n : n - 1;
        for (size_t j = j0; j < j1; j++) {
            pt a = v[(j + n - 1) % n], b = v[j], d = v[(j + 1) % n];
            if (join == 1) {
                add_disc(out, b, hw);
                continue;
            }
            float ax = b.x - a.x, ay = b.y - a.y, bx = d.x - b.x, by = d.y - b.y;
            float la = hypotf(ax, ay), lb = hypotf(bx, by);
            ax /= la;
            ay /= la;
            bx /= lb;
            by /= lb;
            float cross = ax * by - ay * bx;
            if (fabsf(cross) < 1e-5f)
                continue;
            float sgn = cross > 0 ? -1.0f : 1.0f;
            pt p1 = { b.x + sgn * -ay * hw, b.y + sgn * ax * hw }, p2 = { b.x + sgn * -by * hw, b.y + sgn * bx * hw };
            float dot = ax * bx + ay * by;
            float cosh_ = sqrtf(fmaxf(0, (1 + dot) / 2));
            if (join == 0 && cosh_ > 1e-4f && 1 / cosh_ <= miter) {
                float mx = (p1.x + p2.x) / 2 - b.x, my = (p1.y + p2.y) / 2 - b.y;
                float ml = hypotf(mx, my);
                pt tip = { b.x + mx / ml * hw / cosh_, b.y + my / ml * hw / cosh_ };
                pt q[4] = { b, p1, tip, p2 };
                add_poly(out, q, 4);
            } else {
                pt q[3] = { b, p1, p2 };
                add_poly(out, q, 3);
            }
        }
    }
}

typedef struct stop {
    float off;
    uint32_t rgb;
    float a;
} stop;

typedef struct lgrad {
    stop stops[16];
    int nstops;
    bool user_space;
    float x1, y1, x2, y2;
} lgrad;

static int find_id(ctx *c, const char *id)
{
    for (size_t i = 0; id && i < c->nodes.n; i++) {
        const char *v = get(c, (int)i, "id");
        if (v && !strcmp(v, id))
            return (int)i;
    }
    return -1;
}

static bool load_grad(ctx *c, int node, lgrad *g)
{
    if (N(c, node)->tag != T_LGRAD)
        return false;
    memset(g, 0, sizeof *g);
    const char *un = get(c, node, "gradientUnits");
    g->user_space = un && starts(un, "userSpaceOnUse");
    g->x1 = fnum(get(c, node, "x1"), 0);
    g->y1 = fnum(get(c, node, "y1"), 0);
    g->x2 = fnum(get(c, node, "x2"), g->user_space ? 0 : 1);
    g->y2 = fnum(get(c, node, "y2"), 0);
    for (int ch = N(c, node)->first; ch >= 0 && g->nstops < 16; ch = N(c, ch)->next) {
        if (N(c, ch)->tag != T_STOP)
            continue;
        stop *s = &g->stops[g->nstops++];
        s->off = fnum(get(c, ch, "offset"), 0);
        paint p = { 1, 0, 1, -1 };
        const char *u = NULL;
        const char *sc = get(c, ch, "stop-color");
        if (sc)
            parse_paint(sc, &p, &u);
        s->rgb = p.rgb;
        s->a = fnum(get(c, ch, "stop-opacity"), 1) * p.a;
    }
    return g->nstops > 0;
}

static void grad_at(const lgrad *g, float t, float *r, float *gg, float *b, float *a)
{
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    const stop *s = g->stops;
    int n = g->nstops;
    int i = 0;
    while (i + 1 < n && t > s[i + 1].off)
        i++;
    const stop *lo = &s[i], *hi = &s[i + 1 < n ? i + 1 : i];
    float f = hi->off > lo->off ? (t - lo->off) / (hi->off - lo->off) : 0;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    if (t <= s[0].off)
        f = 0, hi = lo;
    float c0[3] = { (float)((lo->rgb >> 16) & 255), (float)((lo->rgb >> 8) & 255), (float)(lo->rgb & 255) };
    float c1[3] = { (float)((hi->rgb >> 16) & 255), (float)((hi->rgb >> 8) & 255), (float)(hi->rgb & 255) };
    *r = c0[0] + (c1[0] - c0[0]) * f;
    *gg = c0[1] + (c1[1] - c0[1]) * f;
    *b = c0[2] + (c1[2] - c0[2]) * f;
    *a = lo->a + (hi->a - lo->a) * f;
}

typedef struct fill_job {
    ctx *c;
    paint p;
    float alpha;
    uint32_t rgb;
    const uint8_t *mask;
    bool grad;
    lgrad lg;
    mat inv;
    float bx, by, bw, bh;
} fill_job;

static void fill_row(void *user, int y, int x0, int x1, const float *cov)
{
    fill_job *j = user;
    const rl_svgr_opts *o = j->c->o;
    size_t stride = o->stride ? o->stride : (size_t)o->w * 4;
    uint8_t *d = o->px + (size_t)y * stride;
    for (int x = x0; x < x1; x++) {
        float a = cov[x];
        if (a <= 0)
            continue;
        if (j->mask)
            a *= (float)j->mask[(size_t)y * o->w + (size_t)x] * (1.0f / 255.0f);
        float r = (float)((j->rgb >> 16) & 255), g = (float)((j->rgb >> 8) & 255), b = (float)(j->rgb & 255), pa = j->alpha;
        if (j->grad) {
            float ux, uy;
            apply(&j->inv, (float)x + 0.5f, (float)y + 0.5f, &ux, &uy);
            float t;
            if (j->lg.user_space) {
                float dx = j->lg.x2 - j->lg.x1, dy = j->lg.y2 - j->lg.y1, l2 = dx * dx + dy * dy;
                t = l2 > 0 ? ((ux - j->lg.x1) * dx + (uy - j->lg.y1) * dy) / l2 : 0;
            } else {
                float nx = j->bw > 0 ? (ux - j->bx) / j->bw : 0, ny = j->bh > 0 ? (uy - j->by) / j->bh : 0;
                float dx = j->lg.x2 - j->lg.x1, dy = j->lg.y2 - j->lg.y1, l2 = dx * dx + dy * dy;
                t = l2 > 0 ? ((nx - j->lg.x1) * dx + (ny - j->lg.y1) * dy) / l2 : 0;
            }
            float ga;
            grad_at(&j->lg, t, &r, &g, &b, &ga);
            pa *= ga;
        }
        a *= pa;
        if (a <= 0)
            continue;
        uint8_t *p = d + (size_t)x * 4;
        float q = 1 - a;
        p[0] = (uint8_t)fminf(255.0f, r * a + (float)p[0] * q + 0.5f);
        p[1] = (uint8_t)fminf(255.0f, g * a + (float)p[1] * q + 0.5f);
        p[2] = (uint8_t)fminf(255.0f, b * a + (float)p[2] * q + 0.5f);
        p[3] = (uint8_t)fminf(255.0f, 255.0f * a + (float)p[3] * q + 0.5f);
    }
}

typedef struct mask_job {
    uint8_t *m;
    uint32_t w;
} mask_job;

static void mask_row(void *user, int y, int x0, int x1, const float *cov)
{
    mask_job *j = user;
    uint8_t *d = j->m + (size_t)y * j->w;
    for (int x = x0; x < x1; x++) {
        float a = cov[x], m = (float)d[x] * (1.0f / 255.0f);
        d[x] = (uint8_t)((m + a - m * a) * 255.0f + 0.5f);
    }
}

static void xform_geom(geom *g, const mat *m)
{
    pt *p = g->pts.p;
    for (size_t i = 0; i < g->pts.n; i++)
        apply(m, p[i].x, p[i].y, &p[i].x, &p[i].y);
}

static float mat_scale(const mat *m) { return sqrtf(fabsf(m->a * m->d - m->b * m->c)); }

/** @brief The geometry of a shape node in its own user space. */
static bool shape_geom(ctx *c, int n, geom *g, float tol)
{
    node *nd = N(c, n);
    g_init(g);
    if (nd->tag == T_PATH) {
        const char *d = get(c, n, "d");
        if (!d)
            return false;
        flat_path(g, d, tol);
    } else if (nd->tag == T_CIRCLE) {
        shape_circle(g, fnum(get(c, n, "cx"), 0), fnum(get(c, n, "cy"), 0), fnum(get(c, n, "r"), 0), tol);
    } else if (nd->tag == T_RECT) {
        float rx = fnum(get(c, n, "rx"), -1), ry = fnum(get(c, n, "ry"), -1);
        if (rx < 0)
            rx = ry < 0 ? 0 : ry;
        if (ry < 0)
            ry = rx;
        shape_rect(g, fnum(get(c, n, "x"), 0), fnum(get(c, n, "y"), 0), fnum(get(c, n, "width"), 0),
                   fnum(get(c, n, "height"), 0), rx, ry, tol);
    } else
        return false;
    return g->pts.n > 1;
}

static const uint8_t *clip_mask(ctx *c, int cn, const mat *m)
{
    for (int i = 0; i < MASK_CACHE; i++)
        if (c->cache[i].px && c->cache[i].node == cn && !memcmp(&c->cache[i].m, m, sizeof *m))
            return c->cache[i].px;
    size_t sz = (size_t)c->o->w * c->o->h;
    uint8_t *px = calloc(1, sz);
    if (!px)
        return NULL;
    mask_job mj = { px, c->o->w };
    style root = { { 1, 0, 1, -1 }, { 0, 0, 0, -1 }, 1, 1, 1, 1, 0, false, false, 0, 0, 4, 16, 0, false };
    for (int ch = N(c, cn)->first; ch >= 0; ch = N(c, ch)->next) {
        node *nd = N(c, ch);
        if (nd->tag != T_PATH && nd->tag != T_CIRCLE && nd->tag != T_RECT)
            continue;
        style st;
        compute_style(c, ch, &root, &st);
        mat cm = *m;
        const char *tr = get(c, ch, "transform");
        if (tr)
            cm = mul(cm, parse_transform(tr));
        geom g;
        if (shape_geom(c, ch, &g, FLAT_TOL / fmaxf(mat_scale(&cm), 1e-6f))) {
            xform_geom(&g, &cm);
            fill_geom(c, &g, st.clip_evenodd, mask_row, &mj);
        }
        g_free(&g);
    }
    mask *slot = &c->cache[c->cache_next];
    c->cache_next = (c->cache_next + 1) % MASK_CACHE;
    free(slot->px);
    slot->px = px;
    slot->node = cn;
    slot->m = *m;
    return px;
}

static bool prep_job(ctx *c, const paint *p, const mat *m, const geom *ug, float alpha, const uint8_t *mask, fill_job *j)
{
    memset(j, 0, sizeof *j);
    j->c = c;
    j->mask = mask;
    j->alpha = alpha;
    if (p->kind == 2) {
        if (p->grad < 0 || !load_grad(c, p->grad, &j->lg))
            return false;
        j->grad = true;
        if (!invert(m, &j->inv))
            return false;
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        const pt *pp = ug->pts.p;
        for (size_t i = 0; i < ug->pts.n; i++) {
            x0 = fminf(x0, pp[i].x);
            y0 = fminf(y0, pp[i].y);
            x1 = fmaxf(x1, pp[i].x);
            y1 = fmaxf(y1, pp[i].y);
        }
        j->bx = x0;
        j->by = y0;
        j->bw = x1 - x0;
        j->bh = y1 - y0;
    }
    return true;
}

static void draw_shape(ctx *c, int n, const style *st, const mat *m, const uint8_t *mask)
{
    geom ug;
    float sc = mat_scale(m);
    if (sc < 1e-6f || !shape_geom(c, n, &ug, FLAT_TOL / sc)) {
        g_free(&ug);
        return;
    }
    const char *id = get(c, n, "id");
    bool tint = c->o->tint_stroke > 0 && c->o->only;
    if (c->measure) {
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        const pt *pp = ug.pts.p;
        for (size_t i = 0; i < ug.pts.n; i++) {
            x0 = fminf(x0, pp[i].x);
            y0 = fminf(y0, pp[i].y);
            x1 = fmaxf(x1, pp[i].x);
            y1 = fmaxf(y1, pp[i].y);
        }
        if (st->fill.kind != 0 && st->fill.kind != 2 && st->opacity >= 0.5f)
            c->maxext = fmaxf(c->maxext, (x1 - x0) + (y1 - y0));
        g_free(&ug);
        return;
    }
    float opacity = st->opacity;
    geom dg;
    g_init(&dg);
    dg.pts.p = malloc(ug.pts.n * sizeof(pt));
    dg.subs.p = malloc(ug.subs.n * sizeof(subpath));
    if (!dg.pts.p || !dg.subs.p) {
        g_free(&dg);
        g_free(&ug);
        return;
    }
    memcpy(dg.pts.p, ug.pts.p, ug.pts.n * sizeof(pt));
    memcpy(dg.subs.p, ug.subs.p, ug.subs.n * sizeof(subpath));
    dg.pts.n = dg.pts.cap = ug.pts.n;
    dg.subs.n = dg.subs.cap = ug.subs.n;
    xform_geom(&dg, m);
    if (tint) {
        float ext;
        {
            float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
            const pt *pp = ug.pts.p;
            for (size_t i = 0; i < ug.pts.n; i++) {
                x0 = fminf(x0, pp[i].x);
                y0 = fminf(y0, pp[i].y);
                x1 = fmaxf(x1, pp[i].x);
                y1 = fmaxf(y1, pp[i].y);
            }
            ext = (x1 - x0) + (y1 - y0);
        }
        bool eligible = st->fill.kind != 0 && st->fill.kind != 2 && opacity >= 0.5f && (!id || strncmp(id, "anchor-", 7)) &&
                        ext >= c->maxext * 0.6f;
        if (eligible) {
            fill_job fj;
            prep_job(c, &(paint){ 1, c->o->tint_rgb, 1, -1 }, m, &ug, c->o->tint_alpha, mask, &fj);
            fj.rgb = c->o->tint_rgb;
            if (c->o->tint_alpha > 0)
                fill_geom(c, &dg, st->evenodd, fill_row, &fj);
            if (ext >= c->maxext * 0.9f) {
                geom sg;
                g_init(&sg);
                stroke_geom(&dg, c->o->tint_stroke * sc, 1, 1, 4, &sg);
                fj.alpha = 1;
                fill_geom(c, &sg, false, fill_row, &fj);
                g_free(&sg);
            }
        }
        g_free(&dg);
        g_free(&ug);
        return;
    }
    if (st->fill.kind != 0 && opacity > 0) {
        paint p = st->fill;
        uint32_t rgb = p.kind == 3 ? st->color : p.rgb;
        float a = (p.kind == 1 ? p.a : 1) * st->fopacity * opacity;
        fill_job fj;
        if (prep_job(c, &p, m, &ug, a, mask, &fj)) {
            fj.rgb = rgb;
            fill_geom(c, &dg, st->evenodd, fill_row, &fj);
        }
    }
    if (st->stroke.kind != 0 && st->sw > 0 && opacity > 0) {
        paint p = st->stroke;
        uint32_t rgb = p.kind == 3 ? st->color : p.rgb;
        float a = (p.kind == 1 ? p.a : 1) * st->sopacity * opacity;
        fill_job fj;
        if (prep_job(c, &p, m, &ug, a, mask, &fj)) {
            fj.rgb = rgb;
            geom sg;
            g_init(&sg);
            stroke_geom(&dg, st->sw * sc, st->cap, st->join, st->miter, &sg);
            fill_geom(c, &sg, false, fill_row, &fj);
            g_free(&sg);
        }
    }
    g_free(&dg);
    g_free(&ug);
}

static void draw_text(ctx *c, int n, const style *st, const mat *m)
{
    if (!c->o->text || c->measure || (c->o->tint_stroke > 0 && c->o->only))
        return;
    const char *s = N(c, n)->text;
    if (!s || st->fill.kind == 0)
        return;
    float x, y;
    apply(m, fnum(get(c, n, "x"), 0), fnum(get(c, n, "y"), 0), &x, &y);
    uint32_t rgb = st->fill.kind == 3 ? st->color : st->fill.rgb;
    float a = (st->fill.kind == 1 ? st->fill.a : 1) * st->fopacity * st->opacity;
    c->o->text(c->o->user, x, y, st->font_size * mat_scale(m), st->anchor, s, rgb, a, st->bold);
}

static void draw_node(ctx *c, int n, const style *parent, const mat *pm, const uint8_t *pmask)
{
    if (c->depth >= MAX_DEPTH)
        return;
    node *nd = N(c, n);
    if (nd->tag == T_DEFS || nd->tag == T_CLIP || nd->tag == T_STYLE || nd->tag == T_LGRAD || nd->tag == T_STOP ||
        nd->tag == T_OTHER)
        return;
    style st;
    compute_style(c, n, parent, &st);
    mat m = *pm;
    const char *tr = get(c, n, "transform");
    if (tr)
        m = mul(m, parse_transform(tr));
    const uint8_t *mask = pmask;
    uint8_t *combined = NULL;
    const char *cp = get(c, n, "clip-path");
    if (cp && starts(cp, "url(")) {
        char id[96];
        const char *h = strchr(cp, '#');
        size_t il = 0;
        for (h = h ? h + 1 : cp + 4; h[il] && h[il] != ')' && il + 1 < sizeof id; il++)
            id[il] = h[il];
        id[il] = 0;
        int cn = find_id(c, id);
        if (cn >= 0 && N(c, cn)->tag == T_CLIP) {
            const uint8_t *cm = clip_mask(c, cn, &m);
            if (cm && pmask) {
                size_t sz = (size_t)c->o->w * c->o->h;
                combined = malloc(sz);
                if (combined) {
                    for (size_t i = 0; i < sz; i++)
                        combined[i] = (uint8_t)((cm[i] * pmask[i] + 127) / 255);
                    mask = combined;
                }
            } else if (cm)
                mask = cm;
        }
    }
    const char *id = get(c, n, "id");
    bool entered = false;
    if (c->only_id && !c->inside && id && !strcmp(id, c->only_id)) {
        c->inside = true;
        entered = true;
    }
    bool show = !c->only_id || c->inside;
    switch (nd->tag) {
    case T_PATH:
    case T_CIRCLE:
    case T_RECT:
        if (show)
            draw_shape(c, n, &st, &m, mask);
        break;
    case T_TEXT:
        if (show)
            draw_text(c, n, &st, &m);
        break;
    default:
        c->depth++;
        for (int ch = nd->first; ch >= 0; ch = N(c, ch)->next)
            draw_node(c, ch, &st, &m, mask);
        c->depth--;
        break;
    }
    if (entered)
        c->inside = false;
    free(combined);
}

static bool load(ctx *c, const char *svg, size_t len)
{
    memset(c, 0, sizeof *c);
    c->nodes = (vec){ NULL, 0, 0, sizeof(node) };
    c->attrs = (vec){ NULL, 0, 0, sizeof(attr) };
    c->rules = (vec){ NULL, 0, 0, sizeof(rule) };
    c->cross = (vec){ NULL, 0, 0, sizeof(crossing) };
    c->strs = (vec){ NULL, 0, 0, sizeof(char *) };
    c->buf = malloc(len + 2);
    if (!c->buf)
        return false;
    memcpy(c->buf, svg, len);
    c->buf[len] = 0;
    if (!parse_xml(c, len))
        return false;
    for (size_t i = 0; i < c->nodes.n; i++)
        if (N(c, (int)i)->tag == T_STYLE && N(c, (int)i)->text)
            parse_css(c, (char *)N(c, (int)i)->text);
    return true;
}

static void unload(ctx *c)
{
    for (int i = 0; i < MASK_CACHE; i++)
        free(c->cache[i].px);
    free(c->acc);
    free(c->run);
    for (size_t i = 0; i < c->strs.n; i++)
        free(((char **)c->strs.p)[i]);
    free(c->strs.p);
    free(c->cross.p);
    free(c->nodes.p);
    free(c->attrs.p);
    free(c->rules.p);
    free(c->buf);
}

static bool root_box(ctx *c, float *x, float *y, float *w, float *h)
{
    if (!c->nodes.n || N(c, 0)->tag != T_SVG)
        return false;
    const char *vb = get(c, 0, "viewBox");
    if (!vb)
        return false;
    float v[4];
    const char *p = vb;
    for (int i = 0; i < 4; i++)
        if (!num(&p, &v[i]))
            return false;
    if (v[2] <= 0 || v[3] <= 0)
        return false;
    *x = v[0];
    *y = v[1];
    *w = v[2];
    *h = v[3];
    return true;
}

bool rl_svgr_view_box(const char *svg, size_t len, float *x, float *y, float *w, float *h)
{
    if (!svg)
        return false;
    ctx c;
    bool ok = load(&c, svg, len) && root_box(&c, x, y, w, h);
    unload(&c);
    return ok;
}

bool rl_svgr_render(const char *svg, size_t len, const rl_svgr_opts *o)
{
    if (!svg || !o || !o->px || !o->w || !o->h)
        return false;
    ctx c;
    bool ok = load(&c, svg, len);
    float vx, vy, vw, vh;
    if (ok && !root_box(&c, &vx, &vy, &vw, &vh))
        ok = false;
    if (ok) {
        c.o = o;
        float s = o->scale, ox = o->ox, oy = o->oy;
        if (s <= 0) {
            s = fminf((float)o->w / vw, (float)o->h / vh);
            ox = ((float)o->w - vw * s) / 2;
            oy = ((float)o->h - vh * s) / 2;
        }
        c.base = (mat){ s, 0, 0, s, ox - vx * s, oy - vy * s };
        style root = { { 1, 0x000000, 1, -1 }, { 0, 0, 0, -1 }, 1, 1, 1, 1, 0, false, false, 0, 0, 4, 16, 0, false };
        root.fill = (paint){ 1, 0, 1, -1 };
        c.only_id = o->only;
        if (o->only && o->tint_stroke > 0) {
            c.measure = true;
            draw_node(&c, 0, &root, &c.base, NULL);
            c.measure = false;
            c.inside = false;
        }
        draw_node(&c, 0, &root, &c.base, NULL);
    }
    unload(&c);
    return ok;
}
