/**
 * @file class.c
 * @brief Classes and objects: initialization (JLS 12.4.2), instantiation, type checks, virtual and interface
 * dispatch, java.lang.Class mirrors, Class.forName and newInstance, identity hashes and clone.
 */
#include "jobj_int.h"

#include <stdlib.h>
#include <string.h>

void jobj_dotted_name(const rl_j_class *cls, char *buf, size_t cap)
{
    if (!cap)
        return;
    size_t i = 0;
    for (const char *s = cls->name; *s && i + 1 < cap; s++, i++)
        buf[i] = *s == '/' ? '.' : *s;
    buf[i] = 0;
}

bool jobj_is_error(const rl_j_class *cls)
{
    if (!jobj_g.error)
        return false;
    for (const rl_j_class *c = cls; c; c = c->super)
        if (c == jobj_g.error)
            return true;
    return false;
}

static bool implements(const rl_j_class *s, const rl_j_class *iface)
{
    for (uint32_t i = 0; i < s->interface_count; i++)
        if (s->interfaces[i] == iface)
            return true;
    return false;
}

bool jobj_assignable(const rl_j_class *s, const rl_j_class *t)
{
    if (s == t || t == jobj_g.lib->object)
        return true;
    if (s->flags & RL_J_CLASS_PRIMITIVE || t->flags & RL_J_CLASS_PRIMITIVE)
        return false;
    if (s->flags & RL_J_CLASS_ARRAY) {
        if (t->flags & RL_J_CLASS_INTERFACE)
            return t == jobj_g.cloneable || t == jobj_g.serializable;
        if (!(t->flags & RL_J_CLASS_ARRAY))
            return false;
        const rl_j_class *se = s->element, *te = t->element;
        if (se->flags & RL_J_CLASS_PRIMITIVE || te->flags & RL_J_CLASS_PRIMITIVE)
            return se == te;
        return jobj_assignable(se, te);
    }
    if (t->flags & RL_J_CLASS_ARRAY)
        return false;
    if (t->flags & RL_J_CLASS_INTERFACE)
        return implements(s, t);
    for (const rl_j_class *c = s->super; c; c = c->super)
        if (c == t)
            return true;
    return false;
}

static void set_state(rl_j_class_state *st, uint32_t v) { __atomic_store_n(&st->init, v, __ATOMIC_RELEASE); }

void rl_j_class_init(rl_j_env *e, const rl_j_class *cls)
{
    rl_j_class_state *st = cls->state;
    char name[256];
    switch (__atomic_load_n(&st->init, __ATOMIC_ACQUIRE)) {
    case JOBJ_INIT_DONE:
        return;
    case JOBJ_INIT_RUNNING:
        return;
    case JOBJ_INIT_FAILED:
        jobj_dotted_name(cls, name, sizeof name);
        jobj_throw_fmt(e, jobj_g.lib->no_class_def_found, "Could not initialize class %s", name);
        return;
    default:
        break;
    }
    st->init_thread = e;
    set_state(st, JOBJ_INIT_RUNNING);
    if (!(cls->flags & RL_J_CLASS_INTERFACE) && cls->super && !rl_j_class_ready(cls->super)) {
        rl_j_class_init(e, cls->super);
        if (e->exc) {
            st->init_thread = NULL;
            set_state(st, JOBJ_INIT_FAILED);
            return;
        }
    }
    if (cls->clinit) {
        cls->clinit(e);
        if (e->exc) {
            rl_j_ref cause = rl_j_exception_take(e);
            st->init_thread = NULL;
            set_state(st, JOBJ_INIT_FAILED);
            if (jobj_is_error(rl_j_class_of(cause))) {
                e->exc = cause;
                return;
            }
            rl_j_throw_new(e, jobj_g.lib->exception_in_initializer, NULL);
            if (e->exc && rl_j_class_of(e->exc) == jobj_g.lib->exception_in_initializer)
                jobj_map_put(&jobj_g.causes, e->exc, cause);
            return;
        }
    }
    st->init_thread = NULL;
    set_state(st, JOBJ_INIT_DONE);
}

