/**
 * @file prim_gl.c
 * @brief Measures how an NVIDIA GPU draws the primitive modes Vulkan has no topology of (GL_LINE_LOOP, GL_QUADS,
 * GL_QUAD_STRIP, GL_POLYGON), the modes NVN draws natively on the console's GPU: for each it draws the native mode
 * and the candidate triangle or line lists into a float target and prints how many pixels of each candidate differ
 * from the native draw, for smooth colors (the split's diagonal), flat colors under each provoking vertex convention
 * (which vertex provokes), gl_PrimitiveID (whether a quad counts as one primitive) and polygon mode GL_LINE (whether
 * the split's inner edges show). 0 is a match. nvn_prim.c follows the candidates that give 0.
 *
 * Usage: prim_gl. Headless: an EGL compatibility context on the first EGL device. Build: see README.md.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIDE 64

#define GLFNS(X)                                                                                                       \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers)                                                                     \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer)                                                                     \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D)                                                           \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus)                                                       \
    X(PFNGLCREATESHADERPROC, glCreateShader)                                                                           \
    X(PFNGLSHADERSOURCEPROC, glShaderSource)                                                                           \
    X(PFNGLCOMPILESHADERPROC, glCompileShader)                                                                         \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv)                                                                             \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog)                                                                   \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram)                                                                         \
    X(PFNGLATTACHSHADERPROC, glAttachShader)                                                                           \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram)                                                                             \
    X(PFNGLUSEPROGRAMPROC, glUseProgram)                                                                               \
    X(PFNGLUNIFORM1IPROC, glUniform1i)                                                                                 \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation)                                                               \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays)                                                                     \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray)                                                                     \
    X(PFNGLGENBUFFERSPROC, glGenBuffers)                                                                               \
    X(PFNGLBINDBUFFERPROC, glBindBuffer)                                                                               \
    X(PFNGLBUFFERDATAPROC, glBufferData)                                                                               \
    X(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer)                                                             \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray)                                                     \
    X(PFNGLPROVOKINGVERTEXPROC, glProvokingVertex)                                                                     \
    X(PFNGLPRIMITIVERESTARTINDEXPROC, glPrimitiveRestartIndex)

#define DECL(t, n) static t n##_;
GLFNS(DECL)

static const char *vs_src = "#version 450 compatibility\n"
                            "layout(location = 0) in vec2 pos;\n"
                            "layout(location = 1) in vec4 col;\n"
                            "flat out vec4 f;\n"
                            "out vec4 s;\n"
                            "void main() { gl_Position = vec4(pos, 0.0, 1.0); f = col; s = col; }\n";
static const char *fs_src = "#version 450 compatibility\n"
                            "flat in vec4 f;\n"
                            "in vec4 s;\n"
                            "uniform int what;\n"
                            "layout(location = 0) out vec4 o;\n"
                            "void main() { o = what == 0 ? s : what == 1 ? f : vec4(float(gl_PrimitiveID + 1), 0, 0, 1); }\n";

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader_(type);
    glShaderSource_(s, 1, &src, NULL);
    glCompileShader_(s);
    GLint ok = 0;
    glGetShaderiv_(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog_(s, sizeof log, NULL, log);
        fprintf(stderr, "prim_gl: shader: %s\n", log);
        exit(1);
    }
    return s;
}

typedef struct vtx {
    float x, y, r, g, b, a;
} vtx;

static GLuint prog, vbo;
static float native[SIDE * SIDE * 4], cand[SIDE * SIDE * 4];

/** @brief Draws n vertices of v in mode (or, with idx, the m indices) into the target and reads it into out. */
static void draw(GLenum mode, const vtx *v, int n, const unsigned *idx, int m, int what, float *out)
{
    vtx buf[64];
    int count = idx ? m : n;
    for (int i = 0; i < count; i++)
        buf[i] = v[idx ? idx[i] : (unsigned)i];
    glBufferData_(GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(vtx)), buf, GL_STREAM_DRAW);
    glUniform1i_(glGetUniformLocation_(prog, "what"), what);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(mode, 0, count);
    glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_FLOAT, out);
}

