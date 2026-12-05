/**
 * @file gl64_scenario.h
 * @brief One 64-bit OpenGL workload, built two ways: a native x86-64
 * program against the real libGL and libEGL (gl64_native.c), and the host
 * through the generated thunks with the registers and stack of an x86-64 or
 * an AArch64 guest (gl64_harness.c). Both make the same calls and write the
 * same report and the same frame.
 *
 * The frame is a small glxgears-like scene with a known image: a gradient
 * background, three gears' worth of rotated fan polygons in immediate mode,
 * a vertex-array quad, a vertex-buffer triangle drawn with buffer offsets, a
 * textured quad (nine-argument glTexImage2D, arguments on the stack) and a
 * GLSL program that colors a bar. It is read back and written as a PPM.
 *
 * The includer defines gaddr, galloc, gp and glc(name, args, n), which
 * calls the named GL function with the n typed arguments and returns the
 * result register, and eglc likewise for EGL.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief One argument: an integer or pointer (f = 0), or the bits of a float or double in a vector register (f = 1). */
typedef struct arg {
    int f;
    uint64_t v;
} arg;

static inline arg I(uint64_t v) { return (arg){0, v}; }

static inline arg F(float x)
{
    uint32_t b;
    memcpy(&b, &x, 4);
    return (arg){1, b};
}

static inline arg D(double x)
{
    uint64_t b;
    memcpy(&b, &x, 8);
    return (arg){1, b};
}

#define GLC(name, ...)                                                                             \
    ({                                                                                             \
        const arg a_[] = {__VA_ARGS__};                                                            \
        glc(name, a_, sizeof a_ / sizeof a_[0]);                                                   \
    })
#define GL0(name) glc(name, NULL, 0)
#define EGLC(name, ...)                                                                            \
    ({                                                                                             \
        const arg e_[] = {__VA_ARGS__};                                                            \
        eglc(name, e_, sizeof e_ / sizeof e_[0]);                                                  \
    })

enum {
    W = 160,
    H = 120,
    GL_COLOR_BUFFER_BIT = 0x4000,
    GL_DEPTH_BUFFER_BIT = 0x100,
    GL_PROJECTION = 0x1701,
    GL_MODELVIEW = 0x1700,
    GL_TRIANGLES = 4,
    GL_QUADS = 7,
    GL_TRIANGLE_FAN = 6,
    GL_QUAD_STRIP = 8,
    GL_FLOAT = 0x1406,
    GL_UNSIGNED_BYTE = 0x1401,
    GL_RGBA = 0x1908,
    GL_VERTEX_ARRAY = 0x8074,
    GL_COLOR_ARRAY = 0x8076,
    GL_TEXTURE_COORD_ARRAY = 0x8078,
    GL_ARRAY_BUFFER = 0x8892,
    GL_STATIC_DRAW = 0x88E4,
    GL_TEXTURE_2D = 0x0DE1,
    GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_MAG_FILTER = 0x2800,
    GL_NEAREST = 0x2600,
    GL_VERTEX_SHADER = 0x8B31,
    GL_FRAGMENT_SHADER = 0x8B30,
    GL_COMPILE_STATUS = 0x8B81,
    GL_LINK_STATUS = 0x8B82,
    GL_VENDOR = 0x1F00,
    GL_MAX_TEXTURE_SIZE = 0x0D33,
    GL_ARRAY_BUFFER_BINDING = 0x8894,
    GL_DEPTH_TEST = 0x0B71,
    EGL_NONE_ = 0x3038,
    EGL_PLATFORM_SURFACELESS_MESA_ = 0x31DD,
    EGL_SURFACE_TYPE_ = 0x3033,
    EGL_PBUFFER_BIT_ = 0x0001,
    EGL_RENDERABLE_TYPE_ = 0x3040,
    EGL_OPENGL_BIT_ = 0x0008,
    EGL_RED_SIZE_ = 0x3024,
    EGL_GREEN_SIZE_ = 0x3023,
    EGL_BLUE_SIZE_ = 0x3022,
    EGL_ALPHA_SIZE_ = 0x3021,
    EGL_DEPTH_SIZE_ = 0x3025,
    EGL_WIDTH_ = 0x3057,
    EGL_HEIGHT_ = 0x3056,
    EGL_OPENGL_API_ = 0x30A2,
};

