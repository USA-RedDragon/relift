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

/** @brief Where the characters of s are, whatever the layout: the address of unit 0, the count and the width. */
typedef struct jobj_str {
    const uint8_t *at;
    uint32_t count;
    bool latin1;
} jobj_str;

static jobj_str str_view(rl_j_ref s)
{
    const rl_j_library *l = jobj_g.lib;
    jobj_str v = {NULL, 0, false};
    switch (l->string_layout) {
    case RL_J_STRING_INLINE: {
        uint32_t c = jobj_get32(s, l->string_count);
        v.count = c >> 1;
        v.latin1 = (c & 1) == 0;
        v.at = jobj_g.base + s + l->string_data;
        return v;
    }
    case RL_J_STRING_BYTES_CODER: {
        rl_j_ref a = jobj_get32(s, l->string_value);
        if (!a)
            return v;
        uint32_t bytes = jobj_get32(a, RL_J_ARRAY_LENGTH);
        v.latin1 = jobj_g.base[s + l->string_coder] == 0;
        v.count = v.latin1 ? bytes : bytes / 2;
        v.at = jobj_g.base + a + RL_J_ARRAY_DATA;
        return v;
    }
    default: {
        rl_j_ref a = jobj_get32(s, l->string_value);
        uint32_t off = l->string_offset ? jobj_get32(s, l->string_offset) : 0;
        v.count = l->string_count ? jobj_get32(s, l->string_count) : (a ? jobj_get32(a, RL_J_ARRAY_LENGTH) : 0);
        if (a)
            v.at = jobj_g.base + a + RL_J_ARRAY_DATA + (size_t)off * 2;
        return v;
    }
    }
}

static uint16_t str_unit(const jobj_str *v, uint32_t i)
{
    if (v->latin1)
        return v->at[i];
    uint16_t u;
    memcpy(&u, v->at + (size_t)i * 2, sizeof u);
    return u;
}

const uint16_t *rl_j_string_chars(rl_j_ref s, uint32_t *count)
{
    jobj_str v = str_view(s);
    *count = v.count;
    return v.latin1 ? NULL : (const uint16_t *)v.at;
}

uint32_t rl_j_string_length(rl_j_ref s) { return str_view(s).count; }

uint16_t rl_j_string_char_at(rl_j_ref s, uint32_t i)
{
    jobj_str v = str_view(s);
    return str_unit(&v, i);
}

void rl_j_string_copy(rl_j_ref s, uint32_t start, uint32_t count, uint16_t *dst)
{
    jobj_str v = str_view(s);
    if (!v.latin1) {
        if (count)
            memcpy(dst, v.at + (size_t)start * 2, (size_t)count * 2);
        return;
    }
    for (uint32_t i = 0; i < count; i++)
        dst[i] = v.at[start + i];
}

bool rl_j_string_latin1(rl_j_ref s) { return str_view(s).latin1; }

static int32_t str_hash(const jobj_str *v)
{
    uint32_t h = 0;
    for (uint32_t i = 0; i < v->count; i++)
        h = 31 * h + str_unit(v, i);
    return (int32_t)h;
}