/** @brief Draws mode from the m 32-bit indices idx with primitive restart at 0xffffffff, reading the target into out. */
static void draw_restart(GLenum mode, const vtx *v, int n, const unsigned *idx, int m, int what, float *out)
{
    static GLuint ibo;
    if (!ibo)
        glGenBuffers_(1, &ibo);
    glBindBuffer_(GL_ELEMENT_ARRAY_BUFFER, ibo);
    glBufferData_(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(m * 4), idx, GL_STREAM_DRAW);
    glBufferData_(GL_ARRAY_BUFFER, (GLsizeiptr)(n * sizeof(vtx)), v, GL_STREAM_DRAW);
    glUniform1i_(glGetUniformLocation_(prog, "what"), what);
    glEnable(GL_PRIMITIVE_RESTART);
    glPrimitiveRestartIndex_(0xffffffffu);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(mode, m, GL_UNSIGNED_INT, NULL);
    glDisable(GL_PRIMITIVE_RESTART);
    glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_FLOAT, out);
}

/** @brief Pixels whose value differs between a and b by more than 1e-5 in any channel. */
static int differ(const float *a, const float *b)
{
    int n = 0;
    for (int i = 0; i < SIDE * SIDE; i++) {
        bool d = false;
        for (int c = 0; c < 4; c++)
            d |= fabsf(a[4 * i + c] - b[4 * i + c]) > 1e-5f;
        n += d;
    }
    return n;
}

static int lit(const float *a)
{
    int n = 0;
    for (int i = 0; i < SIDE * SIDE; i++)
        n += a[4 * i + 3] != 0;
    return n;
}

/** @brief One candidate: a name, the list mode and its indices. */
typedef struct cand_t {
    const char *name;
    GLenum mode;
    unsigned idx[48];
    int m;
} cand_t;

static void measure(const char *what_name, GLenum mode, const vtx *v, int n, const cand_t *c, int nc)
{
    static const char *whats[3] = { "smooth", "flat", "primitive_id" };
    static const GLenum conv[2] = { GL_FIRST_VERTEX_CONVENTION, GL_LAST_VERTEX_CONVENTION };
    static const char *conv_name[2] = { "first", "last" };
    for (int w = 0; w < 3; w++) {
        for (int p = 0; p < (w < 2 ? 2 : 1); p++) {
            glProvokingVertex_(conv[p]);
            draw(mode, v, n, NULL, 0, w, native);
            printf("%s %s%s%s native lit %d:", what_name, whats[w], w < 2 ? " " : "", w < 2 ? conv_name[p] : "",
                   lit(native));
            for (int i = 0; i < nc; i++) {
                draw(c[i].mode, v, n, c[i].idx, c[i].m, w, cand);
                printf(" %s=%d", c[i].name, differ(native, cand));
            }
            printf("\n");
        }
    }
    glProvokingVertex_(GL_LAST_VERTEX_CONVENTION);
}

/** @brief Print the vertices actually streamed, not the triangles the rasterizer happens to draw. */
static void feedback(void)
{
    GLuint p = glCreateProgram(), b, q;
    glAttachShader(p, shader(GL_VERTEX_SHADER, "#version 450 compatibility\n"
                             "out int id; void main(){ id=gl_VertexID; gl_Position=vec4(0,0,0,1); }"));
    const char *varying = "id";
    glTransformFeedbackVaryings(p, 1, &varying, GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(p);
    glUseProgram(p);
    glGenQueries(1, &q);
    glGenBuffers(1, &b);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b);
    glEnable(GL_RASTERIZER_DISCARD);
    for (GLenum mode = GL_POINTS; mode <= GL_TRIANGLE_STRIP_ADJACENCY; mode++) {
        GLenum primitive = mode == GL_POINTS ? GL_POINTS : mode <= GL_LINE_STRIP || mode == GL_LINES_ADJACENCY ||
                            mode == GL_LINE_STRIP_ADJACENCY ? GL_LINES : GL_TRIANGLES;
        for (int last = 0; last <= 1; last++) {
            glProvokingVertex(last ? GL_LAST_VERTEX_CONVENTION : GL_FIRST_VERTEX_CONVENTION);
            int data[64];
            memset(data, 0xff, sizeof data);
            glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof data, data, GL_STREAM_READ);
            if (getenv("PRIM_GL_LIMIT"))
                glBindBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b, 0, 20);
            glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q);
            glBeginTransformFeedback(primitive);
            glDrawArrays(mode, 0, 8);
            GLenum err = glGetError();
            glEndTransformFeedback();
            glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
            GLuint n;
            glGetQueryObjectuiv(q, GL_QUERY_RESULT, &n);
            glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof data, data);
            printf("xfb mode %u last %d error %#x primitives %u:", mode, last, err, n);
            for (unsigned i = 0; i < 64 && data[i] >= 0; i++)
                printf(" %d", data[i]);
            printf("\n");
        }
    }
    glDisable(GL_RASTERIZER_DISCARD);
    glDeleteBuffers(1, &b);
    glDeleteQueries(1, &q);
    glDeleteProgram(p);
}

