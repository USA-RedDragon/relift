/**
 * @file mig_kext.c
 * @brief kext_request's predicates as OSKext::handleRequest answers an ordinary process (xnu-12377 OSKext.cpp; oracle
 * kext4.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta), over the Mac's kext list in mig_kexts.c: Get
 * Loaded Kext Info (the loaded kexts, or every prelinked one for OSBundleAllPrelinked, by identifier), Get Loaded Kext
 * Info By UUID (the loaded kexts and running driver extensions in load order, keyed by UUID), Get Kexts in Collection
 * (by collection type and loaded state), Get Dexts (with each one's state) and Get All Load Requests, each serialized
 * as OSSerialize writes it: an ID per object in order, a shared object written once and then as a reference, and only
 * the info keys asked for (the identifier and package type always). The predicates that manage kexts need root
 * (kOSKextReturnNotPrivileged), and a kernel address names no kext an ordinary process may look up.
 */
#include "mig_kexts.h"
#include "mig_req.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    KEXT_INTERNAL = (int32_t)0xdc008001,
    KEXT_NOT_PRIVILEGED = (int32_t)0xdc008004,
    KEXT_INVALID_ARGUMENT = (int32_t)0xdc008005,
    XN_MAX = 8192,
    XN_DEPTH = 32,
};

enum { XN_DICT, XN_ARRAY, XN_STRING, XN_OTHER };

/** @brief One parsed request object: its kind, its text (strings, unescaped in place), the key it sits under in a
 * dictionary, its first child and next sibling (-1 for none). */
typedef struct xn {
    uint8_t kind;
    char *s;
    uint32_t n;
    char *key;
    uint32_t keyn;
    int32_t kid, next;
} xn;

typedef struct xp {
    char *p;
    xn *node;
    int32_t count;
} xp;

static void ws(xp *x)
{
    while (*x->p == ' ' || *x->p == '\t' || *x->p == '\n' || *x->p == '\r')
        x->p++;
}

/** @brief Unescapes the text at p up to the next '<' in place: its new length; p moves past it. */
static uint32_t text(xp *x, char **at)
{
    char *s = x->p, *o = x->p;
    *at = o;
    while (*s && *s != '<') {
        if (*s == '&') {
            static const struct {
                const char *e;
                char c;
            } ents[] = { { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' }, { "&apos;", '\'' } };
            bool hit = false;
            for (unsigned i = 0; i < sizeof ents / sizeof *ents && !hit; i++) {
                size_t l = strlen(ents[i].e);
                if (!strncmp(s, ents[i].e, l)) {
                    *o++ = ents[i].c;
                    s += l;
                    hit = true;
                }
            }
            if (hit)
                continue;
        }
        *o++ = *s++;
    }
    x->p = s;
    return (uint32_t)(o - *at);
}

/** @brief Reads a tag at p: its name into name (at most 15 bytes), whether it closes itself; false when malformed. */
static bool tag(xp *x, char name[16], bool *closed, bool *end)
{
    ws(x);
    if (*x->p != '<')
        return false;
    x->p++;
    *end = *x->p == '/';
    if (*end)
        x->p++;
    unsigned n = 0;
    while (*x->p && *x->p != ' ' && *x->p != '/' && *x->p != '>') {
        if (n < 15)
            name[n++] = *x->p;
        x->p++;
    }
    name[n] = 0;
    *closed = false;
    while (*x->p && *x->p != '>') {
        if (*x->p == '/' && x->p[1] == '>')
            *closed = true;
        x->p++;
    }
    if (*x->p != '>')
        return false;
    x->p++;
    return true;
}

static bool close_tag(xp *x, const char *name)
{
    char got[16];
    bool closed, end;
    return tag(x, got, &closed, &end) && end && !strcmp(got, name);
}

static int32_t value(xp *x, int depth);

/** @brief The members of a dictionary or array up to its end tag; false when malformed. */
static bool members(xp *x, xn *parent, const char *name, bool dict, int depth)
{
    int32_t *link = &parent->kid;
    for (;;) {
        ws(x);
        if (x->p[0] == '<' && x->p[1] == '/')
            return close_tag(x, name);
        char *key = NULL;
        uint32_t keyn = 0;
        if (dict) {
            char t[16];
            bool closed, end;
            if (!tag(x, t, &closed, &end) || end || closed || strcmp(t, "key"))
                return false;
            keyn = text(x, &key);
            if (!close_tag(x, "key"))
                return false;
        }
        int32_t v = value(x, depth + 1);
        if (v < 0)
            return false;
        x->node[v].key = key;
        x->node[v].keyn = keyn;
        *link = v;
        link = &x->node[v].next;
    }
}

