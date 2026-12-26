/**
 * @file jvm.h
 * @brief The JVM CPU layer's private state and the helpers its native methods share.
 */
#ifndef RELIFT_JVM_INT_H
#define RELIFT_JVM_INT_H

#include <relift/jvm/abi.h>

/** @brief The layer's state: the program that runs and its frame size. */
typedef struct rl_jvm_state {
    const rl_jvm_image *img;
    uint32_t slots;
} rl_jvm_state;

extern rl_jvm_state rl_jvm_g;

/** @brief Class.getName: the binary name with dots, a primitive class's keyword ("int"). */
rl_j_ref rl_jvm_class_name(rl_j_env *e, const rl_j_class *cls);
/** @brief The class named name (with slashes, "[[I") in the program's table, or NULL when the build has none. */
const rl_j_class *rl_jvm_find_class(const char *name);
/** @brief The keyword of a primitive class ("int" for "I"); other classes give their name. */
const char *rl_jvm_primitive_name(const rl_j_class *cls);
/** @brief The primitive class of keyword ("int", "void"), or NULL. */
const rl_j_class *rl_jvm_primitive_class(const char *keyword);
/** @brief Writes len bytes of byte[] b from off to file descriptor fd (1 stdout, 2 stderr). */
void rl_jvm_write(rl_j_env *e, int32_t fd, rl_j_ref b, int32_t off, int32_t len);
/** @brief Float.toString and Double.toString: the shortest decimal that reads back as the value, as Java writes it. */
rl_j_ref rl_jvm_float_string(rl_j_env *e, float f);
rl_j_ref rl_jvm_double_string(rl_j_env *e, double d);
/** @brief Math.max and Math.min: NaN when either is NaN, and -0.0 below 0.0. */
float rl_jvm_fmax(float a, float b);
float rl_jvm_fmin(float a, float b);
double rl_jvm_dmax(double a, double b);
double rl_jvm_dmin(double a, double b);

#endif
