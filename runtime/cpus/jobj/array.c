/**
 * @file array.c
 * @brief Arrays: creation (one and many dimensions), checked reference stores, System.arraycopy and
 * fill-array-data.
 */
#include "jobj_int.h"

#include <string.h>

rl_j_ref rl_j_array_new(rl_j_env *e, const rl_j_class *cls, int32_t length)
{
    if (length < 0) {
        jobj_throw_fmt(e, jobj_g.lib->negative_size, "%d", (int)length);
        return 0;
    }
    uint64_t bytes = jobj_array_bytes(cls, (uint64_t)length);
    if (bytes > jobj_g.limit) {
        e->exc = jobj_g.oome;
        return 0;
    }
    rl_j_ref a = jobj_alloc(e, cls, bytes);
    if (a)
        jobj_set32(a, RL_J_ARRAY_LENGTH, (uint32_t)length);
    return a;
}

static rl_j_ref multi(rl_j_env *e, const rl_j_class *cls, uint32_t dims, const int32_t *lengths)
{
    rl_j_ref a = rl_j_array_new(e, cls, lengths[0]);
    if (!a || dims == 1)
        return a;
    jobj_pin(e, a);
    for (int32_t i = 0; i < lengths[0]; i++) {
        rl_j_ref sub = multi(e, cls->element, dims - 1, lengths + 1);
        if (!sub) {
            jobj_unpin(e, 1);
            return 0;
        }
        jobj_set32(a, RL_J_ARRAY_DATA + (uint32_t)i * 4, sub);
    }
    jobj_unpin(e, 1);
    return a;
}

rl_j_ref rl_j_array_new_multi(rl_j_env *e, const rl_j_class *cls, uint32_t dims, const int32_t *lengths)
{
    const rl_j_class *c = cls;
    for (uint32_t d = 0; d < dims; d++) {
        if (!c || !(c->flags & RL_J_CLASS_ARRAY)) {
            rl_j_throw_linkage(e, RL_J_INCOMPATIBLE_CLASS_CHANGE, cls->name);
            return 0;
        }
        c = c->element;
    }
    for (uint32_t d = 0; d < dims; d++)
        if (lengths[d] < 0) {
            jobj_throw_fmt(e, jobj_g.lib->negative_size, "%d", (int)lengths[d]);
            return 0;
        }
    if (dims == 0) {
        rl_j_throw_linkage(e, RL_J_INCOMPATIBLE_CLASS_CHANGE, cls->name);
        return 0;
    }
    return multi(e, cls, dims, lengths);
}

static void store_error(rl_j_env *e, rl_j_ref v, const rl_j_class *arr)
{
    char a[256], b[256];
    jobj_dotted_name(rl_j_class_of(v), a, sizeof a);
    jobj_dotted_name(arr, b, sizeof b);
    jobj_throw_fmt(e, jobj_g.lib->array_store, "%s cannot be stored in an array of type %s", a, b);
}

void rl_j_astore_ref(rl_j_env *e, rl_j_ref a, int32_t i, rl_j_ref v)
{
    uint8_t *p = rl_j_element(e, a, i, 4);
    if (!p)
        return;
    const rl_j_class *ac = rl_j_class_of(a);
    if (v && !jobj_assignable(rl_j_class_of(v), ac->element)) {
        store_error(e, v, ac);
        return;
    }
    memcpy(p, &v, sizeof v);
}

static bool primitive_array(const rl_j_class *c) { return (c->element->flags & RL_J_CLASS_PRIMITIVE) != 0; }

void rl_j_arraycopy(rl_j_env *e, rl_j_ref src, int32_t src_pos, rl_j_ref dst, int32_t dst_pos, int32_t length)
{
    if (src == 0 || dst == 0) {
        rl_j_throw_npe(e);
        return;
    }
    const rl_j_class *sc = rl_j_class_of(src), *dc = rl_j_class_of(dst);
    char a[256], b[256];
    if (!(sc->flags & RL_J_CLASS_ARRAY) || !(dc->flags & RL_J_CLASS_ARRAY)) {
        jobj_dotted_name(sc->flags & RL_J_CLASS_ARRAY ? dc : sc, a, sizeof a);
        jobj_throw_fmt(e, jobj_g.lib->array_store, "%s is not an array", a);
        return;
    }
    if (primitive_array(sc) != primitive_array(dc) || (primitive_array(sc) && sc->element != dc->element)) {
        jobj_dotted_name(sc, a, sizeof a);
        jobj_dotted_name(dc, b, sizeof b);
        jobj_throw_fmt(e, jobj_g.lib->array_store, "%s and %s are incompatible array types", a, b);
        return;
    }
    int64_t sn = (int32_t)jobj_get32(src, RL_J_ARRAY_LENGTH), dn = (int32_t)jobj_get32(dst, RL_J_ARRAY_LENGTH);
    if (src_pos < 0 || dst_pos < 0 || length < 0 || (int64_t)src_pos + length > sn ||
        (int64_t)dst_pos + length > dn) {
        jobj_throw_fmt(e, jobj_g.lib->array_index,
                       "src.length=%lld srcPos=%d dst.length=%lld dstPos=%d length=%d", (long long)sn, (int)src_pos,
                       (long long)dn, (int)dst_pos, (int)length);
        return;
    }
    if (length == 0)
        return;
    uint32_t es = sc->element_size;
    uint8_t *s = jobj_g.base + src + RL_J_ARRAY_DATA + (uint64_t)src_pos * es;
    uint8_t *d = jobj_g.base + dst + RL_J_ARRAY_DATA + (uint64_t)dst_pos * es;
    if (primitive_array(sc) || jobj_assignable(sc, dc)) {
        memmove(d, s, (size_t)length * es);
        return;
    }
    for (int32_t k = 0; k < length; k++) {
        rl_j_ref v;
        memcpy(&v, s + (size_t)k * 4, sizeof v);
        if (v && !jobj_assignable(rl_j_class_of(v), dc->element)) {
            store_error(e, v, dc);
            return;
        }
        memcpy(d + (size_t)k * 4, &v, sizeof v);
    }
}

void rl_j_array_fill(rl_j_env *e, rl_j_ref a, const void *data, uint32_t size, uint32_t count)
{
    int32_t n = rl_j_array_length(e, a);
    if (e->exc)
        return;
    if (count > (uint32_t)n) {
        rl_j_throw_index(e, (int32_t)count - 1, n);
        return;
    }
    const rl_j_class *c = rl_j_class_of(a);
    if (size != c->element_size) {
        char name[256];
        jobj_dotted_name(c, name, sizeof name);
        jobj_throw_fmt(e, jobj_g.lib->array_store, "fill data of %u-byte elements into %s", size, name);
        return;
    }
    if (count)
        memcpy(jobj_g.base + a + RL_J_ARRAY_DATA, data, (size_t)count * size);
}