static int32_t value(xp *x, int depth)
{
    if (depth > XN_DEPTH || x->count >= XN_MAX)
        return -1;
    char name[16];
    bool closed, end;
    if (!tag(x, name, &closed, &end) || end)
        return -1;
    int32_t i = x->count++;
    xn *n = &x->node[i];
    memset(n, 0, sizeof *n);
    n->kid = n->next = -1;
    bool dict = !strcmp(name, "dict");
    bool array = !strcmp(name, "array") || !strcmp(name, "set");
    n->kind = dict ? XN_DICT : array ? XN_ARRAY : !strcmp(name, "string") ? XN_STRING : XN_OTHER;
    if (closed)
        return i;
    if (dict || array)
        return members(x, n, name, dict, depth) ? i : -1;
    char *s;
    uint32_t len = text(x, &s);
    if (n->kind == XN_STRING) {
        n->s = s;
        n->n = len;
    }
    return close_tag(x, name) ? i : -1;
}

static bool is(const xn *n, const char *s) { return n && n->kind == XN_STRING && n->n == strlen(s) && !memcmp(n->s, s, n->n); }

static const xn *get(const xp *x, const xn *d, const char *key)
{
    if (!d || d->kind != XN_DICT)
        return NULL;
    size_t l = strlen(key);
    for (int32_t i = d->kid; i >= 0; i = x->node[i].next)
        if (x->node[i].keyn == l && !memcmp(x->node[i].key, key, l))
            return &x->node[i];
    return NULL;
}

/** @brief Whether the array a holds the string s (_OSArrayContainsCString). */
static bool holds(const xp *x, const xn *a, const char *s, size_t l)
{
    if (!a)
        return false;
    for (int32_t i = a->kid; i >= 0; i = x->node[i].next) {
        const xn *e = &x->node[i];
        if (e->kind == XN_STRING && e->n == l && !memcmp(e->s, s, l))
            return true;
    }
    return false;
}

static const xn *first(const xp *x, const xn *a) { return a && a->kid >= 0 ? &x->node[a->kid] : NULL; }

/** @brief A growing output buffer with OSSerialize's object IDs and the shared objects already written. */
typedef struct ser {
    char *b;
    size_t n, cap;
    bool oom;
    uint32_t next;
    int32_t seen[MAC_KEXT_OBJS];
} ser;

static void put(ser *z, const char *s, size_t l)
{
    if (z->oom)
        return;
    if (z->n + l + 1 > z->cap) {
        size_t cap = z->cap ? z->cap : 65536;
        while (cap < z->n + l + 1)
            cap *= 2;
        char *nb = realloc(z->b, cap);
        if (!nb) {
            z->oom = true;
            return;
        }
        z->b = nb;
        z->cap = cap;
    }
    memcpy(z->b + z->n, s, l);
    z->n += l;
}

static void puts_(ser *z, const char *s) { put(z, s, strlen(s)); }

static void putf(ser *z, const char *fmt, unsigned v)
{
    char t[160];
    int l = snprintf(t, sizeof t, fmt, v);
    if (l > 0)
        put(z, t, (size_t)l < sizeof t ? (size_t)l : sizeof t - 1);
}

static void esc(ser *z, const char *s, size_t l)
{
    for (size_t i = 0; i < l; i++) {
        if (s[i] == '<')
            puts_(z, "&lt;");
        else if (s[i] == '>')
            puts_(z, "&gt;");
        else if (s[i] == '&')
            puts_(z, "&amp;");
        else
            put(z, s + i, 1);
    }
}

static const char *upto(const char *t) { return strchr(t, '|'); }

static void tagged(ser *z, const char *open, const char *s, const char *e, const char *close)
{
    putf(z, open, z->next++);
    esc(z, s, (size_t)(e - s));
    puts_(z, close);
}

