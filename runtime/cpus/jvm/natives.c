/**
 * @file natives.c
 * @brief The native methods of the Java ME class library (guests/java/guest/src/natives.rs lists them by
 * pkg/Cls.name(desc)), each a function with the lifted signature over its frame: the arguments in a[0], a[1] and on,
 * a long or double as two words with the low half first, the result in c->res.
 */
#include "jvm.h"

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
RL_LIFTED(rljn_java_2flang_2fClass_2eforName_28Ljava_2flang_2fString_3b_29Ljava_2flang_2fClass_3b);
RL_LIFTED(rljn_java_2flang_2fClass_2egetName_28_29Ljava_2flang_2fString_3b);
RL_LIFTED(rljn_java_2flang_2fClass_2eisArray_28_29Z);
RL_LIFTED(rljn_java_2flang_2fClass_2eisInstance_28Ljava_2flang_2fObject_3b_29Z);
RL_LIFTED(rljn_java_2flang_2fClass_2eisInterface_28_29Z);
RL_LIFTED(rljn_java_2flang_2fClass_2enewInstance_28_29Ljava_2flang_2fObject_3b);
RL_LIFTED(rljn_java_2flang_2fDouble_2edoubleToLongBits_28D_29J);
RL_LIFTED(rljn_java_2flang_2fDouble_2elongBitsToDouble_28J_29D);
RL_LIFTED(rljn_java_2flang_2fDouble_2etoString_28D_29Ljava_2flang_2fString_3b);
RL_LIFTED(rljn_java_2flang_2fFloat_2efloatToIntBits_28F_29I);
RL_LIFTED(rljn_java_2flang_2fFloat_2eintBitsToFloat_28I_29F);
RL_LIFTED(rljn_java_2flang_2fFloat_2etoString_28F_29Ljava_2flang_2fString_3b);
RL_LIFTED(rljn_java_2flang_2fMath_2eceil_28D_29D);
RL_LIFTED(rljn_java_2flang_2fMath_2ecos_28D_29D);
RL_LIFTED(rljn_java_2flang_2fMath_2efloor_28D_29D);
RL_LIFTED(rljn_java_2flang_2fMath_2emax_28DD_29D);
RL_LIFTED(rljn_java_2flang_2fMath_2emax_28FF_29F);
RL_LIFTED(rljn_java_2flang_2fMath_2emin_28DD_29D);
RL_LIFTED(rljn_java_2flang_2fMath_2emin_28FF_29F);
RL_LIFTED(rljn_java_2flang_2fMath_2esin_28D_29D);
RL_LIFTED(rljn_java_2flang_2fMath_2esqrt_28D_29D);
RL_LIFTED(rljn_java_2flang_2fMath_2etan_28D_29D);
RL_LIFTED(rljn_java_2flang_2fObject_2eclone_28_29Ljava_2flang_2fObject_3b);
RL_LIFTED(rljn_java_2flang_2fObject_2egetClass_28_29Ljava_2flang_2fClass_3b);
RL_LIFTED(rljn_java_2flang_2fObject_2ehashCode_28_29I);
RL_LIFTED(rljn_java_2flang_2fObject_2enotify_28_29V);
RL_LIFTED(rljn_java_2flang_2fObject_2enotifyAll_28_29V);
RL_LIFTED(rljn_java_2flang_2fObject_2ewait_28J_29V);
RL_LIFTED(rljn_java_2flang_2fRuntime_2efreeMemory_28_29J);
RL_LIFTED(rljn_java_2flang_2fRuntime_2egc_28_29V);
RL_LIFTED(rljn_java_2flang_2fRuntime_2etotalMemory_28_29J);
RL_LIFTED(rljn_java_2flang_2fString_2eintern_28_29Ljava_2flang_2fString_3b);
RL_LIFTED(rljn_java_2flang_2fSystem_2earraycopy_28Ljava_2flang_2fObject_3bILjava_2flang_2fObject_3bII_29V);
RL_LIFTED(rljn_java_2flang_2fSystem_2ecurrentTimeMillis_28_29J);
RL_LIFTED(rljn_java_2flang_2fSystem_2eexit_28I_29V);
RL_LIFTED(rljn_java_2flang_2fSystem_2eidentityHashCode_28Ljava_2flang_2fObject_3b_29I);
RL_LIFTED(rljn_java_2flang_2fSystem_2ewrite_28I_5bBII_29V);
RL_LIFTED(rljn_java_2flang_2fThread_2eactiveCount_28_29I);
RL_LIFTED(rljn_java_2flang_2fThread_2ecurrentThread_28_29Ljava_2flang_2fThread_3b);
RL_LIFTED(rljn_java_2flang_2fThread_2eisAlive_28_29Z);
RL_LIFTED(rljn_java_2flang_2fThread_2ejoin_28_29V);
RL_LIFTED(rljn_java_2flang_2fThread_2esleep_28J_29V);
RL_LIFTED(rljn_java_2flang_2fThread_2estart_28_29V);
RL_LIFTED(rljn_java_2flang_2fThread_2eyield_28_29V);

