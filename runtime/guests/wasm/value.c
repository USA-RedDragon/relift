/**
 * @file value.c
 * @brief The host value model (value.h): a slot table of reference-counted values with a free list, and promises
 * whose reactions run as microtasks in the order they were queued.
 */
#include "value.h"
#include <relift/finish.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct prop {
    char *key;
    rlw_val v;
} prop;

typedef struct reaction {
    rlw_val on_ok, on_err, next;
} reaction;

typedef struct slot {
    uint32_t refs;
    uint8_t kind;
    union {
        double num;
        struct {
            char *s;
            size_t len;
        } str;
        struct {
            prop *p;
            const char *name;
            void (*poll)(rlw_realm *, rlw_val);
            uint32_t n, cap;
        } obj;
        struct {
            rlw_val *v;
            uint32_t n, cap;
        } arr;
        struct {
            rlw_fn *fn;
            void *data;
            void (*drop)(rlw_realm *r, void *data);
        } fn;
        struct {
            uint8_t state;
            rlw_val value;
            reaction *r;
            uint32_t n, cap;
        } pr;
        struct {
            uint32_t cls;
            void *ptr;
            void (*free_fn)(void *);
            void *(*clone)(void *);
        } host;
        uint32_t next_free;
    } u;
} slot;

typedef struct task {
    rlw_val fn, arg, next;
    uint8_t ok;
} task;

struct rlw_realm {
    uint64_t random;
    slot *s;
    uint32_t n, cap, free_head, live;
    task *q;
    size_t qhead, qn, qcap;
};

#define NONE UINT32_MAX
#define FIRST 4u

rlw_realm *rlw_realm_new(void)
{
    rlw_realm *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->random = (uint64_t)time(NULL) ^ (uintptr_t)r;
    r->cap = 64;
    r->s = calloc(r->cap, sizeof *r->s);
    if (!r->s) {
        free(r);
        return NULL;
    }
    r->s[RLW_UNDEFINED].kind = RLW_K_UNDEFINED;
    r->s[RLW_NULL].kind = RLW_K_NULL;
    r->s[RLW_TRUE].kind = RLW_K_BOOL;
    r->s[RLW_TRUE].u.num = 1;
    r->s[RLW_FALSE].kind = RLW_K_BOOL;
    r->n = FIRST;
    r->free_head = NONE;
    return r;
}

static void drop_slot(rlw_realm *r, rlw_val v);

void rlw_realm_free(rlw_realm *r)
{
    if (!r)
        return;
    for (uint32_t i = FIRST; i < r->n; i++)
        if (r->s[i].refs) {
            r->s[i].refs = 1;
            rlw_release(r, i);
        }
    free(r->s);
    free(r->q);
    free(r);
}

unsigned rlw_live(const rlw_realm *r) { return r->live; }

static slot *at(const rlw_realm *r, rlw_val v) { return v < r->n ? &r->s[v] : NULL; }

enum rlw_kind rlw_kind(const rlw_realm *r, rlw_val v)
{
    slot *s = at(r, v);
    return s && (v < FIRST || s->refs) ? (enum rlw_kind)s->kind : RLW_K_UNDEFINED;
}

static rlw_val alloc(rlw_realm *r, uint8_t kind)
{
    rlw_val v;
    if (r->free_head != NONE) {
        v = r->free_head;
        r->free_head = r->s[v].u.next_free;
    } else {
        if (r->n == r->cap) {
            slot *ns = realloc(r->s, (size_t)r->cap * 2 * sizeof *ns);
            if (!ns)
                rl_stop("wasm", "WebAssembly cannot grow the value table");
            r->s = ns;
            r->cap *= 2;
        }
        v = r->n++;
    }
    memset(&r->s[v], 0, sizeof r->s[v]);
    r->s[v].refs = 1;
    r->s[v].kind = kind;
    r->live++;
    return v;
}

rlw_val rlw_retain(rlw_realm *r, rlw_val v)
{
    if (v >= FIRST && v < r->n && r->s[v].refs)
        r->s[v].refs++;
    return v;
}

void rlw_release(rlw_realm *r, rlw_val v)
{
    if (v < FIRST || v >= r->n || !r->s[v].refs)
        return;
    if (--r->s[v].refs == 0)
        drop_slot(r, v);
}