rl_j_ref jobj_init_cause(rl_j_ref eiie)
{
    uint64_t v;
    return jobj_map_get(&jobj_g.causes, eiie, &v) ? (rl_j_ref)v : 0;
}

rl_j_ref rl_j_new(rl_j_env *e, const rl_j_class *cls)
{
    if (cls->flags & (RL_J_CLASS_INTERFACE | RL_J_CLASS_ABSTRACT | RL_J_CLASS_ARRAY | RL_J_CLASS_PRIMITIVE)) {
        char name[256];
        jobj_dotted_name(cls, name, sizeof name);
        jobj_throw_fmt(e, jobj_g.lib->instantiation, "%s", name);
        return 0;
    }
    if (!rl_j_class_ready(cls)) {
        rl_j_class_init(e, cls);
        if (e->exc)
            return 0;
    }
    return jobj_alloc(e, cls, cls->size);
}

bool rl_j_instanceof(rl_j_ref r, const rl_j_class *cls) { return r != 0 && jobj_assignable(rl_j_class_of(r), cls); }

void rl_j_checkcast(rl_j_env *e, rl_j_ref r, const rl_j_class *cls)
{
    if (r == 0 || jobj_assignable(rl_j_class_of(r), cls))
        return;
    char a[256], b[256];
    jobj_dotted_name(rl_j_class_of(r), a, sizeof a);
    jobj_dotted_name(cls, b, sizeof b);
    jobj_throw_fmt(e, jobj_g.lib->class_cast, "%s cannot be cast to %s", a, b);
}

static rl_j_code abstract_call(rl_j_env *e, const rl_j_class *c, uint32_t slot)
{
    char name[256];
    jobj_dotted_name(c, name, sizeof name);
    jobj_throw_fmt(e, jobj_g.lib->abstract_method, "%s slot %u", name, slot);
    return NULL;
}

rl_j_code rl_j_vcall_target(rl_j_env *e, rl_j_ref r, uint32_t slot)
{
    if (r == 0) {
        rl_j_throw_npe(e);
        return NULL;
    }
    const rl_j_class *c = rl_j_class_of(r);
    if (slot >= c->vtable_count || !c->vtable[slot])
        return abstract_call(e, c, slot);
    return c->vtable[slot];
}

rl_j_code rl_j_icall_target(rl_j_env *e, rl_j_ref r, const rl_j_class *iface, uint32_t slot)
{
    if (r == 0) {
        rl_j_throw_npe(e);
        return NULL;
    }
    const rl_j_class *c = rl_j_class_of(r);
    for (uint32_t i = 0; i < c->interface_count; i++) {
        if (c->interfaces[i] != iface)
            continue;
        const rl_j_code *slots = c->itables ? c->itables[i].slots : NULL;
        if (!slots || !slots[slot])
            return abstract_call(e, c, slot);
        return slots[slot];
    }
    char a[256], b[256];
    jobj_dotted_name(c, a, sizeof a);
    jobj_dotted_name(iface, b, sizeof b);
    jobj_throw_fmt(e, jobj_g.lib->incompatible_class_change, "Class %s does not implement the interface %s", a, b);
    return NULL;
}

rl_j_ref rl_j_class_object(rl_j_env *e, const rl_j_class *cls)
{
    rl_j_class_state *st = cls->state;
    if (st->mirror)
        return st->mirror;
    rl_j_ref m = jobj_alloc(e, jobj_g.lib->klass, jobj_g.lib->klass->size);
    if (!m)
        return 0;
    if (!jobj_map_put(&jobj_g.mirrors, m, cls->id)) {
        jobj_free(m);
        e->exc = jobj_g.oome;
        return 0;
    }
    st->mirror = m;
    return m;
}

const rl_j_class *rl_j_class_from_object(rl_j_ref mirror)
{
    uint64_t id;
    return mirror && jobj_map_get(&jobj_g.mirrors, mirror, &id) ? rl_j_class_at((uint32_t)id) : NULL;
}

