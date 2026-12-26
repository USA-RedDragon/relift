/**
 * @file natives.c
 * @brief The native methods of the class libraries that run on runtime/cpus/jvm, one function per row of cpus/jvm/natives.tsv
 * (natives_gen.h declares them), each with the lifted signature over its frame: the arguments in a[0], a[1] and on,
 * a long or double as two words with the low half first, the result in c->res.
 */
#include "jvm.h"
#include "natives_gen.h"

#include <relift/finish.h>

#include <stdio.h>
#include <stdlib.h>

static uint64_t arg64(const uint32_t *a, int i) { return (uint64_t)a[i] | (uint64_t)a[i + 1] << 32; }

static float u2f(uint32_t u)
{
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static uint32_t f2u(float f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static double u2d(uint64_t u)
{
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

static uint64_t d2u(double d)
{
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

RL_LIFTED(rljn_Class_forName)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    const rl_j_class *k = rl_j_class_for_name(e, a[0]);
    c->res = k ? rl_j_class_object(e, k) : 0;
    return RL_OK;
}

RL_LIFTED(rljn_Class_getName)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_jvm_class_name(e, rl_j_class_from_object(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_Class_getPrimitiveClass)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = 0;
    if (a[0] == 0) {
        rl_j_throw_npe(e);
        return RL_OK;
    }
    char name[16];
    if (rl_j_string_mutf8_into(a[0], name, sizeof name) >= sizeof name) {
        rl_j_throw_linkage(e, RL_J_NO_CLASS, "primitive class");
        return RL_OK;
    }
    const rl_j_class *k = rl_jvm_primitive_class(name);
    if (!k) {
        rl_j_throw_linkage(e, RL_J_NO_CLASS, name);
        return RL_OK;
    }
    c->res = rl_j_class_object(e, k);
    return RL_OK;
}

RL_LIFTED(rljn_Class_isArray)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (rl_j_class_from_object(a[0])->flags & RL_J_CLASS_ARRAY) != 0;
    return RL_OK;
}

RL_LIFTED(rljn_Class_isInstance)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_instanceof(a[1], rl_j_class_from_object(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_Class_isInterface)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (rl_j_class_from_object(a[0])->flags & RL_J_CLASS_INTERFACE) != 0;
    return RL_OK;
}

RL_LIFTED(rljn_Class_isPrimitive)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (rl_j_class_from_object(a[0])->flags & RL_J_CLASS_PRIMITIVE) != 0;
    return RL_OK;
}

RL_LIFTED(rljn_Class_newInstance)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_new_instance(e, rl_j_class_from_object(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_Double_doubleToLongBits)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = isnan(u2d(arg64(a, 0))) ? UINT64_C(0x7ff8000000000000) : arg64(a, 0);
    return RL_OK;
}

RL_LIFTED(rljn_Double_longBitsToDouble)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = arg64(a, 0);
    return RL_OK;
}

RL_LIFTED(rljn_Double_toString)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_jvm_double_string(e, u2d(arg64(a, 0)));
    return RL_OK;
}

RL_LIFTED(rljn_Float_floatToIntBits)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = isnan(u2f(a[0])) ? 0x7fc00000u : a[0];
    return RL_OK;
}

RL_LIFTED(rljn_Float_intBitsToFloat)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = a[0];
    return RL_OK;
}

RL_LIFTED(rljn_Float_toString)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_jvm_float_string(e, u2f(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_Math_ceil)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(ceil(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_Math_cos)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(cos(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_Math_floor)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(floor(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_Math_max_DD)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(rl_jvm_dmax(u2d(arg64(a, 0)), u2d(arg64(a, 2))));
    return RL_OK;
}

RL_LIFTED(rljn_Math_max_FF)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = f2u(rl_jvm_fmax(u2f(a[0]), u2f(a[1])));
    return RL_OK;
}

RL_LIFTED(rljn_Math_min_DD)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(rl_jvm_dmin(u2d(arg64(a, 0)), u2d(arg64(a, 2))));
    return RL_OK;
}

RL_LIFTED(rljn_Math_min_FF)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = f2u(rl_jvm_fmin(u2f(a[0]), u2f(a[1])));
    return RL_OK;
}

