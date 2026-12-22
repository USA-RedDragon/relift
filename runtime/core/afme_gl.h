/** @file afme_gl.h
 * @brief Android frame extrapolation on the presenter's thread. Caller transfers ownership to GLES first.
 */
#ifndef RL_AFME_GL_H
#define RL_AFME_GL_H
#include <android/hardware_buffer.h>
#include <stdbool.h>

typedef struct rl_afme_gl rl_afme_gl;
rl_afme_gl *rl_afme_gl_open(void);
void rl_afme_gl_close(rl_afme_gl *g);
bool rl_afme_gl_predict(rl_afme_gl *g, AHardwareBuffer *a, AHardwareBuffer *b, AHardwareBuffer *out, float scale);
#endif