static gaddr gdata(const void *p, size_t n)
{
    gaddr a = galloc(n);
    memcpy(gp(a), p, n);
    return a;
}

static uint32_t rd32(gaddr a)
{
    uint32_t v;
    memcpy(&v, gp(a), 4);
    return v;
}

static gaddr gstr(const char *s)
{
    return gdata(s, strlen(s) + 1);
}

static uint64_t rd64(gaddr a)
{
    uint64_t v;
    memcpy(&v, gp(a), 8);
    return v;
}

static gaddr ints(const int32_t *v, size_t n)
{
    return gdata(v, 4 * n);
}

static gaddr floats(const float *v, size_t n)
{
    return gdata(v, 4 * n);
}

/** @brief An offscreen OpenGL compatibility context through EGL's surfaceless platform and a pbuffer. */
static void gl_context(void)
{
    gaddr d = EGLC("eglGetPlatformDisplay", I(EGL_PLATFORM_SURFACELESS_MESA_), I(0), I(0));
    gaddr maj = galloc(4), min = galloc(4);
    uint32_t ok = (uint32_t)EGLC("eglInitialize", I(d), I(maj), I(min));
    printf("egl display %d init %u version %u.%u\n", d != 0, ok, rd32(maj), rd32(min));
    const int32_t attrs[] = {EGL_SURFACE_TYPE_, EGL_PBUFFER_BIT_, EGL_RENDERABLE_TYPE_, EGL_OPENGL_BIT_, EGL_RED_SIZE_, 8,
                             EGL_GREEN_SIZE_, 8, EGL_BLUE_SIZE_, 8, EGL_ALPHA_SIZE_, 8, EGL_DEPTH_SIZE_, 24, EGL_NONE_};
    gaddr cfgs = galloc(8), n = galloc(4);
    ok = (uint32_t)EGLC("eglChooseConfig", I(d), I(ints(attrs, sizeof attrs / 4)), I(cfgs), I(1), I(n));
    printf("configs %u %u\n", ok, rd32(n));
    if (!ok || rd32(n) < 1) {
        fprintf(stderr, "no EGL config\n");
        exit(3);
    }
    uint64_t cfg = rd64(cfgs);
    const int32_t pb[] = {EGL_WIDTH_, W, EGL_HEIGHT_, H, EGL_NONE_};
    uint64_t s = EGLC("eglCreatePbufferSurface", I(d), I(cfg), I(ints(pb, 5)));
    EGLC("eglBindAPI", I(EGL_OPENGL_API_));
    uint64_t c = EGLC("eglCreateContext", I(d), I(cfg), I(0), I(0));
    ok = (uint32_t)EGLC("eglMakeCurrent", I(d), I(s), I(s), I(c));
    printf("surface %d context %d current %u error %x\n", s != 0, c != 0, ok, (uint32_t)eglc("eglGetError", NULL, 0));
    gaddr name = gstr("glClear");
    printf("eglGetProcAddress(glClear) %d\n", EGLC("eglGetProcAddress", I(name)) != 0);
    if (!s || !c || !ok) {
        fprintf(stderr, "no EGL context\n");
        exit(3);
    }
}

static uint32_t gen(const char *fn, uint32_t n)
{
    gaddr out = galloc(4 * n);
    GLC(fn, I(n), I(out));
    return rd32(out);
}

static void gear(float x, float y, float turn, float r0, float r1, int teeth, float cr, float cg, float cb)
{
    GLC("glPushMatrix");
    GLC("glTranslatef", F(x), F(y), F(0));
    GLC("glRotatef", F(turn), F(0), F(0), F(1));
    GLC("glBegin", I(GL_TRIANGLE_FAN));
    GLC("glColor3f", F(cr * 0.5f), F(cg * 0.5f), F(cb * 0.5f));
    GLC("glVertex2f", F(0), F(0));
    for (int i = 0; i <= teeth * 2; i++) {
        double a = 6.283185307179586 * i / (teeth * 2);
        double r = i & 1 ? r0 : r1;
        GLC("glColor3f", F(cr), F(cg), F(cb));
        GLC("glVertex2d", D(r * cos(a)), D(r * sin(a)));
    }
    GLC("glEnd");
    GLC("glPopMatrix");
}