size_t rl_j_string_mutf8_into(rl_j_ref s, char *buf, size_t cap)
{
    jobj_str v = str_view(s);
    uint32_t n = v.count;
    uint16_t u;
    size_t full = 0, w = 0;
    bool room = cap > 0;
    for (uint32_t i = 0; i < n; i++) {
        u = str_unit(&v, i);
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

static bool fits_latin1(const uint16_t *chars, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
        if (chars[i] > 0xFF)
            return false;
    return true;
}

uint64_t jobj_inline_string_bytes(uint32_t count_field)
{
    const rl_j_library *l = jobj_g.lib;
    uint64_t n = count_field >> 1;
    uint64_t chars = (count_field & 1) ? n * 2 : n;
    uint64_t end = l->string_data + chars;
    if (end < l->string->size)
        end = l->string->size;
    return (end + JOBJ_ALIGN - 1) & ~(uint64_t)(JOBJ_ALIGN - 1);
}

static rl_j_ref make_inline(rl_j_env *e, const uint16_t *chars, uint32_t count)
{
    const rl_j_library *l = jobj_g.lib;
    if (count > INT32_MAX / 2) {
        jobj_throw_oome(e);
        return 0;
    }
    bool latin1 = fits_latin1(chars, count);
    uint32_t field = count << 1 | (latin1 ? 0u : 1u);
    if (!rl_j_class_ready(l->string)) {
        rl_j_class_init(e, l->string);
        if (e->exc)
            return 0;
    }
    rl_j_ref s = jobj_alloc(e, l->string, jobj_inline_string_bytes(field));
    if (!s)
        return 0;
    jobj_set32(s, l->string_count, field);
    uint8_t *d = jobj_g.base + s + l->string_data;
    if (latin1) {
        for (uint32_t i = 0; i < count; i++)
            d[i] = (uint8_t)chars[i];
    } else if (count) {
        memcpy(d, chars, (size_t)count * 2);
    }
    return s;
}

static rl_j_ref make_coder(rl_j_env *e, const uint16_t *chars, uint32_t count)
{
    const rl_j_library *l = jobj_g.lib;
    bool latin1 = fits_latin1(chars, count);
    uint64_t bytes = latin1 ? count : (uint64_t)count * 2;
    if (bytes > INT32_MAX) {
        jobj_throw_oome(e);
        return 0;
    }
    rl_j_ref a = rl_j_array_new(e, l->array_b, (int32_t)bytes);
    if (!a)
        return 0;
    uint8_t *d = jobj_g.base + a + RL_J_ARRAY_DATA;
    if (latin1) {
        for (uint32_t i = 0; i < count; i++)
            d[i] = (uint8_t)chars[i];
    } else if (count) {
        memcpy(d, chars, (size_t)count * 2);
    }
    jobj_pin(e, a);
    rl_j_ref s = rl_j_new(e, l->string);
    jobj_unpin(e, 1);
    if (!s) {
        jobj_free(a);
        return 0;
    }
    jobj_set32(s, l->string_value, a);
    jobj_g.base[s + l->string_coder] = latin1 ? 0 : 1;
    return s;
}

rl_j_ref rl_j_string_utf16(rl_j_env *e, const uint16_t *chars, uint32_t count)
{
    const rl_j_library *l = jobj_g.lib;
    if (l->string_layout == RL_J_STRING_INLINE)
        return make_inline(e, chars, count);
    if (l->string_layout == RL_J_STRING_BYTES_CODER)
        return make_coder(e, chars, count);
    if (count > INT32_MAX) {
        jobj_throw_oome(e);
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
        jobj_throw_oome(e);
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
    jobj_str v = str_view(a);
    if (v.count != n)
        return false;
    if (!v.latin1)
        return n == 0 || memcmp(c, v.at, (size_t)n * 2) == 0;
    for (uint32_t i = 0; i < n; i++)
        if (c[i] != v.at[i])
            return false;
    return true;
}

static bool same_string(rl_j_ref a, rl_j_ref b)
{
    jobj_str x = str_view(a), y = str_view(b);
    if (x.count != y.count)
        return false;
    for (uint32_t i = 0; i < x.count; i++)
        if (str_unit(&x, i) != str_unit(&y, i))
            return false;
    return true;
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
        jobj_str v = str_view(s);
        uint32_t h = (uint32_t)str_hash(&v) & (cap - 1);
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
        jobj_throw_oome(e);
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
    jobj_str v = str_view(s);
    uint32_t cap = jobj_g.intern_cap, slot = (uint32_t)str_hash(&v) & (cap - 1);
    rl_j_ref found = 0;
    while (jobj_g.intern[slot]) {
        if (same_string(jobj_g.intern[slot], s)) {
            found = jobj_g.intern[slot];
            break;
        }
        slot = (slot + 1) & (cap - 1);
    }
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
        jobj_throw_oome(e);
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
        jobj_str v = str_view(s);
        uint32_t j = (uint32_t)str_hash(&v) & (cap - 1);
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