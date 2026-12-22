#ifndef RL_GPUAPI_GL_CONTEXT_H
#define RL_GPUAPI_GL_CONTEXT_H

#include <stdbool.h>

typedef enum tg_gl_api { TG_GL_EGL, TG_GL_GLX } tg_gl_api;

void tg_gl_context_create(tg_gl_api api, void *display, void *context, void *share);
void tg_gl_context_bind(tg_gl_api api, void *display, void *context);
void tg_gl_context_destroy(tg_gl_api api, void *display, void *context);
void tg_gl_context_terminate(tg_gl_api api, void *display);

void tg64_gl_context_create(tg_gl_api api, void *display, void *context, void *share);
void tg64_gl_context_bind(tg_gl_api api, void *display, void *context);
void tg64_gl_context_destroy(tg_gl_api api, void *display, void *context);
void tg64_gl_context_terminate(tg_gl_api api, void *display);

#endif