/** @brief Writes the token at t (mig_kexts.h's encoding); the token after it. */
static const char *emit(ser *z, const char *t)
{
    const char *e;
    switch (*t) {
    case 'R': {
        unsigned n = (unsigned)strtoul(t + 1, NULL, 10);
        e = upto(t) + 1;
        if (n < MAC_KEXT_OBJS && z->seen[n] >= 0) {
            putf(z, "<reference IDREF=\"%u\"/>", (unsigned)z->seen[n]);
        } else if (n < MAC_KEXT_OBJS) {
            z->seen[n] = (int32_t)z->next;
            emit(z, g_mac_kext_objs[n]);
        }
        return e;
    }
    case 's':
        e = upto(t);
        tagged(z, "<string ID=\"%u\">", t + 1, e, "</string>");
        return e + 1;
    case 'd':
        e = upto(t);
        tagged(z, "<data ID=\"%u\">", t + 1, e, "</data>");
        return e + 1;
    case 'i':
    case 'l':
        e = upto(t);
        putf(z, *t == 'i' ? "<integer size=\"32\" ID=\"%u\">0x" : "<integer size=\"64\" ID=\"%u\">0x", z->next++);
        put(z, t + 1, (size_t)(e - t - 1));
        puts_(z, "</integer>");
        return e + 1;
    case 't':
        puts_(z, "<true/>");
        return t + 1;
    case 'f':
        puts_(z, "<false/>");
        return t + 1;
    case 'M': {
        const char *a = upto(t), *b = upto(a + 1), *c = upto(b + 1);
        putf(z, "<dict ID=\"%u\">", z->next++);
        puts_(z, "<key>OSMetaClassName</key>");
        tagged(z, "<string ID=\"%u\">", t + 1, a, "</string>");
        if (b > a + 1) {
            puts_(z, "<key>OSMetaClassSuperclassName</key>");
            tagged(z, "<string ID=\"%u\">", a + 1, b, "</string>");
        }
        putf(z, "<key>OSMetaClassTrackingCount</key><integer size=\"32\" ID=\"%u\">0x", z->next++);
        put(z, b + 1, (size_t)(c - b - 1));
        puts_(z, "</integer></dict>");
        return c + 1;
    }
    case '[':
        putf(z, "<array ID=\"%u\">", z->next++);
        t++;
        while (*t != ']')
            t = emit(z, t);
        puts_(z, "</array>");
        return t + 1;
    case '{':
        putf(z, "<dict ID=\"%u\">", z->next++);
        t++;
        while (*t != '}') {
            e = upto(t);
            puts_(z, "<key>");
            esc(z, t + 1, (size_t)(e - t - 1));
            puts_(z, "</key>");
            t = emit(z, e + 1);
        }
        puts_(z, "</dict>");
        return t + 1;
    default:
        return t + strlen(t);
    }
}

/** @brief The token after the one at t, written nowhere. */
static const char *skip(const char *t)
{
    switch (*t) {
    case 'R':
    case 's':
    case 'd':
    case 'i':
    case 'l':
        return upto(t) + 1;
    case 't':
    case 'f':
        return t + 1;
    case 'M':
        return upto(upto(upto(t) + 1) + 1) + 1;
    case '[':
    case '{': {
        char close = *t == '[' ? ']' : '}';
        bool dict = *t == '{';
        t++;
        while (*t != close)
            t = skip(dict ? upto(t) + 1 : t);
        return t + 1;
    }
    default:
        return t + strlen(t);
    }
}

static bool always(const char *k)
{
    return !strcmp(k, "CFBundleIdentifier") || !strcmp(k, "CFBundlePackageType") ||
           !strcmp(k, "kOSBundleDextUniqueIdentifier");
}

/** @brief One kext's info dictionary with only the keys in want (all for NULL), still open when open is true. */
static void info(ser *z, const xp *x, const mac_kext *k, const xn *want, bool open)
{
    putf(z, "<dict ID=\"%u\">", z->next++);
    const char *t = k->info;
    while (*t == '^') {
        unsigned ki = (unsigned)(t[1] - '0');
        const char *key = ki < MAC_KEXT_KEYS ? g_mac_kext_keys[ki] : "";
        t += 2;
        if (!want || always(key) || holds(x, want, key, strlen(key))) {
            puts_(z, "<key>");
            puts_(z, key);
            puts_(z, "</key>");
            t = emit(z, t);
        } else {
            t = skip(t);
        }
    }
    if (!open)
        puts_(z, "</dict>");
}