static void drop_slot(rlw_realm *r, rlw_val v)
{
    slot c = r->s[v];
    switch (c.kind) {
    case RLW_K_STRING:
        free(c.u.str.s);
        break;
    case RLW_K_OBJECT:
        for (uint32_t i = 0; i < c.u.obj.n; i++) {
            free(c.u.obj.p[i].key);
            rlw_release(r, c.u.obj.p[i].v);
        }
        free(c.u.obj.p);
        break;
    case RLW_K_ARRAY:
        for (uint32_t i = 0; i < c.u.arr.n; i++)
            rlw_release(r, c.u.arr.v[i]);
        free(c.u.arr.v);
        break;
    case RLW_K_PROMISE:
        rlw_release(r, c.u.pr.value);
        for (uint32_t i = 0; i < c.u.pr.n; i++) {
            rlw_release(r, c.u.pr.r[i].on_ok);
            rlw_release(r, c.u.pr.r[i].on_err);
            rlw_release(r, c.u.pr.r[i].next);
        }
        free(c.u.pr.r);
        break;
    case RLW_K_FUNCTION:
        if (c.u.fn.drop)
            c.u.fn.drop(r, c.u.fn.data);
        break;
    case RLW_K_HOST:
        if (c.u.host.free_fn)
            c.u.host.free_fn(c.u.host.ptr);
        break;
    default:
        break;
    }
    r->s[v].refs = 0;
    r->s[v].kind = RLW_K_UNDEFINED;
    r->s[v].u.next_free = r->free_head;
    r->free_head = v;
    r->live--;
}

rlw_val rlw_bool(int b) { return b ? RLW_TRUE : RLW_FALSE; }

int rlw_truthy(const rlw_realm *r, rlw_val v)
{
    switch (rlw_kind(r, v)) {
    case RLW_K_UNDEFINED:
    case RLW_K_NULL:
        return 0;
    case RLW_K_BOOL:
        return v == RLW_TRUE;
    case RLW_K_NUMBER: {
        double d = r->s[v].u.num;
        return d == d && d != 0;
    }
    case RLW_K_STRING:
        return r->s[v].u.str.len != 0;
    default:
        return 1;
    }
}

rlw_val rlw_number(rlw_realm *r, double d)
{
    rlw_val v = alloc(r, RLW_K_NUMBER);
    r->s[v].u.num = d;
    return v;
}

double rlw_num(const rlw_realm *r, rlw_val v)
{
    enum rlw_kind k = rlw_kind(r, v);
    if (k == RLW_K_NUMBER || k == RLW_K_BOOL)
        return r->s[v].u.num;
    return NAN;
}

rlw_val rlw_string(rlw_realm *r, const char *s, size_t len)
{
    char *c = malloc(len + 1);
    if (!c)
        rl_stop("wasm", "WebAssembly cannot allocate a string");
    memcpy(c, s, len);
    c[len] = 0;
    rlw_val v = alloc(r, RLW_K_STRING);
    r->s[v].u.str.s = c;
    r->s[v].u.str.len = len;
    return v;
}

const char *rlw_str(const rlw_realm *r, rlw_val v, size_t *len)
{
    if (rlw_kind(r, v) != RLW_K_STRING)
        return NULL;
    if (len)
        *len = r->s[v].u.str.len;
    return r->s[v].u.str.s;
}

typedef struct debug_buffer {
    char *bytes;
    size_t len, cap;
    rlw_val path[128];
} debug_buffer;

static void append_bytes(debug_buffer *b, const char *s, size_t n)
{
    if (n > SIZE_MAX - b->len)
        rl_stop("wasm", "WebAssembly debug string length overflow");
    if (b->len + n > b->cap) {
        b->cap = b->len + n;
        if (b->cap < SIZE_MAX / 2)
            b->cap *= 2;
        b->bytes = realloc(b->bytes, b->cap);
        if (!b->bytes)
            rl_stop("wasm", "WebAssembly cannot grow the debug string buffer");
    }
    if (n)
        memcpy(b->bytes + b->len, s, n);
    b->len += n;
}

static void append_text(debug_buffer *b, const char *s) { append_bytes(b, s, strlen(s)); }

static void quote_json(debug_buffer *b, const char *s, size_t len)
{
    append_text(b, "\"");
    for (size_t i = 0; i < len; i++) {
        unsigned char c = s[i];
        static const char escapes[] = "\"\\\b\f\n\r\t";
        const char *esc = c ? strchr(escapes, c) : NULL;
        if (esc) {
            append_text(b, "\\");
            append_bytes(b, &"\"\\bfnrt"[esc - escapes], 1);
        } else if (c < 32) {
            char hex[7];
            snprintf(hex, sizeof hex, "\\u%04x", (unsigned)c);
            append_text(b, hex);
        } else {
            append_bytes(b, s + i, 1);
        }
    }
    append_text(b, "\"");
}

