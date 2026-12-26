/**
 * @file natives_gen.h
 * @brief The native methods of the class libraries that run on runtime/cpus/jvm: their prototypes and the dispatch table.
 *
 * Generated from cpus/jvm/natives.tsv by
 * `cargo run -p relift-cpu-jvm-gen --bin relift-jvm-natives -- runtime/cpus/jvm`; do not edit.
 */
#ifndef RELIFT_JVM_NATIVES_GEN_H
#define RELIFT_JVM_NATIVES_GEN_H

#include <relift/jvm/abi.h>

/** @brief One native method: its class, name and descriptor, and its code. */
typedef struct rl_jvm_native {
    const char *cls;
    const char *name;
    const char *desc;
    rl_fn fn;
} rl_jvm_native;

/** @brief Every native method, in table order. */
extern const rl_jvm_native rl_jvm_natives[52];

RL_LIFTED(rljn_Class_forName);
RL_LIFTED(rljn_Class_getName);
RL_LIFTED(rljn_Class_getPrimitiveClass);
RL_LIFTED(rljn_Class_isArray);
RL_LIFTED(rljn_Class_isInstance);
RL_LIFTED(rljn_Class_isInterface);
RL_LIFTED(rljn_Class_isPrimitive);
RL_LIFTED(rljn_Class_newInstance);
RL_LIFTED(rljn_Double_doubleToLongBits);
RL_LIFTED(rljn_Double_longBitsToDouble);
RL_LIFTED(rljn_Double_toString);
RL_LIFTED(rljn_Float_floatToIntBits);
RL_LIFTED(rljn_Float_intBitsToFloat);
RL_LIFTED(rljn_Float_toString);
RL_LIFTED(rljn_Math_ceil);
RL_LIFTED(rljn_Math_cos);
RL_LIFTED(rljn_Math_floor);
RL_LIFTED(rljn_Math_max_DD);
RL_LIFTED(rljn_Math_max_FF);
RL_LIFTED(rljn_Math_min_DD);
RL_LIFTED(rljn_Math_min_FF);
RL_LIFTED(rljn_Math_sin);
RL_LIFTED(rljn_Math_sqrt);
RL_LIFTED(rljn_Math_tan);
RL_LIFTED(rljn_Object_clone);
RL_LIFTED(rljn_Object_getClass);
RL_LIFTED(rljn_Object_hashCode);
RL_LIFTED(rljn_Object_notify);
RL_LIFTED(rljn_Object_notifyAll);
RL_LIFTED(rljn_Object_wait_J);
RL_LIFTED(rljn_Object_wait_JI);
RL_LIFTED(rljn_Runtime_freeMemory);
RL_LIFTED(rljn_Runtime_gc);
RL_LIFTED(rljn_Runtime_totalMemory);
RL_LIFTED(rljn_String_intern);
RL_LIFTED(rljn_System_arraycopy);
RL_LIFTED(rljn_System_currentTimeMillis);
RL_LIFTED(rljn_System_exit);
RL_LIFTED(rljn_System_identityHashCode);
RL_LIFTED(rljn_System_write);
RL_LIFTED(rljn_Thread_activeCount);
RL_LIFTED(rljn_Thread_currentThread);
RL_LIFTED(rljn_Thread_interrupt);
RL_LIFTED(rljn_Thread_isAlive);
RL_LIFTED(rljn_Thread_join);
RL_LIFTED(rljn_Thread_setPriority0);
RL_LIFTED(rljn_Thread_sleep);
RL_LIFTED(rljn_Thread_start);
RL_LIFTED(rljn_Thread_yield);
RL_LIFTED(rljn_Array_length);
RL_LIFTED(rljn_Array_multiNewArray);
RL_LIFTED(rljn_MIDlet_attribute);

#endif
