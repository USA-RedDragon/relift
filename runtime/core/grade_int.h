/**
 * @file grade_int.h
 * @brief Inside the picture grade (relift/grade.h): the grade the pipeline applies now and its push-constant form.
 */
#ifndef RELIFT_GRADE_INT_H
#define RELIFT_GRADE_INT_H

#include <relift/grade.h>

#include <pthread.h>
#include <stdbool.h>

/** @brief Whether a mod's ask is in force now. */
bool rl_grade_asked(void);

/** @brief The grade to apply into *out: false when there is none (off, or neutral numbers). */
bool rl_grade_current(rl_grade *out);

/**
 * @brief The grade as the pass's 20 push-constant floats (grade.comp): exposure, levels (2), contrast, lift (3),
 * saturation, gamma (3), vibrance, gain (3), film, sharpness, then three unused.
 */
void rl_grade_pack(const rl_grade *g, float p[20]);

#endif