static void debug_number(debug_buffer *b, double d, int json)
{
    if (!isfinite(d)) {
        append_text(b, json ? "null" : isnan(d) ? "NaN" : d < 0 ? "-Infinity" : "Infinity");
        return;
    }
    if (d == 0) {
        append_text(b, "0");
        return;
    }
    char text[64];
    int digits = 1;
    for (; digits <= 17; digits++) {
        snprintf(text, sizeof text, "%.*g", digits, d);
        if (strtod(text, NULL) == d)
            break;
    }
    char *e = strchr(text, 'e');
    if (e) {
        int exponent = atoi(e + 1);
        if (exponent >= -6 && exponent < 21) {
            int places = digits - 1 - exponent;
            snprintf(text, sizeof text, "%.*f", places > 0 ? places : 0, d);
        } else {
            snprintf(e, sizeof text - (size_t)(e - text), "e%+d", exponent);
        }
    }
    append_text(b, text);
}

/* debugString recurses in arrays but uses JSON.stringify inside plain objects. */
static int debug_value(rlw_realm *r, rlw_val v, debug_buffer *b, size_t depth, int json)
{
    const slot *s = &r->s[v];
    switch (rlw_kind(r, v)) {
    case RLW_K_UNDEFINED: append_text(b, json ? "null" : "undefined"); break;
    case RLW_K_NULL: append_text(b, "null"); break;
    case RLW_K_BOOL: append_text(b, v == RLW_TRUE ? "true" : "false"); break;
    case RLW_K_NUMBER: debug_number(b, s->u.num, json); break;
    case RLW_K_STRING: quote_json(b, s->u.str.s, s->u.str.len); break;
    case RLW_K_FUNCTION: append_text(b, json ? "null" : "Function"); break;
    case RLW_K_PROMISE: append_text(b, json ? "{}" : "Promise"); break;
    case RLW_K_HOST: append_text(b, json ? "{}" : "Object({})"); break;
    case RLW_K_ARRAY:
    case RLW_K_OBJECT: {
        if (depth == sizeof b->path / sizeof *b->path)
            return 0;
        for (size_t i = 0; i < depth; i++)
            if (b->path[i] == v)
                return 0;
        b->path[depth] = v;
        if (s->kind == RLW_K_ARRAY) {
            append_text(b, "[");
            for (uint32_t i = 0; i < s->u.arr.n; i++) {
                if (i)
                    append_text(b, json ? "," : ", ");
                if (!debug_value(r, s->u.arr.v[i], b, depth + 1, json))
                    return 0;
            }
            append_text(b, "]");
        } else if (!json && rlw_instanceof(r, v, "Error")) {
            const char *keys[] = {"name", "message", "stack"};
            for (unsigned i = 0; i < 3; i++) {
                rlw_val field = rlw_get(r, v, keys[i]);
                size_t n;
                const char *str = rlw_str(r, field, &n);
                if (str)
                    append_bytes(b, str, n);
                else
                    append_text(b, "undefined");
                rlw_release(r, field);
                append_text(b, i == 0 ? ": " : i == 1 ? "\n" : "");
            }
        } else if (!json && s->u.obj.name && strcmp(s->u.obj.name, "Object")) {
            append_text(b, s->u.obj.name);
        } else {
            size_t start = b->len;
            append_text(b, json ? "{" : "Object({");
            int comma = 0;
            for (uint32_t i = 0; i < s->u.obj.n; i++) {
                prop p = s->u.obj.p[i];
                if (p.v == RLW_UNDEFINED || rlw_kind(r, p.v) == RLW_K_FUNCTION)
                    continue;
                if (comma)
                    append_text(b, ",");
                comma = 1;
                quote_json(b, p.key, strlen(p.key));
                append_text(b, ":");
                if (!debug_value(r, p.v, b, depth + 1, 1)) {
                    if (json)
                        return 0;
                    b->len = start;
                    append_text(b, "Object");
                    return 1;
                }
            }
            append_text(b, json ? "}" : "})");
        }
        break;
    }
    }
    return 1;
}

rlw_val rlw_debug_string(rlw_realm *r, rlw_val value)
{
    debug_buffer b = {0};
    int ok = debug_value(r, value, &b, 0, 0);
    rlw_val result = ok ? rlw_string(r, b.bytes, b.len) : rlw_string(r, "Object", 6);
    free(b.bytes);
    return result;
}

rlw_val rlw_object(rlw_realm *r) { return alloc(r, RLW_K_OBJECT); }

