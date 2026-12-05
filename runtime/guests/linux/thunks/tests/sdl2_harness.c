/**
 * @file sdl2_harness.c
 * @brief The SDL2 scenario on the host through the generated SDL2 thunks.
 */
#include "harness.h"

extern const tg_lib tg_lib_sdl2;

static uint32_t sdl(const char *name, const uint32_t *a, unsigned n)
{
    return harness_call(&tg_lib_sdl2, name, a, n);
}

static uint64_t sdl64(const char *name, const uint32_t *a, unsigned n)
{
    uint32_t lo = harness_call(&tg_lib_sdl2, name, a, n);
    return (uint64_t)ctx.edx << 32 | lo;
}

static double sdlf(const char *name, const uint32_t *a, unsigned n)
{
    int depth = ctx.x87_depth;
    harness_call(&tg_lib_sdl2, name, a, n);
    if (ctx.x87_depth != depth + 1) {
        fprintf(stderr, "harness: %s left nothing in st(0)\n", name);
        exit(2);
    }
    ctx.x87_depth--;
    long double v = 0;
    memcpy(&v, ctx.st0, 10);
    return (double)v;
}

static uint32_t guest_watch(uint32_t userdata, uint32_t event);

static uint32_t stand_in_watch(rl_ctx *c, uint8_t *m)
{
    return guest_watch(harness_arg(c, m, 0), harness_arg(c, m, 1));
}

static uint32_t guest_watch_fn(void)
{
    static uint32_t a;
    return a ? a : (a = harness_guest(stand_in_watch));
}

/** @brief Host streams behind the guest FILE pointers of the stand-in C library. */
static FILE *streams[8];
static uint32_t stream_at[8];

static FILE *stream(uint32_t g)
{
    for (int i = 0; i < 8; i++)
        if (stream_at[i] == g && streams[i])
            return streams[i];
    fprintf(stderr, "harness: unknown FILE %x\n", g);
    exit(2);
}

static uint32_t stand_in_fseek(rl_ctx *c, uint8_t *m)
{
    return (uint32_t)fseek(stream(harness_arg(c, m, 0)), (long)(int32_t)harness_arg(c, m, 1), (int)harness_arg(c, m, 2));
}

static uint32_t stand_in_ftell(rl_ctx *c, uint8_t *m)
{
    return (uint32_t)ftell(stream(harness_arg(c, m, 0)));
}

static uint32_t stand_in_fread(rl_ctx *c, uint8_t *m)
{
    return (uint32_t)fread(m + harness_arg(c, m, 0), harness_arg(c, m, 1), harness_arg(c, m, 2), stream(harness_arg(c, m, 3)));
}

static uint32_t stand_in_fwrite(rl_ctx *c, uint8_t *m)
{
    return (uint32_t)fwrite(m + harness_arg(c, m, 0), harness_arg(c, m, 1), harness_arg(c, m, 2), stream(harness_arg(c, m, 3)));
}

static uint32_t stand_in_ferror(rl_ctx *c, uint8_t *m)
{
    return (uint32_t)ferror(stream(harness_arg(c, m, 0)));
}

static uint32_t stand_in_fclose(rl_ctx *c, uint8_t *m)
{
    uint32_t g = harness_arg(c, m, 0);
    FILE *f = stream(g);
    for (int i = 0; i < 8; i++)
        if (stream_at[i] == g)
            streams[i] = NULL;
    return (uint32_t)fclose(f);
}

static void libc_stand_in(const char *name, harness_guest_fn *fn)
{
    harness_libc[harness_nlibc].name = name;
    harness_libc[harness_nlibc++].at = harness_guest(fn);
}

static uint32_t guest_fopen(uint32_t path, uint32_t mode)
{
    for (int i = 0; i < 8; i++) {
        if (!streams[i]) {
            streams[i] = fopen((const char *)gp(path), (const char *)gp(mode));
            if (!streams[i])
                return 0;
            stream_at[i] = galloc(16);
            return stream_at[i];
        }
    }
    return 0;
}

static const char *gfp_path(void)
{
    const char *p = getenv("THUNKGEN_FILE");
    return p ? p : "thunkgen-sdl2-file.bin";
}

static const char *gfp_text(void)
{
    static char t[64];
    FILE *f = fopen(gfp_path(), "rb");
    size_t n = f ? fread(t, 1, sizeof t - 1, f) : 0;
    t[n] = 0;
    if (f)
        fclose(f);
    return t;
}

/** @brief The guest's errno: a word in guest memory that the stand-in __errno_location gives. */
static gaddr errno_cell;

static uint32_t stand_in_errno_location(rl_ctx *c, uint8_t *m)
{
    (void)c;
    (void)m;
    return errno_cell;
}

static int *guest_errno(void) { return (int *)gp(errno_cell); }

#include "sdl2_scenario.h"

int main(void)
{
    harness_init();
    harness_libs[harness_nlibs++] = &tg_lib_sdl2;
    libc_stand_in("fseek", stand_in_fseek);
    libc_stand_in("ftell", stand_in_ftell);
    libc_stand_in("fread", stand_in_fread);
    libc_stand_in("fwrite", stand_in_fwrite);
    libc_stand_in("ferror", stand_in_ferror);
    libc_stand_in("fclose", stand_in_fclose);
    errno_cell = galloc(4);
    libc_stand_in("__errno_location", stand_in_errno_location);
    scenario();
    return 0;
}