RL_LIFTED(rljn_java_2flang_2fClass_2eforName_28Ljava_2flang_2fString_3b_29Ljava_2flang_2fClass_3b)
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

RL_LIFTED(rljn_java_2flang_2fClass_2egetName_28_29Ljava_2flang_2fString_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_jvm_class_name(e, rl_j_class_from_object(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fClass_2eisArray_28_29Z)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (rl_j_class_from_object(a[0])->flags & RL_J_CLASS_ARRAY) != 0;
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fClass_2eisInstance_28Ljava_2flang_2fObject_3b_29Z)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_instanceof(a[1], rl_j_class_from_object(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fClass_2eisInterface_28_29Z)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (rl_j_class_from_object(a[0])->flags & RL_J_CLASS_INTERFACE) != 0;
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fClass_2enewInstance_28_29Ljava_2flang_2fObject_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_new_instance(e, rl_j_class_from_object(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fDouble_2edoubleToLongBits_28D_29J)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = isnan(u2d(arg64(a, 0))) ? UINT64_C(0x7ff8000000000000) : arg64(a, 0);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fDouble_2elongBitsToDouble_28J_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = arg64(a, 0);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fDouble_2etoString_28D_29Ljava_2flang_2fString_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_jvm_double_string(e, u2d(arg64(a, 0)));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fFloat_2efloatToIntBits_28F_29I)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = isnan(u2f(a[0])) ? 0x7fc00000u : a[0];
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fFloat_2eintBitsToFloat_28I_29F)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = a[0];
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fFloat_2etoString_28F_29Ljava_2flang_2fString_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_jvm_float_string(e, u2f(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2eceil_28D_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(ceil(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2ecos_28D_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(cos(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2efloor_28D_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(floor(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2emax_28DD_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(rl_jvm_dmax(u2d(arg64(a, 0)), u2d(arg64(a, 2))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2emax_28FF_29F)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = f2u(rl_jvm_fmax(u2f(a[0]), u2f(a[1])));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2emin_28DD_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(rl_jvm_dmin(u2d(arg64(a, 0)), u2d(arg64(a, 2))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2emin_28FF_29F)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = f2u(rl_jvm_fmin(u2f(a[0]), u2f(a[1])));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2esin_28D_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(sin(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2esqrt_28D_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(sqrt(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fMath_2etan_28D_29D)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = d2u(tan(u2d(arg64(a, 0))));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fObject_2eclone_28_29Ljava_2flang_2fObject_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_clone(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fObject_2egetClass_28_29Ljava_2flang_2fClass_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_class_object(e, rl_j_class_of(a[0]));
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fObject_2ehashCode_28_29I)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (uint32_t)rl_j_identity_hash(a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fObject_2enotify_28_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_monitor_notify(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fObject_2enotifyAll_28_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_monitor_notify_all(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fObject_2ewait_28J_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_monitor_wait(e, a[0], (int64_t)arg64(a, 1), 0);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fRuntime_2efreeMemory_28_29J)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_heap_free();
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fRuntime_2egc_28_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_gc(e);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fRuntime_2etotalMemory_28_29J)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_heap_total();
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fString_2eintern_28_29Ljava_2flang_2fString_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_string_intern(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fSystem_2earraycopy_28Ljava_2flang_2fObject_3bILjava_2flang_2fObject_3bII_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_arraycopy(e, a[0], (int32_t)a[1], a[2], (int32_t)a[3], (int32_t)a[4]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fSystem_2ecurrentTimeMillis_28_29J)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_time_ms();
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fSystem_2eexit_28I_29V)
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

RL_LIFTED(rljn_java_2flang_2fSystem_2eidentityHashCode_28Ljava_2flang_2fObject_3b_29I)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (uint32_t)rl_j_identity_hash(a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fSystem_2ewrite_28I_5bBII_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_jvm_write(e, (int32_t)a[0], a[1], (int32_t)a[2], (int32_t)a[3]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fThread_2eactiveCount_28_29I)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = (uint32_t)rl_j_thread_count();
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fThread_2ecurrentThread_28_29Ljava_2flang_2fThread_3b)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = e->thread;
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fThread_2eisAlive_28_29Z)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    c->res = rl_j_thread_alive(a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fThread_2ejoin_28_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_join(e, a[0], 0);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fThread_2esleep_28J_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_sleep(e, (int64_t)arg64(a, 0), 0);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fThread_2estart_28_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_start(e, a[0]);
    return RL_OK;
}

RL_LIFTED(rljn_java_2flang_2fThread_2eyield_28_29V)
{
    uint32_t *a = c->fp;
    rl_j_env *e = c->env;
    (void)a;
    (void)e;
    (void)mem;
    rl_j_thread_yield(e);
    return RL_OK;
}