rlw_val rlw_instance(rlw_realm *r, const char *name)
{
    rlw_val o = rlw_object(r);
    r->s[o].u.obj.name = name;
    return o;
}

int rlw_instanceof(const rlw_realm *r, rlw_val obj, const char *name)
{
    return rlw_kind(r, obj) == RLW_K_OBJECT && r->s[obj].u.obj.name && !strcmp(r->s[obj].u.obj.name, name);
}

void rlw_set(rlw_realm *r, rlw_val o, const char *key, rlw_val v)
{
    if (rlw_kind(r, o) != RLW_K_OBJECT) {
        rlw_release(r, v);
        return;
    }
    slot *s = &r->s[o];
    for (uint32_t i = 0; i < s->u.obj.n; i++)
        if (strcmp(s->u.obj.p[i].key, key) == 0) {
            rlw_val old = s->u.obj.p[i].v;
            s->u.obj.p[i].v = v;
            rlw_release(r, old);
            return;
        }
    if (s->u.obj.n == s->u.obj.cap) {
        uint32_t cap = s->u.obj.cap ? s->u.obj.cap * 2 : 4;
        prop *np = realloc(s->u.obj.p, cap * sizeof *np);
        if (!np)
            rl_stop("wasm", "WebAssembly cannot grow the object property table");
        s->u.obj.p = np;
        s->u.obj.cap = cap;
    }
    size_t kl = strlen(key) + 1;
    char *k = malloc(kl);
    if (!k)
        rl_stop("wasm", "WebAssembly cannot copy a property name");
    memcpy(k, key, kl);
    s->u.obj.p[s->u.obj.n++] = (prop){k, v};
}

rlw_val rlw_get(rlw_realm *r, rlw_val o, const char *key)
{
    if (rlw_kind(r, o) == RLW_K_ARRAY && !strcmp(key, "length"))
        return rlw_number(r, rlw_length(r, o));
    if (rlw_kind(r, o) != RLW_K_OBJECT)
        return RLW_UNDEFINED;
    slot *s = &r->s[o];
    for (uint32_t i = 0; i < s->u.obj.n; i++)
        if (strcmp(s->u.obj.p[i].key, key) == 0)
            return rlw_retain(r, s->u.obj.p[i].v);
    return RLW_UNDEFINED;
}

