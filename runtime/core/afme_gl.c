/**
 * @file afme_gl.c
 * @brief Snapdragon Frame Motion Engine: GL_QCOM_frame_extrapolation on Android's system GLES driver.
 * The two inputs and output are the Vulkan presenter's hardware buffers. No CPU pixel access.
 */
#if defined(__ANDROID__)
#include "afme_gl.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <stdlib.h>
#include <string.h>

typedef void (*predict_fn)(GLuint, GLuint, GLuint, GLfloat);

typedef struct binding {
    AHardwareBuffer *buffer;
    GLuint texture;
} binding;

struct rl_afme_gl {
    EGLDisplay display;
    EGLContext context;
    EGLSurface surface;
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC client;
    PFNEGLCREATEIMAGEKHRPROC create;
    PFNEGLDESTROYIMAGEKHRPROC destroy;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC target;
    predict_fn predict;
    binding slots[3];
};

void rl_afme_gl_close(rl_afme_gl *g)
{
    if (!g)
        return;
    if (g->context && eglGetCurrentContext() == g->context) {
        for (unsigned i = 0; i < 3; i++) {
            glDeleteTextures(1, &g->slots[i].texture);
            if (g->slots[i].buffer)
                AHardwareBuffer_release(g->slots[i].buffer);
        }
        eglMakeCurrent(g->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (g->surface)
        eglDestroySurface(g->display, g->surface);
    if (g->context)
        eglDestroyContext(g->display, g->context);

    free(g);
}

rl_afme_gl *rl_afme_gl_open(void)
{
    if (eglGetCurrentContext() != EGL_NO_CONTEXT)
        return NULL;
    rl_afme_gl *g = calloc(1, sizeof *g);
    if (!g)
        return NULL;
    g->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig config;
    EGLint n;
    const EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_NONE };
    const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    const EGLint pb[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    if (!g->display || !eglInitialize(g->display, NULL, NULL) || !eglChooseConfig(g->display, attrs, &config, 1, &n) || !n)
        goto fail;
    g->context = eglCreateContext(g->display, config, EGL_NO_CONTEXT, ctx);
    g->surface = eglCreatePbufferSurface(g->display, config, pb);
    if (!g->context || !g->surface || !eglMakeCurrent(g->display, g->surface, g->surface, g->context))
        goto fail;
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; i++) {
        if (!strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), "GL_QCOM_frame_extrapolation"))
            g->predict = (predict_fn)eglGetProcAddress("glExtrapolateTex2DQCOM");
    }
    g->client = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    g->create = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    g->destroy = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    g->target = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    if (g->predict && g->client && g->create && g->destroy && g->target)
        return g;
fail:
    rl_afme_gl_close(g);
    return NULL;
}

static bool bind_buffer(rl_afme_gl *g, binding *s, AHardwareBuffer *b)
{
    if (s->buffer == b)
        return true;
    EGLint attrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    EGLImageKHR image = g->create(g->display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, g->client(b), attrs);
    if (!image)
        return false;
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    g->target(GL_TEXTURE_2D, image);
    g->destroy(g->display, image);
    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &tex);
        return false;
    }
    glDeleteTextures(1, &s->texture);
    if (s->buffer)
        AHardwareBuffer_release(s->buffer);
    AHardwareBuffer_acquire(b);
    *s = (binding){ b, tex };
    return true;
}

bool rl_afme_gl_predict(rl_afme_gl *g, AHardwareBuffer *a, AHardwareBuffer *b, AHardwareBuffer *out, float scale)
{
    binding *s = g->slots;
    if (s[1].buffer == a) {
        binding temp = s[0];
        s[0] = s[1];
        s[1] = temp;
    }
    if (!bind_buffer(g, &s[0], a) || !bind_buffer(g, &s[1], b) || !bind_buffer(g, &s[2], out))
        return false;
    g->predict(s[0].texture, s[1].texture, s[2].texture, scale);
    glFinish();
    return glGetError() == GL_NO_ERROR;
}
#endif