static void ser_init(ser *z)
{
    memset(z, 0, sizeof *z);
    for (unsigned i = 0; i < MAC_KEXT_OBJS; i++)
        z->seen[i] = -1;
}

static bool named(const xp *x, const xn *ids, const char *id)
{
    return !ids || holds(x, ids, id, strlen(id));
}

/** @brief The string token under key ki in t (resolving a shared object): its text and length, or NULL. */
static const char *field(const char *t, const char *keyname, size_t *len)
{
    unsigned ki = MAC_KEXT_KEYS;
    for (unsigned i = 0; i < MAC_KEXT_KEYS; i++)
        if (!strcmp(g_mac_kext_keys[i], keyname))
            ki = i;
    if (ki == MAC_KEXT_KEYS)
        return NULL;
    while (*t == '^') {
        bool hit = (unsigned)(t[1] - '0') == ki;
        t += 2;
        if (hit) {
            if (*t == 'R') {
                unsigned n = (unsigned)strtoul(t + 1, NULL, 10);
                t = n < MAC_KEXT_OBJS ? g_mac_kext_objs[n] : "";
            }
            if (*t != 's' && *t != 'd')
                return NULL;
            *len = (size_t)(upto(t) - t - 1);
            return t + 1;
        }
        t = skip(t);
    }
    return NULL;
}

static int b64(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static bool uuid_field(const char *t, const char *keyname, uint8_t u[16])
{
    size_t l;
    const char *s = field(t, keyname, &l);
    if (!s || l < 24)
        return false;
    uint32_t acc = 0;
    int bits = 0, o = 0;
    for (size_t i = 0; i < l && o < 16; i++) {
        int v = b64(s[i]);
        if (v < 0)
            break;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            u[o++] = (uint8_t)(acc >> bits);
        }
    }
    return o == 16;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/** @brief uuid_parse over a request string. */
static bool uuid_parse_(const xn *s, uint8_t u[16])
{
    if (!s || s->kind != XN_STRING || s->n != 36)
        return false;
    int o = 0;
    for (uint32_t i = 0; i < 36;) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s->s[i++] != '-')
                return false;
            continue;
        }
        int a = hexv(s->s[i]), b = hexv(s->s[i + 1]);
        if (a < 0 || b < 0)
            return false;
        u[o++] = (uint8_t)(a << 4 | b);
        i += 2;
    }
    return true;
}

static void uuid_key(ser *z, const uint8_t u[16])
{
    char s[40];
    int o = 0;
    for (int i = 0; i < 16; i++) {
        o += snprintf(s + o, sizeof s - (size_t)o, "%02X", u[i]);
        if (i == 3 || i == 5 || i == 7 || i == 9)
            s[o++] = '-';
    }
    s[o] = 0;
    puts_(z, "<key>");
    puts_(z, s);
    puts_(z, "</key>");
}

static void get_loaded(ser *z, const xp *x, const xn *ids, const xn *want)
{
    bool all = want && holds(x, want, "OSBundleAllPrelinked", 20);
    putf(z, "<dict ID=\"%u\">", z->next++);
    for (unsigned i = 0; i < MAC_KEXTS; i++) {
        const mac_kext *k = &g_mac_kexts[i];
        if ((!all && !(k->flags & MAC_KEXT_LOADED)) || !named(x, ids, k->id))
            continue;
        puts_(z, "<key>");
        esc(z, k->id, strlen(k->id));
        puts_(z, "</key>");
        info(z, x, k, want, false);
    }
    puts_(z, "</dict>");
}

static int by_tag(const void *a, const void *b)
{
    const mac_kext *x = &g_mac_kexts[*(const uint16_t *)a], *y = &g_mac_kexts[*(const uint16_t *)b];
    return (int)x->tag - (int)y->tag;
}