static uint32_t fnv(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

static void scenario(const char *ppm)
{
    gaddr vendor = (gaddr)GLC("glGetString", I(GL_VENDOR));
    printf("vendor %s\n", (const char *)gp(vendor));
    gaddr mt = galloc(4);
    GLC("glGetIntegerv", I(GL_MAX_TEXTURE_SIZE), I(mt));
    printf("max texture %u\n", rd32(mt) >= 2048);
    GLC("glViewport", I(0), I(0), I(W), I(H));
    GLC("glClearColor", F(0.10f), F(0.12f), F(0.20f), F(1));
    GLC("glClear", I(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    GLC("glMatrixMode", I(GL_PROJECTION));
    GL0("glLoadIdentity");
    GLC("glOrtho", D(-4.0 / 3), D(4.0 / 3), D(-1), D(1), D(-5), D(5));
    GLC("glMatrixMode", I(GL_MODELVIEW));
    GL0("glLoadIdentity");

    GLC("glBegin", I(GL_QUADS));
    GLC("glColor3f", F(0.15f), F(0.15f), F(0.35f));
    GLC("glVertex2f", F(-1.333f), F(-1));
    GLC("glVertex2f", F(1.333f), F(-1));
    GLC("glColor3f", F(0.45f), F(0.20f), F(0.30f));
    GLC("glVertex2f", F(1.333f), F(1));
    GLC("glVertex2f", F(-1.333f), F(1));
    GLC("glEnd");

    gear(-0.75f, 0.35f, 10, 0.20f, 0.30f, 10, 1.0f, 0.2f, 0.2f);
    gear(-0.28f, 0.52f, 30, 0.12f, 0.18f, 6, 0.2f, 1.0f, 0.2f);
    gear(-0.47f, 0.05f, 25, 0.14f, 0.21f, 7, 0.3f, 0.4f, 1.0f);

    const float tri[] = {0.20f, 0.10f, 0.55f, 0.10f, 0.375f, 0.50f};
    const float col[] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    GLC("glEnableClientState", I(GL_VERTEX_ARRAY));
    GLC("glEnableClientState", I(GL_COLOR_ARRAY));
    GLC("glVertexPointer", I(2), I(GL_FLOAT), I(0), I(floats(tri, 6)));
    GLC("glColorPointer", I(3), I(GL_FLOAT), I(0), I(floats(col, 9)));
    GLC("glDrawArrays", I(GL_TRIANGLES), I(0), I(3));
    GLC("glDisableClientState", I(GL_COLOR_ARRAY));

    const float quad[] = {0.65f, 0.10f, 0.95f, 0.10f, 0.95f, 0.50f, 0.65f, 0.50f};
    const uint16_t idx[] = {0, 1, 2, 0, 2, 3};
    GLC("glColor3f", F(0.9f), F(0.8f), F(0.1f));
    GLC("glVertexPointer", I(2), I(GL_FLOAT), I(0), I(floats(quad, 8)));
    GLC("glDrawElements", I(GL_TRIANGLES), I(6), I(0x1403), I(gdata(idx, sizeof idx)));

    const float vbo[] = {-0.9f, -0.9f, -0.5f, -0.9f, -0.7f, -0.55f};
    uint32_t b = gen("glGenBuffers", 1);
    GLC("glBindBuffer", I(GL_ARRAY_BUFFER), I(b));
    GLC("glBufferData", I(GL_ARRAY_BUFFER), I(sizeof vbo), I(floats(vbo, 6)), I(GL_STATIC_DRAW));
    GLC("glVertexPointer", I(2), I(GL_FLOAT), I(0), I(0));
    GLC("glColor3f", F(0.2f), F(0.9f), F(0.9f));
    GLC("glDrawArrays", I(GL_TRIANGLES), I(0), I(3));
    gaddr bound = galloc(4);
    GLC("glGetIntegerv", I(GL_ARRAY_BUFFER_BINDING), I(bound));
    printf("bound %d\n", rd32(bound) == b);
    gaddr mapped = (gaddr)GLC("glMapBuffer", I(GL_ARRAY_BUFFER), I(0x88BA));
    float moved[6];
    memcpy(moved, gp(mapped), sizeof moved);
    moved[0] -= 0.1f;
    moved[4] += 0.1f;
    memcpy(gp(mapped), moved, sizeof moved);
    printf("unmap %u\n", (uint32_t)GLC("glUnmapBuffer", I(GL_ARRAY_BUFFER)));
    GLC("glColor3f", F(0.9f), F(0.3f), F(0.9f));
    GLC("glVertexPointer", I(2), I(GL_FLOAT), I(0), I(0));
    GLC("glDrawArrays", I(GL_TRIANGLES), I(0), I(3));
    /* The GL 3 indexed draws and mapped ranges, from buffers: an indices argument is an offset into the element
     * buffer, and a range mapped for explicit flushing reaches GL only through glFlushMappedBufferRange. */
    const float vq[] = {0.65f, -0.9f, 0.95f, -0.9f, 0.95f, -0.5f, 0.65f, -0.5f,
                        0.20f, -0.9f, 0.50f, -0.9f, 0.50f, -0.5f, 0.20f, -0.5f};
    uint32_t vb2 = gen("glGenBuffers", 1);
    GLC("glBindBuffer", I(GL_ARRAY_BUFFER), I(vb2));
    GLC("glBufferData", I(GL_ARRAY_BUFFER), I(sizeof vq), I(floats(vq, 16)), I(GL_STATIC_DRAW));
    gaddr range = (gaddr)GLC("glMapBufferRange", I(GL_ARRAY_BUFFER), I(8), I(8), I(0x2 | 0x10));
    float lifted[2] = {0.98f, -0.95f};
    memcpy(gp(range), lifted, sizeof lifted);
    GLC("glFlushMappedBufferRange", I(GL_ARRAY_BUFFER), I(0), I(8));
    printf("unmap range %u\n", (uint32_t)GLC("glUnmapBuffer", I(GL_ARRAY_BUFFER)));
    GLC("glVertexPointer", I(2), I(GL_FLOAT), I(0), I(0));
    const uint16_t eidx[] = {7, 7, 0, 1, 2, 0, 2, 3};
    uint32_t eb = gen("glGenBuffers", 1);
    GLC("glBindBuffer", I(0x8893), I(eb));
    GLC("glBufferData", I(0x8893), I(sizeof eidx), I(gdata(eidx, sizeof eidx)), I(GL_STATIC_DRAW));
    GLC("glColor3f", F(0.3f), F(0.6f), F(0.2f));
    GLC("glDrawElementsBaseVertex", I(GL_TRIANGLES), I(6), I(0x1403), I(4), I(4));
    GLC("glColor3f", F(0.8f), F(0.5f), F(0.1f));
    GLC("glDrawRangeElementsBaseVertex", I(GL_TRIANGLES), I(0), I(3), I(6), I(0x1403), I(4), I(0));
    GLC("glBindBuffer", I(0x8893), I(0));
    GLC("glBindBuffer", I(GL_ARRAY_BUFFER), I(0));
    GLC("glDisableClientState", I(GL_VERTEX_ARRAY));

    uint8_t texels[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
        int on = ((i & 3) ^ (i >> 2)) & 1;
        texels[4 * i] = on ? 255 : 30;
        texels[4 * i + 1] = on ? 200 : 30;
        texels[4 * i + 2] = on ? 40 : 160;
        texels[4 * i + 3] = 255;
    }
    uint32_t t = gen("glGenTextures", 1);
    GLC("glBindTexture", I(GL_TEXTURE_2D), I(t));
    GLC("glTexParameteri", I(GL_TEXTURE_2D), I(GL_TEXTURE_MIN_FILTER), I(GL_NEAREST));
    GLC("glTexParameteri", I(GL_TEXTURE_2D), I(GL_TEXTURE_MAG_FILTER), I(GL_NEAREST));
    GLC("glTexImage2D", I(GL_TEXTURE_2D), I(0), I(GL_RGBA), I(4), I(4), I(0), I(GL_RGBA), I(GL_UNSIGNED_BYTE), I(gdata(texels, sizeof texels)));
    uint8_t patch[2 * 2 * 4];
    memset(patch, 255, sizeof patch);
    GLC("glTexSubImage2D", I(GL_TEXTURE_2D), I(0), I(1), I(1), I(2), I(2), I(GL_RGBA), I(GL_UNSIGNED_BYTE), I(gdata(patch, sizeof patch)));
    GLC("glEnable", I(GL_TEXTURE_2D));
    GLC("glColor3f", F(1), F(1), F(1));
    GLC("glBegin", I(GL_QUADS));
    GLC("glTexCoord2f", F(0), F(0));
    GLC("glVertex2f", F(-0.15f), F(-0.9f));
    GLC("glTexCoord2f", F(1), F(0));
    GLC("glVertex2f", F(0.25f), F(-0.9f));
    GLC("glTexCoord2f", F(1), F(1));
    GLC("glVertex2f", F(0.25f), F(-0.5f));
    GLC("glTexCoord2f", F(0), F(1));
    GLC("glVertex2f", F(-0.15f), F(-0.5f));
    GLC("glEnd");
    GLC("glDisable", I(GL_TEXTURE_2D));

    const char *vs = "#version 120\nvoid main() { gl_Position = ftransform(); }\n";
    const char *fs = "#version 120\nuniform vec4 tint;\nvoid main() { gl_FragColor = tint * vec4(1.0, 0.75, 0.5, 1.0); }\n";
    uint64_t v = GLC("glCreateShader", I(GL_VERTEX_SHADER)), f = GLC("glCreateShader", I(GL_FRAGMENT_SHADER));
    gaddr vsp = gstr(vs), fsp = gstr(fs), list = galloc(8);
    uint64_t p64 = vsp;
    memcpy(gp(list), &p64, 8);
    GLC("glShaderSource", I(v), I(1), I(list), I(0));
    p64 = fsp;
    memcpy(gp(list), &p64, 8);
    GLC("glShaderSource", I(f), I(1), I(list), I(0));
    gaddr st = galloc(4);
    GLC("glCompileShader", I(v));
    GLC("glGetShaderiv", I(v), I(GL_COMPILE_STATUS), I(st));
    printf("vertex shader %u\n", rd32(st));
    GLC("glCompileShader", I(f));
    GLC("glGetShaderiv", I(f), I(GL_COMPILE_STATUS), I(st));
    printf("fragment shader %u\n", rd32(st));
    uint64_t prog = GLC("glCreateProgram");
    GLC("glAttachShader", I(prog), I(v));
    GLC("glAttachShader", I(prog), I(f));
    GLC("glLinkProgram", I(prog));
    GLC("glGetProgramiv", I(prog), I(GL_LINK_STATUS), I(st));
    printf("program %u\n", rd32(st));
    GLC("glUseProgram", I(prog));
    uint32_t loc = (uint32_t)GLC("glGetUniformLocation", I(prog), I(gstr("tint")));
    GLC("glUniform4f", I(loc), F(0.9f), F(1.0f), F(0.8f), F(1.0f));
    GLC("glBegin", I(GL_QUADS));
    GLC("glVertex2f", F(0.35f), F(-0.9f));
    GLC("glVertex2f", F(0.95f), F(-0.9f));
    GLC("glVertex2f", F(0.95f), F(-0.6f));
    GLC("glVertex2f", F(0.35f), F(-0.6f));
    GLC("glEnd");
    GLC("glUseProgram", I(0));

    GL0("glFinish");
    gaddr px = galloc(W * H * 4);
    GLC("glReadPixels", I(0), I(0), I(W), I(H), I(GL_RGBA), I(GL_UNSIGNED_BYTE), I(px));
    const uint8_t *pp = gp(px);
    unsigned lit = 0;
    for (int i = 0; i < W * H; i++)
        lit += pp[4 * i] + pp[4 * i + 1] + pp[4 * i + 2] > 120;
    printf("frame %dx%d hash %08x lit %u error %x\n", W, H, fnv(pp, (size_t)W * H * 4), lit, (uint32_t)GL0("glGetError"));
    if (ppm) {
        FILE *o = fopen(ppm, "wb");
        if (!o) {
            perror(ppm);
            exit(3);
        }
        fprintf(o, "P6\n%d %d\n255\n", W, H);
        for (int y = H - 1; y >= 0; y--)
            for (int x = 0; x < W; x++)
                fwrite(pp + 4 * (y * W + x), 1, 3, o);
        fclose(o);
    }
}
