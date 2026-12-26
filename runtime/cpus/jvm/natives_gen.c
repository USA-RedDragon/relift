/**
 * @file natives_gen.c
 * @brief The dispatch table of the native methods.
 *
 * Generated from guests/java/guest/natives.tsv by
 * `cargo run -p relift-java --bin relift-java-natives -- runtime/cpus/jvm`; do not edit.
 */
#include "natives_gen.h"

const rl_jvm_native rl_jvm_natives[48] = {
    { "java/lang/Class", "forName", "(Ljava/lang/String;)Ljava/lang/Class;", rljn_Class_forName },
    { "java/lang/Class", "getName", "()Ljava/lang/String;", rljn_Class_getName },
    { "java/lang/Class", "isArray", "()Z", rljn_Class_isArray },
    { "java/lang/Class", "isInstance", "(Ljava/lang/Object;)Z", rljn_Class_isInstance },
    { "java/lang/Class", "isInterface", "()Z", rljn_Class_isInterface },
    { "java/lang/Class", "newInstance", "()Ljava/lang/Object;", rljn_Class_newInstance },
    { "java/lang/Double", "doubleToLongBits", "(D)J", rljn_Double_doubleToLongBits },
    { "java/lang/Double", "longBitsToDouble", "(J)D", rljn_Double_longBitsToDouble },
    { "java/lang/Double", "toString", "(D)Ljava/lang/String;", rljn_Double_toString },
    { "java/lang/Float", "floatToIntBits", "(F)I", rljn_Float_floatToIntBits },
    { "java/lang/Float", "intBitsToFloat", "(I)F", rljn_Float_intBitsToFloat },
    { "java/lang/Float", "toString", "(F)Ljava/lang/String;", rljn_Float_toString },
    { "java/lang/Math", "ceil", "(D)D", rljn_Math_ceil },
    { "java/lang/Math", "cos", "(D)D", rljn_Math_cos },
    { "java/lang/Math", "floor", "(D)D", rljn_Math_floor },
    { "java/lang/Math", "max", "(DD)D", rljn_Math_max_DD },
    { "java/lang/Math", "max", "(FF)F", rljn_Math_max_FF },
    { "java/lang/Math", "min", "(DD)D", rljn_Math_min_DD },
    { "java/lang/Math", "min", "(FF)F", rljn_Math_min_FF },
    { "java/lang/Math", "sin", "(D)D", rljn_Math_sin },
    { "java/lang/Math", "sqrt", "(D)D", rljn_Math_sqrt },
    { "java/lang/Math", "tan", "(D)D", rljn_Math_tan },
    { "java/lang/Object", "clone", "()Ljava/lang/Object;", rljn_Object_clone },
    { "java/lang/Object", "getClass", "()Ljava/lang/Class;", rljn_Object_getClass },
    { "java/lang/Object", "hashCode", "()I", rljn_Object_hashCode },
    { "java/lang/Object", "notify", "()V", rljn_Object_notify },
    { "java/lang/Object", "notifyAll", "()V", rljn_Object_notifyAll },
    { "java/lang/Object", "wait", "(J)V", rljn_Object_wait_J },
    { "java/lang/Object", "wait", "(JI)V", rljn_Object_wait_JI },
    { "java/lang/Runtime", "freeMemory", "()J", rljn_Runtime_freeMemory },
    { "java/lang/Runtime", "gc", "()V", rljn_Runtime_gc },
    { "java/lang/Runtime", "totalMemory", "()J", rljn_Runtime_totalMemory },
    { "java/lang/String", "intern", "()Ljava/lang/String;", rljn_String_intern },
    { "java/lang/System", "arraycopy", "(Ljava/lang/Object;ILjava/lang/Object;II)V", rljn_System_arraycopy },
    { "java/lang/System", "currentTimeMillis", "()J", rljn_System_currentTimeMillis },
    { "java/lang/System", "exit", "(I)V", rljn_System_exit },
    { "java/lang/System", "identityHashCode", "(Ljava/lang/Object;)I", rljn_System_identityHashCode },
    { "java/lang/System", "write", "(I[BII)V", rljn_System_write },
    { "java/lang/Thread", "activeCount", "()I", rljn_Thread_activeCount },
    { "java/lang/Thread", "currentThread", "()Ljava/lang/Thread;", rljn_Thread_currentThread },
    { "java/lang/Thread", "interrupt", "()V", rljn_Thread_interrupt },
    { "java/lang/Thread", "isAlive", "()Z", rljn_Thread_isAlive },
    { "java/lang/Thread", "join", "()V", rljn_Thread_join },
    { "java/lang/Thread", "setPriority0", "(I)V", rljn_Thread_setPriority0 },
    { "java/lang/Thread", "sleep", "(J)V", rljn_Thread_sleep },
    { "java/lang/Thread", "start", "()V", rljn_Thread_start },
    { "java/lang/Thread", "yield", "()V", rljn_Thread_yield },
    { "javax/microedition/midlet/MIDlet", "attribute", "(I)Ljava/lang/String;", rljn_MIDlet_attribute },
};