static void by_uuid(ser *z, const xp *x, const xn *ids, const xn *want)
{
    uint16_t order[MAC_KEXTS];
    unsigned n = 0;
    for (unsigned i = 0; i < MAC_KEXTS; i++)
        if (g_mac_kexts[i].flags & MAC_KEXT_LOADED)
            order[n++] = (uint16_t)i;
    qsort(order, n, sizeof *order, by_tag);
    for (unsigned i = 0; i < MAC_KEXTS; i++)
        if (g_mac_kexts[i].flags & MAC_KEXT_DEXT_LOADED)
            order[n++] = (uint16_t)i;
    uint8_t keyu[MAC_KEXTS][16];
    uint16_t pick[MAC_KEXTS];
    unsigned np = 0;
    bool used[256];
    memset(used, 0, sizeof used);
    for (unsigned j = 0; j < n; j++) {
        const mac_kext *k = &g_mac_kexts[order[j]];
        uint8_t u[16], tu[16], key[16];
        if (!uuid_field(k->info, "OSBundleUUID", u) || !uuid_field(k->info, "OSBundleTextUUID", tu))
            continue;
        memcpy(key, u, 16);
        if (ids) {
            bool hit = false;
            unsigned at = 0;
            for (int32_t e = ids->kid; e >= 0 && !hit; e = x->node[e].next, at++) {
                uint8_t w[16];
                if (at < sizeof used && !used[at] && uuid_parse_(&x->node[e], w) &&
                    (!memcmp(w, u, 16) || !memcmp(w, tu, 16))) {
                    used[at] = true;
                    memcpy(key, w, 16);
                    hit = true;
                }
            }
            if (!hit)
                continue;
        }
        unsigned slot = np;
        for (unsigned q = 0; q < np; q++)
            if (!memcmp(keyu[q], key, 16))
                slot = q;
        memcpy(keyu[slot], key, 16);
        pick[slot] = order[j];
        if (slot == np)
            np++;
    }
    putf(z, "<dict ID=\"%u\">", z->next++);
    for (unsigned q = 0; q < np; q++) {
        uuid_key(z, keyu[q]);
        info(z, x, &g_mac_kexts[pick[q]], want, false);
    }
    puts_(z, "</dict>");
}

static const char *collection(ser *z, const xp *x, const xn *args, const xn *want)
{
    static char msg[160];
    const xn *type = get(x, args, "Collection Type");
    if (!type || type->kind != XN_STRING)
        return "Invalid 'Collection Type' argument to kext collection info request.";
    static const char *const kinds[] = { "Primary", "System", "Auxiliary", "Codeless", "Any" };
    const char *kind = NULL;
    for (unsigned i = 0; i < 5; i++)
        if (is(type, kinds[i]))
            kind = kinds[i];
    if (!kind) {
        snprintf(msg, sizeof msg, "Invalid 'Collection Type' argument value '%.*s' to kext collection info request.",
                 (int)(type->n > 64 ? 64 : type->n), type->s);
        return msg;
    }
    const xn *state = get(x, args, "Loaded State");
    if (state && state->kind != XN_STRING)
        return "Invalid 'Loaded State' argument to kext collection info request.";
    bool loaded = is(state, "Loaded"), unloaded = is(state, "Unloaded");
    if (state && !loaded && !unloaded && !is(state, "Any")) {
        snprintf(msg, sizeof msg, "Invalid 'Loaded State' argument value '%.*s' for '%s' collection info",
                 (int)(state->n > 64 ? 64 : state->n), state->s, kind);
        return msg;
    }
    putf(z, "<dict ID=\"%u\">", z->next++);
    for (unsigned i = 0; i < MAC_KEXTS; i++) {
        const mac_kext *k = &g_mac_kexts[i];
        size_t l = 0;
        const char *ct = field(k->info, "_BundleCollectionType", &l);
        if (strcmp(kind, "Any") && (!ct || l != strlen(kind) || memcmp(ct, kind, l)))
            continue;
        bool in = (k->flags & MAC_KEXT_LOADED) != 0;
        if ((loaded && !in) || (unloaded && in))
            continue;
        puts_(z, "<key>");
        esc(z, k->id, strlen(k->id));
        puts_(z, "</key>");
        info(z, x, k, want, false);
    }
    puts_(z, "</dict>");
    return NULL;
}