int main(void)
{
    PFNEGLQUERYDEVICESEXTPROC query = (PFNEGLQUERYDEVICESEXTPROC)eglGetProcAddress("eglQueryDevicesEXT");
    PFNEGLGETPLATFORMDISPLAYEXTPROC platform =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDeviceEXT devs[8];
    EGLint ndev = 0;
    if (!query || !platform || !query(8, devs, &ndev) || ndev < 1) {
        fprintf(stderr, "prim_gl: no EGL device\n");
        return 1;
    }
    EGLDisplay d = platform(EGL_PLATFORM_DEVICE_EXT, devs[0], NULL);
    if (!eglInitialize(d, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)) {
        fprintf(stderr, "prim_gl: EGL initialization failed\n");
        return 1;
    }
    static const EGLint cfg_attr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    EGLConfig cfg;
    EGLint ncfg = 0;
    eglChooseConfig(d, cfg_attr, &cfg, 1, &ncfg);
    static const EGLint ctx_attr[] = { EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5,
                                       EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                       EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT, EGL_NONE };
    EGLContext c = eglCreateContext(d, ncfg ? cfg : NULL, EGL_NO_CONTEXT, ctx_attr);
    if (c == EGL_NO_CONTEXT || !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) {
        fprintf(stderr, "prim_gl: no OpenGL 4.5 compatibility context\n");
        return 1;
    }
#define LOAD(t, n) n##_ = (t)eglGetProcAddress(#n);
    GLFNS(LOAD)
    printf("# %s / %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    GLuint tex, fbo, vao;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, SIDE, SIDE, 0, GL_RGBA, GL_FLOAT, NULL);
    glGenFramebuffers_(1, &fbo);
    glBindFramebuffer_(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D_(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (glCheckFramebufferStatus_(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "prim_gl: framebuffer incomplete\n");
        return 1;
    }
    glViewport(0, 0, SIDE, SIDE);
    feedback();
    prog = glCreateProgram_();
    glAttachShader_(prog, shader(GL_VERTEX_SHADER, vs_src));
    glAttachShader_(prog, shader(GL_FRAGMENT_SHADER, fs_src));
    glLinkProgram_(prog);
    glUseProgram_(prog);
    glGenVertexArrays_(1, &vao);
    glBindVertexArray_(vao);
    glGenBuffers_(1, &vbo);
    glBindBuffer_(GL_ARRAY_BUFFER, vbo);
    glVertexAttribPointer_(0, 2, GL_FLOAT, GL_FALSE, sizeof(vtx), (void *)0);
    glVertexAttribPointer_(1, 4, GL_FLOAT, GL_FALSE, sizeof(vtx), (void *)8);
    glEnableVertexAttribArray_(0);
    glEnableVertexAttribArray_(1);

    /* two irregular quads, each vertex a different color */
    static const vtx q[8] = {
        { -0.95f, -0.9f, 1, 0, 0, 1 },  { -0.1f, -0.7f, 0, 1, 0, 1 }, { -0.2f, 0.85f, 0, 0, 1, 1 },
        { -0.9f, 0.6f, 0.9f, 0.6f, 0.1f, 1 }, { 0.1f, -0.85f, 0.3f, 0.2f, 0.9f, 1 }, { 0.9f, -0.6f, 0.1f, 0.9f, 0.8f, 1 },
        { 0.95f, 0.9f, 0.7f, 0.1f, 0.5f, 1 },  { 0.05f, 0.7f, 0.2f, 0.7f, 0.3f, 1 },
    };
    const cand_t quads[] = {
        { "split02", GL_TRIANGLES, { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 }, 12 },
        { "split13_v3last", GL_TRIANGLES, { 0, 1, 3, 1, 2, 3, 4, 5, 7, 5, 6, 7 }, 12 },
        { "split13_v3first", GL_TRIANGLES, { 3, 0, 1, 3, 1, 2, 7, 4, 5, 7, 5, 6 }, 12 },
        { "split02_v0last", GL_TRIANGLES, { 1, 2, 0, 2, 3, 0, 5, 6, 4, 6, 7, 4 }, 12 },
        { "split13_v0first", GL_TRIANGLES, { 0, 1, 3, 1, 2, 3, 4, 5, 7, 5, 6, 7 }, 12 },
        { "split02_alt", GL_TRIANGLES, { 2, 0, 3, 0, 1, 2, 6, 4, 7, 4, 5, 6 }, 12 },
    };
    measure("quads", GL_QUADS, q, 8, quads, 6);
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    const cand_t qlines[] = {
        { "edges", GL_LINES, { 0, 1, 1, 2, 2, 3, 3, 0, 4, 5, 5, 6, 6, 7, 7, 4 }, 16 },
        { "split02_lines", GL_TRIANGLES, { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 }, 12 },
    };
    measure("quads_polygon_line", GL_QUADS, q, 8, qlines, 2);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    /* a strip of three quads, bent, each vertex a different color */
    vtx s[8];
    for (int i = 0; i < 8; i++)
        s[i] = (vtx){ (i & 1 ? 0.8f : -0.85f) + 0.07f * (float)(i / 2), -0.9f + 0.58f * (float)(i / 2) + (i & 1 ? 0.1f : 0.f),
                      (float)((i * 37) % 11) / 10.f, (float)((i * 53) % 7) / 6.f, (float)((i * 29) % 5) / 4.f, 1 };
    const cand_t strips[] = {
        { "tristrip", GL_TRIANGLE_STRIP, { 0, 1, 2, 3, 4, 5, 6, 7 }, 8 },
        { "split03_v3last", GL_TRIANGLES, { 2, 0, 3, 0, 1, 3, 4, 2, 5, 2, 3, 5, 6, 4, 7, 4, 5, 7 }, 18 },
        { "split03_v0first", GL_TRIANGLES, { 0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4, 4, 5, 7, 4, 7, 6 }, 18 },
        { "split12_v3last", GL_TRIANGLES, { 0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5, 4, 5, 6, 6, 5, 7 }, 18 },
    };
    measure("quad_strip", GL_QUAD_STRIP, s, 8, strips, 4);

    /* a convex hexagon, each vertex a different color */
    vtx h[6];
    for (int i = 0; i < 6; i++) {
        float a = 0.3f + (float)i * 6.2831853f / 6.f + (i == 2 ? 0.25f : 0.f);
        h[i] = (vtx){ 0.9f * cosf(a), 0.85f * sinf(a), (float)((i * 37) % 11) / 10.f, (float)((i * 53) % 7) / 6.f,
                      (float)((i * 29) % 5) / 4.f, 1 };
    }
    const cand_t polys[] = {
        { "fan0", GL_TRIANGLE_FAN, { 0, 1, 2, 3, 4, 5 }, 6 },
        { "fan0_v0last", GL_TRIANGLES, { 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5, 0 }, 12 },
        { "zigzag", GL_TRIANGLE_STRIP, { 0, 1, 5, 2, 4, 3 }, 6 },
        { "fan_last", GL_TRIANGLES, { 5, 0, 1, 5, 1, 2, 5, 2, 3, 5, 3, 4 }, 12 },
        { "fan0_v0first", GL_TRIANGLES, { 0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5 }, 12 },
    };
    measure("polygon", GL_POLYGON, h, 6, polys, 5);
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    const cand_t plines[] = {
        { "edges", GL_LINE_LOOP, { 0, 1, 2, 3, 4, 5 }, 6 },
        { "fan0_lines", GL_TRIANGLE_FAN, { 0, 1, 2, 3, 4, 5 }, 6 },
    };
    measure("polygon_polygon_line", GL_POLYGON, h, 6, plines, 2);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    const cand_t loops[] = {
        { "strip_close", GL_LINES, { 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 0 }, 12 },
        { "linestrip_plus0", GL_LINE_STRIP, { 0, 1, 2, 3, 4, 5, 0 }, 7 },
    };
    measure("line_loop", GL_LINE_LOOP, h, 6, loops, 2);

    /* restart: a quad list cut after 2 vertices starts counting again; polygons and loops end at a restart */
    static const unsigned rq[] = { 0, 1, 0xffffffffu, 0, 1, 2, 3, 4, 5, 0xffffffffu, 4, 5, 6, 7 };
    static const unsigned rq_want[] = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
    static const unsigned rq_none[] = { 0, 1, 0, 0, 1, 2 };
    draw_restart(GL_QUADS, q, 8, rq, 14, 0, native);
    draw(GL_TRIANGLES, q, 8, rq_want, 12, 0, cand);
    int a = differ(native, cand);
    draw(GL_TRIANGLES, q, 8, rq_none, 6, 0, cand);
    printf("restart quads smooth native lit %d: recount=%d other=%d\n", lit(native), a, differ(native, cand));
    static const unsigned rp[] = { 0, 1, 2, 0xffffffffu, 3, 4, 5, 0, 0xffffffffu, 1 };
    static const unsigned rp_want[] = { 0, 1, 2, 3, 4, 5, 3, 5, 0 };
    draw_restart(GL_POLYGON, h, 6, rp, 10, 0, native);
    draw(GL_TRIANGLES, h, 6, rp_want, 9, 0, cand);
    printf("restart polygon smooth native lit %d: fans=%d\n", lit(native), differ(native, cand));
    static const unsigned rl[] = { 0, 1, 2, 0xffffffffu, 3, 4, 5 };
    static const unsigned rl_want[] = { 0, 1, 1, 2, 2, 0, 3, 4, 4, 5, 5, 3 };
    draw_restart(GL_LINE_LOOP, h, 6, rl, 7, 0, native);
    draw(GL_LINES, h, 6, rl_want, 12, 0, cand);
    printf("restart line_loop smooth native lit %d: loops=%d\n", lit(native), differ(native, cand));
    static const unsigned rs[] = { 0, 1, 2, 3, 4, 0xffffffffu, 2, 3, 4, 5, 6, 7 };
    static const unsigned rs_want[] = { 0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4, 4, 5, 7, 4, 7, 6 };
    draw_restart(GL_QUAD_STRIP, s, 8, rs, 12, 0, native);
    draw(GL_TRIANGLES, s, 8, rs_want, 18, 0, cand);
    printf("restart quad_strip smooth native lit %d: strips=%d\n", lit(native), differ(native, cand));

    /* overdraw: a two-vertex loop draws its segment twice, both ways, with additive blending */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    static const unsigned two_both[] = { 0, 1, 1, 0 }, two_once[] = { 0, 1 };
    draw(GL_LINE_LOOP, h, 2, NULL, 0, 0, native);
    draw(GL_LINES, h, 2, two_both, 4, 0, cand);
    a = differ(native, cand);
    draw(GL_LINES, h, 2, two_once, 2, 0, cand);
    printf("line_loop two vertices blended native lit %d: twice=%d once=%d\n", lit(native), a, differ(native, cand));
    static const unsigned poly3[] = { 0, 1, 2 };
    draw(GL_POLYGON, h, 3, NULL, 0, 0, native);
    draw(GL_TRIANGLES, h, 3, poly3, 3, 0, cand);
    printf("polygon three vertices blended native lit %d: triangle=%d\n", lit(native), differ(native, cand));
    draw(GL_POLYGON, h, 6, NULL, 0, 0, native);
    draw(GL_TRIANGLES, h, 6, polys[4].idx, 12, 0, cand);
    printf("polygon six vertices blended native lit %d: fan=%d\n", lit(native), differ(native, cand));
    draw(GL_QUADS, q, 8, NULL, 0, 0, native);
    draw(GL_TRIANGLES, q, 8, quads[0].idx, 12, 0, cand);
    printf("quads blended native lit %d: split02=%d\n", lit(native), differ(native, cand));
    glDisable(GL_BLEND);
    return 0;
}