RL_LIFTED(rljn_Math_sin)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(sin(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_Math_sqrt)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(sqrt(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_Math_tan)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(tan(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_Object_clone)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_clone(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Object_getClass)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_class_object(e, rl_j_class_of(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_Object_hashCode)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (uint32_t)rl_j_identity_hash(a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Object_notify)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_monitor_notify(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Object_notifyAll)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_monitor_notify_all(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Object_wait_J)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_monitor_wait(e, a[0], (int64_t)arg64(a, 1), 0);
    return RL_OK;
}

RL_LIFTED(rljn_Object_wait_JI)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_monitor_wait(e, a[0], (int64_t)arg64(a, 1), (int32_t)a[3]);
    return RL_OK;
}

RL_LIFTED(rljn_Runtime_freeMemory)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_heap_free();
    return RL_OK;
}

RL_LIFTED(rljn_Runtime_gc)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_gc(e);
    return RL_OK;
}

RL_LIFTED(rljn_Runtime_totalMemory)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_heap_total();
    return RL_OK;
}

RL_LIFTED(rljn_String_intern)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_string_intern(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_System_arraycopy)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_arraycopy(e, a[0], (int32_t)a[1], a[2], (int32_t)a[3], (int32_t)a[4]);
    return RL_OK;
}

RL_LIFTED(rljn_System_currentTimeMillis)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_time_ms();
    return RL_OK;
}

RL_LIFTED(rljn_System_exit)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    fflush(stdout);
    fflush(stderr);
    rl_finish_exit(a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_System_identityHashCode)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (uint32_t)rl_j_identity_hash(a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_System_write)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_jvm_write(e, (int32_t)a[0], a[1], (int32_t)a[2], (int32_t)a[3]);
    return RL_OK;
}

RL_LIFTED(rljn_Thread_activeCount)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (uint32_t)rl_j_thread_count();
    return RL_OK;
}

RL_LIFTED(rljn_Thread_currentThread)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = e->thread;
    return RL_OK;
}

RL_LIFTED(rljn_Thread_interrupt)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_interrupt(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Thread_isAlive)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_thread_alive(a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Thread_join)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_join(e, a[0], 0);
    return RL_OK;
}

RL_LIFTED(rljn_Thread_setPriority0)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_set_priority(e, a[0], (int32_t)a[1]);
    return RL_OK;
}

RL_LIFTED(rljn_Thread_sleep)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_sleep(e, (int64_t)arg64(a, 0), 0);
    return RL_OK;
}

RL_LIFTED(rljn_Thread_start)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_start(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Thread_yield)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_yield(e);
    return RL_OK;
}

RL_LIFTED(rljn_Array_length)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (uint32_t)rl_j_array_length(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_Array_multiNewArray)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = 0;
    const rl_j_class *k = rl_j_class_from_object(a[0]);
    int32_t n = rl_j_array_length(e, a[1]);
    if (e->exc)
        return RL_OK;
    if (n <= 0 || n > 255) {
        rl_j_throw_new(e, rl_jvm_g.img->prog->lib->incompatible_class_change, NULL);
        return RL_OK;
    }
    int32_t lengths[255];
    memcpy(lengths, rl_j_obj(a[1]) + RL_J_ARRAY_DATA, (size_t)n * sizeof lengths[0]);
    size_t kn = strlen(k->name);
    bool plain = !(k->flags & (RL_J_CLASS_PRIMITIVE | RL_J_CLASS_ARRAY));
    char *name = malloc((size_t)n + kn + 3);
    if (!name) {
        rl_j_throw_new(e, rl_jvm_g.img->prog->lib->out_of_memory, NULL);
        return RL_OK;
    }
    memset(name, '[', (size_t)n);
    snprintf(name + n, kn + 3, plain ? "L%s;" : "%s", k->name);
    const rl_j_class *arr = rl_jvm_find_class(name);
    if (!arr) {
        rl_j_throw_linkage(e, RL_J_NO_CLASS, name);
        free(name);
        return RL_OK;
    }
    free(name);
    c->res = n == 1 ? rl_j_array_new(e, arr, lengths[0]) : rl_j_array_new_multi(e, arr, (uint32_t)n, lengths);
    return RL_OK;
}

RL_LIFTED(rljn_MIDlet_attribute)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    const char *const *p = rl_jvm_properties;
    uint32_t i = 0;
    while (p && p[i] && i < a[0])
        i++;
    c->res = p && p[i] ? rl_j_string_mutf8(e, p[i], (uint32_t)strlen(p[i])) : 0;
    return RL_OK;
}
