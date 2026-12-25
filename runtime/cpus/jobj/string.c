/**
 * @file string.c
 * @brief java.lang.String objects: modified UTF-8 in and out, the program's string constants and the intern table.
 */
#include "jobj_int.h"

#include <stdlib.h>
#include <string.h>

uint32_t jobj_mutf8_decode(const char *bytes, uint32_t length, uint16_t *out)
{
    const uint8_t *b = (const uint8_t *)bytes;
    uint32_t i = 0, n = 0;
    while (i < length) {
        uint32_t c = b[i];
        if (c < 0x80) {
            out[n++] = (uint16_t)c;
            i++;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < length && (b[i + 1] & 0xC0) == 0x80) {
            out[n++] = (uint16_t)((c & 0x1F) << 6 | (b[i + 1] & 0x3F));
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < length && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80) {
            out[n++] = (uint16_t)((c & 0x0F) << 12 | (b[i + 1] & 0x3F) << 6 | (b[i + 2] & 0x3F));
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < length && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80 &&
                   (b[i + 3] & 0xC0) == 0x80) {
            uint32_t cp = (c & 0x07) << 18 | (uint32_t)(b[i + 1] & 0x3F) << 12 | (uint32_t)(b[i + 2] & 0x3F) << 6 |
                          (b[i + 3] & 0x3F);
            if (cp >= 0x10000 && cp <= 0x10FFFF) {
                cp -= 0x10000;
                out[n++] = (uint16_t)(0xD800 | cp >> 10);
                out[n++] = (uint16_t)(0xDC00 | (cp & 0x3FF));
            } else {
                out[n++] = 0xFFFD;
            }
            i += 4;
        } else {
            out[n++] = 0xFFFD;
            i++;
        }
    }
    return n;
}

static size_t unit_bytes(uint16_t u) { return u != 0 && u < 0x80 ? 1 : u < 0x800 ? 2 : 3; }

size_t jobj_mutf8_length(const uint16_t *chars, uint32_t count)
{
    size_t n = 0;
    for (uint32_t i = 0; i < count; i++)
        n += unit_bytes(chars[i]);
    return n;
}

int32_t jobj_string_hash(const uint16_t *chars, uint32_t count)
{
    uint32_t h = 0;
    for (uint32_t i = 0; i < count; i++)
        h = 31 * h + chars[i];
    return (int32_t)h;
}

const uint16_t *rl_j_string_chars(rl_j_ref s, uint32_t *count)
{
    const rl_j_library *l = jobj_g.lib;
    rl_j_ref v = jobj_get32(s, l->string_value);
    uint32_t off = l->string_offset ? jobj_get32(s, l->string_offset) : 0;
    uint32_t n = l->string_count ? jobj_get32(s, l->string_count) : (v ? jobj_get32(v, RL_J_ARRAY_LENGTH) : 0);
    *count = n;
    if (!v)
        return NULL;
    return (const uint16_t *)(jobj_g.base + v + RL_J_ARRAY_DATA + (size_t)off * 2);
}

size_t rl_j_string_mutf8_into(rl_j_ref s, char *buf, size_t cap)
{
    uint32_t n;
    const uint16_t *c = rl_j_string_chars(s, &n);
    uint16_t u;
    size_t full = 0, w = 0;
    bool room = cap > 0;
    for (uint32_t i = 0; i < n; i++) {
        memcpy(&u, c + i, sizeof u);
        size_t k = unit_bytes(u);
        full += k;
        if (!room || w + k + 1 > cap) {
            room = false;
            continue;
        }
        if (k == 1) {
            buf[w++] = (char)u;
        } else if (k == 2) {
            buf[w++] = (char)(0xC0 | u >> 6);
            buf[w++] = (char)(0x80 | (u & 0x3F));
        } else {
            buf[w++] = (char)(0xE0 | u >> 12);
            buf[w++] = (char)(0x80 | ((u >> 6) & 0x3F));
            buf[w++] = (char)(0x80 | (u & 0x3F));
        }
    }
    if (cap)
        buf[w] = 0;
    return full;
}

rl_j_ref rl_j_string_utf16(rl_j_env *e, const uint16_t *chars, uint32_t count)
{
    const rl_j_library *l = jobj_g.lib;
    if (count > INT32_MAX) {
        e->exc = jobj_g.oome;
        return 0;
    }
    rl_j_ref a = rl_j_array_new(e, l->array_c, (int32_t)count);
    if (!a)
        return 0;
    if (count)
        memcpy(jobj_g.base + a + RL_J_ARRAY_DATA, chars, (size_t)count * 2);
    jobj_pin(e, a);
    rl_j_ref s = rl_j_new(e, l->string);
    jobj_unpin(e, 1);
    if (!s) {
        jobj_free(a);
        return 0;
    }
    jobj_set32(s, l->string_value, a);
    if (l->string_count)
        jobj_set32(s, l->string_count, count);
    return s;
}

rl_j_ref rl_j_string_mutf8(rl_j_env *e, const char *bytes, uint32_t length)
{
    uint16_t small[128];
    uint16_t *u = length <= 128 ? small : malloc((size_t)length * 2);
    if (!u) {
        e->exc = jobj_g.oome;
        return 0;
    }
    uint32_t n = jobj_mutf8_decode(bytes, length, u);
    rl_j_ref s = rl_j_string_utf16(e, u, n);
    if (u != small)
        free(u);
    return s;
}