rlw_val rlw_random(rlw_realm *r)
{
    uint64_t z = (r->random += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return rlw_number(r,(double)((z ^ (z >> 31)) >> 11) * 0x1p-53);
}

int rlw_has(rlw_realm *r, rlw_val obj, const char *key)
{
    if (rlw_kind(r,obj) != RLW_K_OBJECT)
        return 0;
    const slot *s = &r->s[obj];
    for (uint32_t i = 0; i < s->u.obj.n; i++)
        if (!strcmp(s->u.obj.p[i].key,key))
            return 1;
    return 0;
}

rlw_val rlw_array(rlw_realm *r) { return alloc(r, RLW_K_ARRAY); }

void rlw_push(rlw_realm *r, rlw_val a, rlw_val v)
{
    if (rlw_kind(r, a) != RLW_K_ARRAY) {
        rlw_release(r, v);
        return;
    }
    slot *s = &r->s[a];
    if (s->u.arr.n == s->u.arr.cap) {
        uint32_t cap = s->u.arr.cap ? s->u.arr.cap * 2 : 4;
        rlw_val *nv = realloc(s->u.arr.v, cap * sizeof *nv);
        if (!nv)
            rl_stop("wasm", "WebAssembly cannot grow an array");
        s->u.arr.v = nv;
        s->u.arr.cap = cap;
    }
    s->u.arr.v[s->u.arr.n++] = v;
}

uint32_t rlw_length(const rlw_realm *r, rlw_val a)
{
    return rlw_kind(r, a) == RLW_K_ARRAY ? r->s[a].u.arr.n : 0;
}

rlw_val rlw_index(rlw_realm *r, rlw_val a, uint32_t i)
{
    if (rlw_kind(r, a) != RLW_K_ARRAY || i >= r->s[a].u.arr.n)
        return RLW_UNDEFINED;
    return rlw_retain(r, r->s[a].u.arr.v[i]);
}

rlw_val rlw_function_owning(rlw_realm *r, rlw_fn *fn, void *data, void (*drop)(rlw_realm *r, void *data))
{
    rlw_val v = alloc(r, RLW_K_FUNCTION);
    r->s[v].u.fn.fn = fn;
    r->s[v].u.fn.data = data;
    r->s[v].u.fn.drop = drop;
    return v;
}

rlw_val rlw_function(rlw_realm *r, rlw_fn *fn, void *data) { return rlw_function_owning(r, fn, data, NULL); }

#define STORAGE 0x42595445u
#define OWN_BYTES 0x42554646u

static void *copy_access(void *data)
{
    rlw_storage_fn **fn = malloc(sizeof *fn);
    if (!fn)
        rl_stop("wasm", "WebAssembly cannot clone a storage accessor");
    *fn = *(rlw_storage_fn **)data;
    return fn;
}

void rlw_storage(rlw_realm *r, rlw_val buffer, rlw_storage_fn *access)
{
    rlw_storage_fn **fn = malloc(sizeof *fn);
    if (!fn)
        rl_stop("wasm", "WebAssembly cannot allocate a storage accessor");
    *fn = access;
    rlw_set(r, buffer, "\001storage", rlw_cloneable_host(r, STORAGE, fn, free, copy_access));
}

static uint8_t *buffer_bytes(rlw_realm *r, rlw_val buffer, size_t *size)
{
    rlw_val h = rlw_get(r, buffer, "\001storage");
    rlw_storage_fn **fn = rlw_host_ptr(r, h, STORAGE);
    uint8_t *ptr = fn ? (*fn)(r, buffer, size) : NULL;
    rlw_release(r, h);
    return ptr;
}

uint8_t *rlw_bytes(rlw_realm *r, rlw_val value, size_t *size)
{
    *size = 0;
    rlw_view *span = rlw_host_ptr(r, value, RLW_VIEW);
    if (span) {
        *size = span->bytes;
        return span->data;
    }
    if (!rlw_instanceof(r, value, "Uint8Array") && !rlw_instanceof(r,value,"Uint8ClampedArray"))
        return buffer_bytes(r, value, size);
    rlw_val buffer = rlw_get(r, value, "buffer");
    rlw_val start = rlw_get(r, value, "byteOffset"), count = rlw_get(r, value, "byteLength");
    size_t capacity = 0;
    uint8_t *ptr = buffer_bytes(r, buffer, &capacity);
    double off = rlw_num(r, start), n = rlw_num(r, count);
    rlw_release(r, start);
    rlw_release(r, count);
    rlw_release(r, buffer);
    if (!ptr || !(off >= 0 && off <= capacity && n >= 0 && n <= capacity - off))
        return NULL;
    *size = (size_t)n;
    return ptr + (size_t)off;
}

rlw_val rlw_u8_view(rlw_realm *r, rlw_val buffer, size_t offset, size_t count)
{
    size_t n;
    if (!buffer_bytes(r, buffer, &n) || offset > n || count > n - offset)
        return RLW_UNDEFINED;
    rlw_val array = rlw_instance(r, "Uint8Array");
    rlw_set(r, array, "buffer", rlw_retain(r, buffer));
    rlw_set(r, array, "byteOffset", rlw_number(r, offset));
    rlw_set(r, array, "byteLength", rlw_number(r, count));
    rlw_set(r, array, "length", rlw_number(r, count));
    return array;
}

typedef struct byte_store {
    size_t size;
    uint8_t data[];
} byte_store;

static void *copy_store(void *data)
{
    byte_store *store = data;
    size_t bytes = sizeof *store + store->size;
    void *copy = malloc(bytes);
    if (!copy)
        rl_stop("wasm", "WebAssembly cannot clone a byte buffer");
    return memcpy(copy,store,bytes);
}

static void *own_bytes(rlw_realm *r, rlw_val buffer, size_t *size)
{
    rlw_val h = rlw_get(r, buffer, "\001data");
    byte_store *store = rlw_host_ptr(r, h, OWN_BYTES);
    rlw_release(r, h);
    if (!store)
        return NULL;
    *size = store->size;
    return store->data;
}

rlw_val rlw_u8_copy(rlw_realm *r, const uint8_t *data, size_t count)
{
    if (count > SIZE_MAX - sizeof(byte_store))
        return RLW_UNDEFINED;
    byte_store *store = calloc(1, sizeof *store + count);
    if (!store)
        return RLW_UNDEFINED;
    store->size = count;
    if (data && count)
        memcpy(store->data, data, count);
    rlw_val buffer = rlw_instance(r, "ArrayBuffer");
    rlw_set(r, buffer, "\001data", rlw_cloneable_host(r, OWN_BYTES, store, free, copy_store));
    rlw_set(r, buffer, "byteLength", rlw_number(r, count));
    rlw_storage(r, buffer, own_bytes);
    rlw_val view = rlw_u8_view(r, buffer, 0, count);
    rlw_release(r, buffer);
    return view;
}

static void drop_handle(rlw_realm *r, void *data) { rlw_release(r, (rlw_val)(uintptr_t)data); }

rlw_val rlw_call(rlw_realm *r, rlw_val f, rlw_val self, const rlw_val *args, unsigned n)
{
    if (rlw_kind(r, f) != RLW_K_FUNCTION)
        return RLW_UNDEFINED;
    rlw_fn *fn = r->s[f].u.fn.fn;
    void *data = r->s[f].u.fn.data;
    rlw_retain(r, f);
    rlw_val out = fn(r, data, self, args, n);
    rlw_release(r, f);
    return out;
}

rlw_val rlw_host(rlw_realm *r, uint32_t cls, void *ptr, void (*free_fn)(void *))
{
    rlw_val v = alloc(r, RLW_K_HOST);
    r->s[v].u.host.cls = cls;
    r->s[v].u.host.ptr = ptr;
    r->s[v].u.host.free_fn = free_fn;
    return v;
}

rlw_val rlw_cloneable_host(rlw_realm *r, uint32_t cls, void *ptr, void (*drop)(void *), void *(*clone)(void *))
{
    rlw_val v = rlw_host(r, cls, ptr, drop);
    r->s[v].u.host.clone = clone;
    return v;
}

void *rlw_host_ptr(const rlw_realm *r, rlw_val v, uint32_t cls)
{
    if (rlw_kind(r, v) != RLW_K_HOST || r->s[v].u.host.cls != cls)
        return NULL;
    return r->s[v].u.host.ptr;
}

static void enqueue(rlw_realm *r, rlw_val fn, rlw_val arg, rlw_val next, int ok)
{
    if (r->qn == r->qcap) {
        size_t cap = r->qcap ? r->qcap * 2 : 16;
        task *nq = malloc(cap * sizeof *nq);
        if (!nq)
            rl_stop("wasm", "WebAssembly cannot grow the microtask queue");
        for (size_t i = 0; i < r->qn; i++)
            nq[i] = r->q[(r->qhead + i) % r->qcap];
        free(r->q);
        r->q = nq;
        r->qcap = cap;
        r->qhead = 0;
    }
    r->q[(r->qhead + r->qn) % r->qcap] = (task){rlw_retain(r, fn), rlw_retain(r, arg), rlw_retain(r, next), (uint8_t)ok};
    r->qn++;
}

static void settle(rlw_realm *r, rlw_val p, int ok, rlw_val value);

static rlw_val adopt_ok(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n);
static rlw_val adopt_err(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n);

/** Resolves p with value: adopts the state of a promise value, else fulfills. */
static void resolve_with(rlw_realm *r, rlw_val p, rlw_val value)
{
    if (rlw_kind(r, value) == RLW_K_PROMISE && value != p) {
        rlw_val ok = rlw_function_owning(r, adopt_ok, (void *)(uintptr_t)rlw_retain(r, p), drop_handle);
        rlw_val err = rlw_function_owning(r, adopt_err, (void *)(uintptr_t)rlw_retain(r, p), drop_handle);
        rlw_release(r, rlw_then(r, value, ok, err));
        rlw_release(r, ok);
        rlw_release(r, err);
        return;
    }
    settle(r, p, 1, value);
}

static rlw_val adopt_ok(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    rlw_val p = (rlw_val)(uintptr_t)data;
    settle(r, p, 1, n ? a[0] : RLW_UNDEFINED);
    return RLW_UNDEFINED;
}

static rlw_val adopt_err(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    rlw_val p = (rlw_val)(uintptr_t)data;
    settle(r, p, 0, n ? a[0] : RLW_UNDEFINED);
    return RLW_UNDEFINED;
}

static void settle(rlw_realm *r, rlw_val p, int ok, rlw_val value)
{
    if (rlw_kind(r, p) != RLW_K_PROMISE || r->s[p].u.pr.state != RLW_PENDING)
        return;
    slot *s = &r->s[p];
    s->u.pr.state = ok ? RLW_FULFILLED : RLW_REJECTED;
    s->u.pr.value = rlw_retain(r, value);
    reaction *rs = s->u.pr.r;
    uint32_t n = s->u.pr.n;
    s->u.pr.r = NULL;
    s->u.pr.n = s->u.pr.cap = 0;
    for (uint32_t i = 0; i < n; i++) {
        enqueue(r, ok ? rs[i].on_ok : rs[i].on_err, value, rs[i].next, ok);
        rlw_release(r, rs[i].on_ok);
        rlw_release(r, rs[i].on_err);
        rlw_release(r, rs[i].next);
    }
    free(rs);
}

static rlw_val resolve_fn(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    resolve_with(r, (rlw_val)(uintptr_t)data, n ? a[0] : RLW_UNDEFINED);
    return RLW_UNDEFINED;
}

static rlw_val reject_fn(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    settle(r, (rlw_val)(uintptr_t)data, 0, n ? a[0] : RLW_UNDEFINED);
    return RLW_UNDEFINED;
}

rlw_val rlw_promise(rlw_realm *r, rlw_val *resolve, rlw_val *reject)
{
    rlw_val p = alloc(r, RLW_K_PROMISE);
    if (resolve)
        *resolve = rlw_function_owning(r, resolve_fn, (void *)(uintptr_t)rlw_retain(r, p), drop_handle);
    if (reject)
        *reject = rlw_function_owning(r, reject_fn, (void *)(uintptr_t)rlw_retain(r, p), drop_handle);
    return p;
}

rlw_val rlw_then(rlw_realm *r, rlw_val p, rlw_val on_ok, rlw_val on_err)
{
    rlw_val next = rlw_promise(r, NULL, NULL);
    if (rlw_kind(r, p) != RLW_K_PROMISE) {
        settle(r, next, 1, p);
        return next;
    }
    slot *s = &r->s[p];
    if (s->u.pr.state != RLW_PENDING) {
        int ok = s->u.pr.state == RLW_FULFILLED;
        enqueue(r, ok ? on_ok : on_err, s->u.pr.value, next, ok);
        return next;
    }
    if (s->u.pr.n == s->u.pr.cap) {
        uint32_t cap = s->u.pr.cap ? s->u.pr.cap * 2 : 2;
        reaction *nr = realloc(s->u.pr.r, cap * sizeof *nr);
        if (!nr)
            rl_stop("wasm", "WebAssembly cannot grow the promise reaction list");
        s = &r->s[p];
        s->u.pr.r = nr;
        s->u.pr.cap = cap;
    }
    s->u.pr.r[s->u.pr.n++] = (reaction){rlw_retain(r, on_ok), rlw_retain(r, on_err), rlw_retain(r, next)};
    return next;
}

enum rlw_promise_state rlw_promise_state(const rlw_realm *r, rlw_val p)
{
    return rlw_kind(r, p) == RLW_K_PROMISE ? (enum rlw_promise_state)r->s[p].u.pr.state : RLW_PENDING;
}

rlw_val rlw_promise_value(rlw_realm *r, rlw_val p)
{
    if (rlw_kind(r, p) != RLW_K_PROMISE || r->s[p].u.pr.state == RLW_PENDING)
        return RLW_UNDEFINED;
    return rlw_retain(r, r->s[p].u.pr.value);
}

void *rlw_function_data(const rlw_realm *r, rlw_val f, rlw_fn *fn)
{
    return rlw_kind(r, f) == RLW_K_FUNCTION && r->s[f].u.fn.fn == fn ? r->s[f].u.fn.data : NULL;
}

rlw_val rlw_resolved(rlw_realm *r, rlw_val value)
{
    if (rlw_kind(r, value) == RLW_K_PROMISE)
        return rlw_retain(r, value);
    rlw_val p = rlw_promise(r, NULL, NULL);
    settle(r, p, 1, value);
    return p;
}

rlw_val rlw_queue_microtask(rlw_realm *r, rlw_val fn)
{
    enqueue(r, fn, RLW_UNDEFINED, RLW_UNDEFINED, 1);
    return RLW_UNDEFINED;
}

void rlw_run_microtasks(rlw_realm *r)
{
    while (r->qn) {
        task t = r->q[r->qhead];
        r->qhead = (r->qhead + 1) % r->qcap;
        r->qn--;
        if (rlw_kind(r, t.fn) == RLW_K_FUNCTION) {
            rlw_val out = rlw_call(r, t.fn, RLW_UNDEFINED, &t.arg, t.next != RLW_UNDEFINED);
            if (t.next != RLW_UNDEFINED)
                resolve_with(r, t.next, out);
            rlw_release(r, out);
        } else {
            settle(r, t.next, t.ok, t.arg);
        }
        rlw_release(r, t.fn);
        rlw_release(r, t.arg);
        rlw_release(r, t.next);
    }
}
static int clone_value(rlw_realm *to, const rlw_realm *from, rlw_val value, rlw_val *copy, rlw_val *seen, unsigned depth)
{
    if (depth > 256 || value >= from->n)
        return 0;
    if (value < FIRST || seen[value]) {
        *copy = value < FIRST ? value : rlw_retain(to,seen[value]);
        return 1;
    }
    const slot *s = &from->s[value];
    switch (rlw_kind(from,value)) {
    case RLW_K_NUMBER: *copy = rlw_number(to,s->u.num); return 1;
    case RLW_K_STRING: *copy = rlw_string(to,s->u.str.s,s->u.str.len); return 1;
    case RLW_K_HOST:
        if (!s->u.host.clone)
            return 0;
        *copy = rlw_cloneable_host(to, s->u.host.cls, s->u.host.clone(s->u.host.ptr),
                                   s->u.host.free_fn, s->u.host.clone);
        seen[value] = *copy;
        return 1;
    case RLW_K_ARRAY:
    case RLW_K_OBJECT: break;
    default: return 0;
    }
    int array = s->kind == RLW_K_ARRAY;
    rlw_val obj = array ? rlw_array(to) : rlw_instance(to, s->u.obj.name);
    seen[value] = obj;
    uint32_t n = array ? s->u.arr.n : s->u.obj.n;
    for (uint32_t i = 0; i < n; i++) {
        rlw_val v = array ? s->u.arr.v[i] : s->u.obj.p[i].v;
        rlw_val child;
        if (!clone_value(to,from,v,&child,seen,depth+1)) {
            rlw_release(to,obj);
            return 0;
        }
        if (array)
            rlw_push(to,obj,child);
        else
            rlw_set(to,obj,s->u.obj.p[i].key,child);
    }
    *copy = obj;
    return 1;
}

void rlw_watch(rlw_realm *r, rlw_val obj, void (*poll)(rlw_realm *, rlw_val))
{
    if (rlw_kind(r, obj) == RLW_K_OBJECT)
        r->s[obj].u.obj.poll = poll;
}

void rlw_poll(rlw_realm *r)
{
    uint32_t end = r->n;
    for (rlw_val i = FIRST; i < end; i++) {
        if (rlw_kind(r, i) == RLW_K_OBJECT && r->s[i].u.obj.poll) {
            rlw_retain(r, i);
            r->s[i].u.obj.poll(r, i);
            rlw_release(r, i);
        }
    }
}

int rlw_clone(rlw_realm *to, const rlw_realm *from, rlw_val value, rlw_val *copy)
{
    return rlw_clone_mapped(to, from, value, copy, RLW_UNDEFINED, RLW_UNDEFINED);
}

int rlw_clone_mapped(rlw_realm *to, const rlw_realm *from, rlw_val value, rlw_val *copy,
                     rlw_val sources, rlw_val destinations)
{
    if (to == from)
        return 0;
    rlw_val *seen = calloc(from->n,sizeof *seen);
    if (!seen)
        rl_stop("wasm", "WebAssembly cannot allocate the object clone map");
    uint32_t count = rlw_length(from, sources);
    int ok = count == rlw_length(to, destinations);
    for (uint32_t i = 0; ok && i < count; i++) {
        rlw_val src = from->s[sources].u.arr.v[i], dst = to->s[destinations].u.arr.v[i];
        ok = src >= FIRST && src < from->n && !seen[src] && dst >= FIRST && dst < to->n;
        if (ok)
            seen[src] = dst;
    }
    ok = ok && clone_value(to,from,value,copy,seen,0);
    free(seen);
    return ok;
}
int rlw_same_value(const rlw_realm *r, rlw_val a, rlw_val b)
{
    if (a == b)
        return 1;
    enum rlw_kind kind = rlw_kind(r,a);
    if (kind != rlw_kind(r,b))
        return 0;
    if (kind == RLW_K_NUMBER) {
        double x = rlw_num(r,a), y = rlw_num(r,b);
        return (isnan(x) && isnan(y)) || (x == y && signbit(x) == signbit(y));
    }
    if (kind == RLW_K_STRING) {
        size_t x,y;
        const char *s = rlw_str(r,a,&x), *t = rlw_str(r,b,&y);
        return x == y && !memcmp(s,t,x);
    }
    return 0;
}
rlw_val rlw_clamped_array(rlw_realm *r, rlw_val source)
{
    size_t n;
    const uint8_t *bytes = rlw_bytes(r,source,&n);
    if (!bytes)
        return RLW_UNDEFINED;
    /* An ArrayBuffer is viewed, a typed array is copied. */
    rlw_val view = rlw_instanceof(r,source,"ArrayBuffer") ? rlw_u8_view(r,source,0,n) : rlw_u8_copy(r,bytes,n);
    if (view != RLW_UNDEFINED)
        r->s[view].u.obj.name = "Uint8ClampedArray";
    return view;
}