static void dexts(ser *z, const xp *x, const xn *ids, const xn *want)
{
    bool active = want && holds(x, want, "OSBundleDextStateActive", 23);
    bool on = want && holds(x, want, "OSBundleDextStateActiveLoaded", 29);
    bool off = want && holds(x, want, "OSBundleDextStateActiveUnloaded", 31);
    bool pending = want && holds(x, want, "OSBundleDextStatePendingUpgrade", 31);
    if (!active && !on && !off && !pending)
        active = true;
    putf(z, "<array ID=\"%u\">", z->next++);
    for (unsigned i = 0; i < MAC_KEXTS; i++) {
        const mac_kext *k = &g_mac_kexts[i];
        size_t l;
        if (!field(k->info, "kOSBundleDextUniqueIdentifier", &l) || !named(x, ids, k->id))
            continue;
        bool running = (k->flags & MAC_KEXT_DEXT_LOADED) != 0;
        if (!(active || (running ? on : off)))
            continue;
        info(z, x, k, want, true);
        putf(z, "<key>OSBundleDextState</key><string ID=\"%u\">", z->next++);
        puts_(z, running ? "OSBundleDextStateActiveLoaded" : "OSBundleDextStateActiveUnloaded");
        puts_(z, "</string></dict>");
    }
    puts_(z, "</array>");
}

static void requests(ser *z)
{
    putf(z, "<set ID=\"%u\">", z->next++);
    for (unsigned i = 0; i < MAC_KEXT_REQUESTS; i++) {
        const char *s = g_mac_kext_requests[i];
        tagged(z, "<string ID=\"%u\">", s, s + strlen(s), "</string>");
    }
    puts_(z, "</set>");
}

int32_t mac_kext_answer(char *s, char **resp, uint32_t *size, const char **msg)
{
    *resp = NULL;
    *size = 0;
    *msg = NULL;
    xp x = { s, calloc(XN_MAX, sizeof(xn)), 0 };
    if (!x.node)
        return KEXT_INTERNAL;
    int32_t root = value(&x, 0);
    const xn *top = root >= 0 ? &x.node[root] : NULL;
    const xn *pred = get(&x, top, "Kext Request Predicate");
    const xn *args = get(&x, top, "Kext Request Arguments");
    if (args && args->kind != XN_DICT)
        args = NULL;
    static const char *const root_only[] = { "Unload",         "Start",          "Stop",
                                             "Get Kernel Requests", "Send Resource", "loadfilesetkc",
                                             "LoadCodelessKext", "LoadFromKC",   "MissingAuxKCBundles",
                                             "AuxKCBundleAvailable", "DaemonReady" };
    int32_t op = KEXT_INVALID_ARGUMENT;
    for (unsigned i = 0; i < sizeof root_only / sizeof *root_only; i++)
        if (is(pred, root_only[i])) {
            *msg = "Access Failure - must be root user.";
            free(x.node);
            return KEXT_NOT_PRIVILEGED;
        }
    const xn *idv = get(&x, args, "CFBundleIdentifier");
    const xn *ids = idv && idv->kind == XN_ARRAY && idv->kid >= 0 ? idv : NULL;
    const xn *raw = get(&x, args, "Kext Request Info Keys");
    const xn *want = raw && raw->kind == XN_ARRAY && raw->kid >= 0 ? raw : NULL;
    bool info_pred = is(pred, "Get Loaded Kext Info") || is(pred, "Get Loaded Kext Info By UUID") ||
                     is(pred, "Get Kexts in Collection") || is(pred, "Get Dexts");
    ser z;
    ser_init(&z);
    bool answered = false;
    if (info_pred) {
        bool bad = raw && raw->kind != XN_ARRAY;
        for (const xn *e = raw && raw->kind == XN_ARRAY ? first(&x, raw) : NULL; e && !bad;
             e = e->next >= 0 ? &x.node[e->next] : NULL)
            bad = e->kind != XN_STRING;
        if (bad) {
            *msg = "Invalid arguments to kext info request.";
        } else if (is(pred, "Get Loaded Kext Info")) {
            get_loaded(&z, &x, ids, want);
            answered = true;
        } else if (is(pred, "Get Loaded Kext Info By UUID")) {
            by_uuid(&z, &x, ids, want);
            answered = true;
        } else if (is(pred, "Get Dexts")) {
            dexts(&z, &x, ids, want);
            answered = true;
        } else {
            *msg = collection(&z, &x, args, want);
            answered = !*msg;
            if (*msg)
                op = KEXT_INTERNAL;
        }
    } else if (is(pred, "Get All Load Requests")) {
        requests(&z);
        answered = true;
    }
    free(x.node);
    if (answered) {
        put(&z, "", 1);
        if (z.oom) {
            free(z.b);
            return KEXT_INTERNAL;
        }
        *resp = z.b;
        *size = (uint32_t)z.n;
        return 0;
    }
    free(z.b);
    return op;
}