static bool same_chars(rl_j_ref a, const uint16_t *c, uint32_t n)
{
    uint32_t m;
    const uint16_t *d = rl_j_string_chars(a, &m);
    return m == n && (n == 0 || memcmp(c, d, (size_t)n * 2) == 0);
}

static bool intern_grow(void)
{
    uint32_t cap = jobj_g.intern_cap ? jobj_g.intern_cap * 2 : 256;
    rl_j_ref *t = calloc(cap, sizeof *t);
    if (!t)
        return false;
    for (uint32_t i = 0; i < jobj_g.intern_cap; i++) {
        rl_j_ref s = jobj_g.intern[i];
        if (!s)
            continue;
        uint32_t n;
        const uint16_t *c = rl_j_string_chars(s, &n);
        uint32_t h = (uint32_t)jobj_string_hash(c, n) & (cap - 1);
        while (t[h])
            h = (h + 1) & (cap - 1);
        t[h] = s;
    }
    free(jobj_g.intern);
    jobj_g.intern = t;
    jobj_g.intern_cap = cap;
    return true;
}

/** @brief The interned String equal to the units, or 0; *slot gets the free slot where it would go. */
static rl_j_ref intern_find(const uint16_t *c, uint32_t n, uint32_t *slot)
{
    uint32_t cap = jobj_g.intern_cap;
    uint32_t h = (uint32_t)jobj_string_hash(c, n) & (cap - 1);
    while (jobj_g.intern[h]) {
        if (same_chars(jobj_g.intern[h], c, n))
            return jobj_g.intern[h];
        h = (h + 1) & (cap - 1);
    }
    *slot = h;
    return 0;
}

static bool intern_room(rl_j_env *e)
{
    if ((jobj_g.intern_count + 1) * 2 > jobj_g.intern_cap && !intern_grow()) {
        e->exc = jobj_g.oome;
        return false;
    }
    return true;
}

rl_j_ref rl_j_string_intern(rl_j_env *e, rl_j_ref s)
{
    if (s == 0) {
        rl_j_throw_npe(e);
        return 0;
    }
    jobj_lock_take(&jobj_g.intern_lock);
    if (!intern_room(e)) {
        jobj_lock_give(&jobj_g.intern_lock);
        return 0;
    }
    uint32_t n, slot;
    const uint16_t *c = rl_j_string_chars(s, &n);
    rl_j_ref found = intern_find(c, n, &slot);
    if (!found) {
        jobj_g.intern[slot] = s;
        jobj_g.intern_count++;
        found = s;
    }
    jobj_lock_give(&jobj_g.intern_lock);
    return found;
}

rl_j_ref rl_j_string(rl_j_env *e, uint32_t id)
{
    const rl_j_program *p = jobj_g.prog;
    if (id >= p->string_count) {
        rl_j_throw_linkage(e, RL_J_NO_FIELD, "string constant index out of range");
        return 0;
    }
    rl_j_ref s = __atomic_load_n(&jobj_g.string_cache[id], __ATOMIC_ACQUIRE);
    if (s)
        return s;
    uint32_t length = p->string_lengths[id];
    uint16_t small[128];
    uint16_t *u = length <= 128 ? small : malloc((size_t)length * 2);
    if (!u) {
        e->exc = jobj_g.oome;
        return 0;
    }
    uint32_t n = jobj_mutf8_decode(p->strings[id], length, u), slot;
    jobj_lock_take(&jobj_g.intern_lock);
    s = jobj_g.intern_cap ? intern_find(u, n, &slot) : 0;
    jobj_lock_give(&jobj_g.intern_lock);
    if (!s) {
        rl_j_ref made = rl_j_string_utf16(e, u, n);
        if (made) {
            jobj_lock_take(&jobj_g.intern_lock);
            if (!intern_room(e)) {
                made = 0;
            } else {
                s = intern_find(u, n, &slot);
                if (!s) {
                    jobj_g.intern[slot] = made;
                    jobj_g.intern_count++;
                    s = made;
                }
            }
            jobj_lock_give(&jobj_g.intern_lock);
        }
    }
    if (u != small)
        free(u);
    if (s)
        __atomic_store_n(&jobj_g.string_cache[id], s, __ATOMIC_RELEASE);
    return s;
}

static void intern_del(uint32_t h)
{
    uint32_t cap = jobj_g.intern_cap;
    jobj_g.intern[h] = 0;
    jobj_g.intern_count--;
    for (uint32_t i = (h + 1) & (cap - 1); jobj_g.intern[i]; i = (i + 1) & (cap - 1)) {
        rl_j_ref s = jobj_g.intern[i];
        jobj_g.intern[i] = 0;
        uint32_t n;
        const uint16_t *c = rl_j_string_chars(s, &n);
        uint32_t j = (uint32_t)jobj_string_hash(c, n) & (cap - 1);
        while (jobj_g.intern[j])
            j = (j + 1) & (cap - 1);
        jobj_g.intern[j] = s;
    }
}

void jobj_intern_sweep(bool (*live)(rl_j_ref r))
{
    for (uint32_t i = 0; i < jobj_g.intern_cap;) {
        rl_j_ref s = jobj_g.intern[i];
        if (s && !live(s))
            intern_del(i);
        else
            i++;
    }
}
