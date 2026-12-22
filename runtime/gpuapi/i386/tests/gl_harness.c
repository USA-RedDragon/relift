/**
 * @file gl_harness.c
 * @brief The GL scenario on the host through the generated GL thunks. The
 * context comes from the host's EGL directly (EGL is not wrapped yet); every
 * GL call goes through its thunk with i386 slots and guest-window data.
 */
#include "harness.h"

#include <pthread.h>
#include <stdbool.h>

extern const tg_lib tg_lib_gl;
extern const tg_lib tg_lib_egl;

static uint32_t glc(const char *name, const uint32_t *a, unsigned n)
{
    return harness_call(&tg_lib_gl, name, a, n);
}

static uint32_t eglc(const char *name, const uint32_t *a, unsigned n)
{
    return harness_call(&tg_lib_egl, name, a, n);
}

#include "gl_context.h"
#include "gl_scenario.h"

/**
 * @brief Every name the native i386 libraries offer (one per line in the file), resolved by the guest through
 * glXGetProcAddressARB and eglGetProcAddress: each must give a thunk through both. 0 when none fails.
 */
static int resolve_names(const char *offered)
{
    FILE *f = fopen(offered, "r");
    if (!f) {
        perror(offered);
        return 2;
    }
    char line[256];
    unsigned n = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0])
            continue;
        n++;
        gaddr s = galloc(strlen(line) + 1);
        memcpy(gp(s), line, strlen(line) + 1);
        uint32_t glx = GLC("glXGetProcAddressARB", s);
        uint32_t egl = EGLC("eglGetProcAddress", s);
        if (!glx || !egl) {
            printf("NULL %s: glXGetProcAddressARB %d eglGetProcAddress %d\n", line, glx != 0, egl != 0);
            bad++;
        }
    }
    fclose(f);
    printf("names %u resolved %u\n", n, n - bad);
    return bad ? 5 : 0;
}

/** @brief What the guest debug callback saw. */
static uint32_t debug_seen;
static char debug_text[256];
static uint32_t debug_last_user;

/** @brief The guest debug callback (cdecl): source, type, id, severity, length, message, userParam. */
static uint32_t debug_guest_fn(rl_ctx *c, uint8_t *m)
{
    if (harness_arg(c, m, 2) == 77 && harness_arg(c, m, 6) != 0) {
        debug_seen++;
        debug_last_user = harness_arg(c, m, 6);
        snprintf(debug_text, sizeof debug_text, "%s", (const char *)m + harness_arg(c, m, 5));
    }
    return 0;
}

/** @brief A thread of the driver's own, which no thunk call runs on, calling the host callback the driver holds. */
static void *driver_thread(void *arg)
{
    void *const *p = arg;
    if (p[0])
        ((void (*)(unsigned, unsigned, unsigned, unsigned, int, const char *, const void *))p[0])(0x824A, 0x8251, 77, 0x9148, -1,
                                                                                           "from a driver thread", p[1]);
    return NULL;
}

/**
 * @brief glDebugMessageCallback: a synchronous message runs the guest callback at once, inside glDebugMessageInsert,
 * with the message in guest memory and the user value as its seventh word; one from a driver thread is queued and
 * given to the guest by its next GL call.
 */
static int debug_output(void)
{
    gaddr user = galloc(8);
    GLC("glEnable", 0x8242); /* GL_DEBUG_OUTPUT_SYNCHRONOUS */
    GLC("glEnable", 0x92E0); /* GL_DEBUG_OUTPUT */
    GLC("glDebugMessageCallback", harness_guest(debug_guest_fn), user);
    GLC("glDebugMessageControl", 0x1100, 0x1100, 0x1100, 0, 0, 1);
    const char *ping = "relift debug ping";
    gaddr msg = galloc(strlen(ping) + 1);
    memcpy(gp(msg), ping, strlen(ping) + 1);
    GLC("glDebugMessageInsert", 0x824A, 0x8251, 77, 0x9148, (uint32_t)-1, msg);
    printf("debug callback %u '%s'\n", debug_seen, debug_text);
    if (debug_seen != 1 || strcmp(debug_text, ping) != 0)
        return 6;
    void *cb[2] = {NULL, NULL};
    void (*getp)(unsigned, void **) = (void (*)(unsigned, void **))tg_dlsym("libGL.so.1", "glGetPointerv", "glXGetProcAddressARB");
    getp(0x8244, &cb[0]);
    getp(0x8245, &cb[1]);
    pthread_t t;
    pthread_create(&t, NULL, driver_thread, cb);
    pthread_join(t, NULL);
    if (debug_seen != 1)
        return 7;
    GLC("glGetError");
    printf("debug callback from a driver thread %u '%s'\n", debug_seen, debug_text);
    return debug_seen == 2 && strcmp(debug_text, "from a driver thread") == 0 ? 0 : 8;
}

#define FLUSH_ARG(x) (x)
#define FLUSH_HOST_GET (void (*)(unsigned, unsigned, void **))tg_dlsym("libGL.so.1", "glGetBufferPointerv", "glXGetProcAddressARB")
#include "../../tests/gl_flush.h"
#define TEST_DEBUG_FN harness_guest(debug_guest_fn)
#define TEST_DEBUG_HOST_GET (void (*)(unsigned, void **))tg_dlsym("libGL.so.1", "glGetPointerv", "glXGetProcAddressARB")
#include "../../tests/gl_contexts.h"

int main(int argc, char **argv)
{
    harness_init();
    harness_libs[harness_nlibs++] = &tg_lib_gl;
    harness_libs[harness_nlibs++] = &tg_lib_egl;
    gl_context(W, H);
    if (argc > 2 && strcmp(argv[1], "--names") == 0)
        return resolve_names(argv[2]);
    if (argc > 1 && strcmp(argv[1], "--debug-output") == 0)
        return debug_output();
    if (argc > 1 && strcmp(argv[1], "--flush-invalid") == 0)
        return invalid_map_flush();
    if (argc > 1 && strcmp(argv[1], "--map-contexts") == 0)
        return separate_buffer_maps();
    if (argc > 1 && strcmp(argv[1], "--debug-contexts") == 0)
        return separate_debug_callbacks();
    scenario();
    return 0;
}