const rl_j_class *rl_j_class_for_name(rl_j_env *e, rl_j_ref name)
{
    if (name == 0) {
        rl_j_throw_npe(e);
        return NULL;
    }
    size_t len = rl_j_string_mutf8_into(name, NULL, 0);
    char *buf = malloc(len + 1);
    if (!buf) {
        e->exc = jobj_g.oome;
        return NULL;
    }
    rl_j_string_mutf8_into(name, buf, len + 1);
    bool slash = memchr(buf, '/', len) != NULL, dot = memchr(buf, '.', len) != NULL;
    const rl_j_class *c = NULL;
    if (!(slash && dot)) {
        for (size_t i = 0; i < len; i++)
            if (buf[i] == '.')
                buf[i] = '/';
        c = jobj_find_class(buf, len);
    }
    if (c && c->flags & RL_J_CLASS_PRIMITIVE)
        c = NULL;
    if (!c) {
        rl_j_string_mutf8_into(name, buf, len + 1);
        jobj_throw_fmt(e, jobj_g.lib->class_not_found, "%s", buf);
        free(buf);
        return NULL;
    }
    free(buf);
    if (!rl_j_class_ready(c)) {
        rl_j_class_init(e, c);
        if (e->exc)
            return NULL;
    }
    return c;
}

rl_j_ref rl_j_new_instance(rl_j_env *e, const rl_j_class *cls)
{
    char name[256];
    jobj_dotted_name(cls, name, sizeof name);
    const rl_j_class *inst = jobj_g.instantiation_exc ? jobj_g.instantiation_exc : jobj_g.lib->instantiation;
    if (cls->flags & (RL_J_CLASS_INTERFACE | RL_J_CLASS_ABSTRACT | RL_J_CLASS_ARRAY | RL_J_CLASS_PRIMITIVE) ||
        !cls->init0) {
        jobj_throw_fmt(e, inst, "%s", name);
        return 0;
    }
    rl_j_ref r = rl_j_new(e, cls);
    if (!r)
        return 0;
    cls->init0(e, r);
    return e->exc ? 0 : r;
}

int32_t rl_j_identity_hash(rl_j_ref r)
{
    if (r == 0)
        return 0;
    uint32_t lw = jobj_get32(r, 4);
    if ((lw & JOBJ_LW_SHAPE_MASK) == JOBJ_LW_NEUTRAL && lw & JOBJ_LW_HASHED)
        return (int32_t)(lw >> JOBJ_LW_HASH_SHIFT);
    uint32_t h;
    do {
        uint32_t x = jobj_g.hash_state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        jobj_g.hash_state = x;
        h = x >> JOBJ_LW_HASH_SHIFT;
    } while (h == 0);
    jobj_set32(r, 4, h << JOBJ_LW_HASH_SHIFT | JOBJ_LW_HASHED | JOBJ_LW_NEUTRAL);
    return (int32_t)h;
}

rl_j_ref rl_j_clone(rl_j_env *e, rl_j_ref r)
{
    if (r == 0) {
        rl_j_throw_npe(e);
        return 0;
    }
    const rl_j_class *c = rl_j_class_of(r);
    if (!(c->flags & RL_J_CLASS_ARRAY) && !(jobj_g.cloneable && jobj_assignable(c, jobj_g.cloneable))) {
        char name[256];
        jobj_dotted_name(c, name, sizeof name);
        if (jobj_g.clone_not_supported)
            jobj_throw_fmt(e, jobj_g.clone_not_supported, "%s", name);
        else
            rl_j_throw_linkage(e, RL_J_NO_CLASS, "java/lang/CloneNotSupportedException");
        return 0;
    }
    uint32_t size = jobj_object_size(r);
    rl_j_ref n = jobj_alloc(e, c, size);
    if (!n)
        return 0;
    memcpy(jobj_g.base + n + RL_J_HEADER, jobj_g.base + r + RL_J_HEADER, size - RL_J_HEADER);
    return n;
}
