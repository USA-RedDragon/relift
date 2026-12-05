/**
 * @file gl64_native.c
 * @brief The oracle: the GL scenario as a native x86-64 program against the
 * real libGL and libEGL. Each function is called with the scenario's typed
 * arguments through one prototype that puts integers in the System V
 * integer registers then the stack and floats in the vector registers, so
 * it is the call a compiler would make.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(void *) == 8, "build this for a 64-bit host");

typedef uint64_t gaddr;

static gaddr galloc(size_t n)
{
    return (gaddr)(uintptr_t)calloc(1, n);
}

static uint8_t *gp(gaddr a)
{
    return (uint8_t *)(uintptr_t)a;
}

typedef struct arg arg;
typedef uint64_t u;
typedef double d;

static uint64_t call_with(const char *lib, const char *lookup, const char *name, const void *args, unsigned n);

static uint64_t glc(const char *name, const void *args, unsigned n)
{
    return call_with("libGL.so.1", "glXGetProcAddressARB", name, args, n);
}

static uint64_t eglc(const char *name, const void *args, unsigned n)
{
    return call_with("libEGL.so.1", NULL, name, args, n);
}

#include "gl64_scenario.h"

static uint64_t call_with(const char *lib, const char *lookup, const char *name, const void *args_, unsigned n)
{
    const arg *args = args_;
    void *h = dlopen(lib, RTLD_NOW | RTLD_GLOBAL);
    void *f = h ? dlsym(h, name) : NULL;
    if (!f && h && lookup) {
        void *(*gpa)(const unsigned char *) = (void *(*)(const unsigned char *))dlsym(h, lookup);
        f = gpa ? gpa((const unsigned char *)name) : NULL;
    }
    if (!f) {
        fprintf(stderr, "no %s\n", name);
        exit(3);
    }
    uint64_t i[12] = {0};
    double x[8] = {0};
    unsigned ni = 0, nf = 0;
    for (unsigned j = 0; j < n; j++) {
        if (args[j].f) {
            if (nf == 8) {
                fprintf(stderr, "%s: too many float arguments\n", name);
                exit(3);
            }
            memcpy(&x[nf++], &args[j].v, 8);
        } else {
            if (ni == 12) {
                fprintf(stderr, "%s: too many arguments\n", name);
                exit(3);
            }
            i[ni++] = args[j].v;
        }
    }
    return ((u(*)(u, u, u, u, u, u, d, d, d, d, d, d, d, d, u, u, u, u, u, u))f)(i[0], i[1], i[2], i[3], i[4], i[5], x[0], x[1], x[2], x[3], x[4],
                                                                                    x[5], x[6], x[7], i[6], i[7], i[8], i[9], i[10], i[11]);
}

/**
 * @brief Of the names in the file `names` (one per line), writes to `out` those the native libraries offer through
 * glXGetProcAddressARB and eglGetProcAddress both, with a current context; the guest must resolve exactly these.
 */
static int offered(const char *names, const char *out)
{
    void *gl = dlopen("libGL.so.1", RTLD_NOW), *egl = dlopen("libEGL.so.1", RTLD_NOW);
    void *(*glx)(const char *) = gl ? (void *(*)(const char *))dlsym(gl, "glXGetProcAddressARB") : NULL;
    void *(*eglp)(const char *) = egl ? (void *(*)(const char *))dlsym(egl, "eglGetProcAddress") : NULL;
    FILE *in = fopen(names, "r"), *o = fopen(out, "w");
    if (!glx || !eglp || !in || !o)
        return 2;
    char line[256];
    unsigned n = 0, k = 0;
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0])
            continue;
        n++;
        if (glx(line) && eglp(line)) {
            fprintf(o, "%s\n", line);
            k++;
        }
    }
    fclose(in);
    fclose(o);
    printf("native offers %u of %u names\n", k, n);
    return 0;
}

/** @brief Of the EGL names in `names`, writes to `out` those the native eglGetProcAddress offers. */
static int egl_offered(const char *names, const char *out)
{
    void *egl = dlopen("libEGL.so.1", RTLD_NOW);
    void *(*eglp)(const char *) = egl ? (void *(*)(const char *))dlsym(egl, "eglGetProcAddress") : NULL;
    FILE *in = fopen(names, "r"), *o = fopen(out, "w");
    if (!eglp || !in || !o)
        return 2;
    char line[256];
    unsigned n = 0, k = 0;
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0])
            continue;
        n++;
        if (eglp(line)) {
            fprintf(o, "%s\n", line);
            k++;
        }
    }
    fclose(in);
    fclose(o);
    printf("native offers %u of %u EGL names\n", k, n);
    return 0;
}

int main(int argc, char **argv)
{
    gl_context();
    if (argc > 3 && strcmp(argv[1], "--offered") == 0)
        return offered(argv[2], argv[3]);
    if (argc > 3 && strcmp(argv[1], "--egl-offered") == 0)
        return egl_offered(argv[2], argv[3]);
    scenario(argc > 1 ? argv[1] : NULL);
    return 0;
}
