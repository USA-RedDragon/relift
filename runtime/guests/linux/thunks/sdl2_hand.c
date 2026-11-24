/**
 * @file sdl2_hand.c
 * @brief Hand-written SDL2 support. Before any SDL function is bound, SDL
 * is given allocators over guest memory, so surface pixels, strings and
 * buffers SDL hands back are guest addressable without copies. The thunks
 * here are the ones the C types cannot describe: printf-style functions
 * (formatted one conversion at a time by the host SDL's own formatter),
 * the locale list, stdio streams of the guest's C library, and GL function
 * lookup (which gives guest addresses of the GL thunks).
 */
#include "tg.h"

#include <stdio.h>
#include <stdlib.h>

/** @brief The SDL soname. */
#define TG_SDL "libSDL2-2.0.so.0"

/** @brief Runs once before the SDL2 thunks bind (the init of libs/sdl2.toml). */
void tg_sdl2_init(void);

/** @brief The host SDL function name. */
static void *tg_sdl_fn(const char *name)
{
    void *f = tg_dlsym(TG_SDL, name, NULL);
    if (!f)
        tg_fail(name, "missing in the host library " TG_SDL);
    return f;
}

void tg_sdl2_init(void)
{
    int (*set)(void *, void *, void *, void *) = (int (*)(void *, void *, void *, void *))tg_sdl_fn("SDL_SetMemoryFunctions");
    if (set((void *)tg_heap_malloc, (void *)tg_heap_calloc, (void *)tg_heap_realloc, (void *)tg_heap_free) != 0)
        tg_fail("SDL_SetMemoryFunctions", "the host SDL refused guest-memory allocators");
}

/** @brief Formats the guest format at slot fmt_off with varargs from guest address ap, by SDL's own formatter. */
static char *tg_sdl_format(tg_call *k, uint32_t fmt, uint32_t ap, size_t *len)
{
    static tg_fmt1 *one;
    if (!one)
        one = (tg_fmt1 *)tg_sdl_fn("SDL_snprintf");
    return tg_vformat(k, fmt ? (const char *)k->mem + fmt : "(null)", ap, one, len);
}

/** @brief The guest address of the first vararg after slot off. */
static uint32_t tg_sdl_varargs(tg_call *k, uint32_t off)
{
    return k->esp + 4 + off;
}

uint64_t tgh_SDL_SetError(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    size_t n;
    char *s = tg_sdl_format(k, tg_arg32(k, 0), tg_sdl_varargs(k, 4), &n);
    int r = ((int (*)(const char *, ...))tg_sdl_fn("SDL_SetError"))("%s", s);
    free(s);
    tg_i386_set_eax(c, (uint32_t)r);
    return tg_end(k, 0);
}

uint64_t tgh_SDL_Log(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    size_t n;
    char *s = tg_sdl_format(k, tg_arg32(k, 0), tg_sdl_varargs(k, 4), &n);
    ((void (*)(const char *, ...))tg_sdl_fn("SDL_Log"))("%s", s);
    free(s);
    return tg_end(k, 0);
}

/** @brief SDL_LogMessage(category, priority, "%s", text) on the host. */
static void tg_sdl_log(uint32_t category, uint32_t priority, const char *s)
{
    ((void (*)(int, int, const char *, ...))tg_sdl_fn("SDL_LogMessage"))((int)category, (int)priority, "%s", s);
}

/** @brief One thunk of SDL_LogVerbose ... SDL_LogCritical: SDL_LogMessage at a fixed priority. */
#define TG_SDL_LOG_AT(name, priority)                                                              \
    uint64_t tgh_##name(rl_ctx *c, uint8_t *mem)                                                   \
    {                                                                                              \
        tg_call kk, *k = &kk;                                                                      \
        tg_begin(k, c, mem);                                                                       \
        size_t n;                                                                                  \
        char *s = tg_sdl_format(k, tg_arg32(k, 4), tg_sdl_varargs(k, 8), &n);                     \
        tg_sdl_log(tg_arg32(k, 0), priority, s);                                                   \
        free(s);                                                                                   \
        return tg_end(k, 0);                                                                       \
    }

uint64_t tgh_SDL_LogVerbose(rl_ctx *c, uint8_t *mem);
uint64_t tgh_SDL_LogDebug(rl_ctx *c, uint8_t *mem);
uint64_t tgh_SDL_LogInfo(rl_ctx *c, uint8_t *mem);
uint64_t tgh_SDL_LogWarn(rl_ctx *c, uint8_t *mem);
uint64_t tgh_SDL_LogError(rl_ctx *c, uint8_t *mem);
uint64_t tgh_SDL_LogCritical(rl_ctx *c, uint8_t *mem);
TG_SDL_LOG_AT(SDL_LogVerbose, 1)
TG_SDL_LOG_AT(SDL_LogDebug, 2)
TG_SDL_LOG_AT(SDL_LogInfo, 3)
TG_SDL_LOG_AT(SDL_LogWarn, 4)
TG_SDL_LOG_AT(SDL_LogError, 5)
TG_SDL_LOG_AT(SDL_LogCritical, 6)

uint64_t tgh_SDL_LogMessage(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    size_t n;
    char *s = tg_sdl_format(k, tg_arg32(k, 8), tg_sdl_varargs(k, 12), &n);
    tg_sdl_log(tg_arg32(k, 0), tg_arg32(k, 4), s);
    free(s);
    return tg_end(k, 0);
}

uint64_t tgh_SDL_LogMessageV(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    size_t n;
    char *s = tg_sdl_format(k, tg_arg32(k, 8), tg_arg32(k, 12), &n);
    tg_sdl_log(tg_arg32(k, 0), tg_arg32(k, 4), s);
    free(s);
    return tg_end(k, 0);
}

/** @brief The text in a block from the host SDL_malloc (guest memory), stored at guest *strp; gives the length or -1. */
static uint32_t tg_sdl_asprintf(tg_call *k, uint32_t strp, uint32_t fmt, uint32_t ap)
{
    size_t n;
    char *s = tg_sdl_format(k, fmt, ap, &n);
    char *g = ((void *(*)(size_t))tg_sdl_fn("SDL_malloc"))(n + 1);
    uint32_t r = (uint32_t)-1, addr = 0;
    if (g) {
        memcpy(g, s, n + 1);
        addr = tg_unptr(k, g, "SDL_asprintf");
        r = (uint32_t)n;
    }
    free(s);
    if (strp)
        tg_put(k, strp, &addr, 4);
    return r;
}

uint64_t tgh_SDL_asprintf(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    tg_i386_set_eax(c, tg_sdl_asprintf(k, tg_arg32(k, 0), tg_arg32(k, 4), tg_sdl_varargs(k, 8)));
    return tg_end(k, 0);
}

uint64_t tgh_SDL_vasprintf(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    tg_i386_set_eax(c, tg_sdl_asprintf(k, tg_arg32(k, 0), tg_arg32(k, 4), tg_arg32(k, 8)));
    return tg_end(k, 0);
}

uint64_t tgh_SDL_GetPreferredLocales(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    const char *const *h = ((const char *const *(*)(void))tg_sdl_fn("SDL_GetPreferredLocales"))();
    uint32_t g = 0;
    if (h) {
        size_t n = 0, chars = 0;
        while (h[2 * n]) {
            chars += strlen(h[2 * n]) + 1 + (h[2 * n + 1] ? strlen(h[2 * n + 1]) + 1 : 0);
            n++;
        }
        uint8_t *blk = ((void *(*)(size_t))tg_sdl_fn("SDL_malloc"))(8 * (n + 1) + chars);
        if (blk) {
            g = tg_unptr(k, blk, "SDL_GetPreferredLocales");
            uint32_t at = g + 8 * (uint32_t)(n + 1);
            for (size_t i = 0; i <= n; i++) {
                uint32_t slot[2] = {0, 0};
                for (int j = 0; j < 2 && i < n; j++) {
                    const char *s = h[2 * i + (size_t)j];
                    if (!s)
                        continue;
                    size_t len = strlen(s) + 1;
                    memcpy(mem + at, s, len);
                    slot[j] = at;
                    at += (uint32_t)len;
                }
                memcpy(mem + g + 8 * i, slot, 8);
            }
        }
        ((void (*)(const void *))tg_sdl_fn("SDL_free"))(h);
    }
    tg_i386_set_eax(c, g);
    return tg_end(k, 0);
}

/** @brief The members of a host SDL_RWops this file uses (SDL2's stable ABI). */
typedef struct tg_sdl_rw {
    int64_t (*size)(struct tg_sdl_rw *);
    int64_t (*seek)(struct tg_sdl_rw *, int64_t, int);
    size_t (*read)(struct tg_sdl_rw *, void *, size_t, size_t);
    size_t (*write)(struct tg_sdl_rw *, const void *, size_t, size_t);
    int (*close)(struct tg_sdl_rw *);
    uint32_t type;
    void *data1, *data2;
} tg_sdl_rw;

/** @brief Calls the guest C library's function name with n slots; gives eax and edx. */
static uint64_t tg_sdl_libc(const char *name, const uint32_t *slots, unsigned n)
{
    tg_call *k = tg_current(name);
    uint32_t f = tg_guest_symbol("libc.so.6", name);
    if (!f)
        tg_fail(name, "missing in the guest's C library");
    uint32_t hi = 0;
    uint32_t lo = tg_i386_call_guest(k->c, k->mem, f, slots, n, &hi);
    return (uint64_t)hi << 32 | lo;
}

static uint32_t tg_rw_fp(tg_sdl_rw *rw)
{
    return (uint32_t)(uintptr_t)rw->data1;
}

/** @brief SDL_Error(code) and SDL_SetError on the host, as sdl2-compat's stdio stream reports them. */
static int tg_rw_error(int code)
{
    return ((int (*)(int))tg_sdl_fn("SDL_Error"))(code);
}

/** @brief SDL_EFREAD, SDL_EFWRITE and SDL_EFSEEK. */
enum { TG_SDL_EFREAD = 2, TG_SDL_EFWRITE = 3, TG_SDL_EFSEEK = 4 };

static int64_t tg_rw_seek(tg_sdl_rw *rw, int64_t off, int whence)
{
    if (whence < 0 || whence > 2) {
        ((int (*)(const char *, ...))tg_sdl_fn("SDL_SetError"))("%s", "Unknown value for 'whence'");
        return -1;
    }
    uint32_t a[3] = {tg_rw_fp(rw), (uint32_t)(int32_t)off, (uint32_t)whence};
    if ((int32_t)tg_sdl_libc("fseek", a, 3) == 0) {
        int64_t pos = (int32_t)tg_sdl_libc("ftell", a, 1);
        if (pos < 0) {
            ((int (*)(const char *, ...))tg_sdl_fn("SDL_SetError"))("%s", "Couldn't get stream offset");
            return -1;
        }
        return pos;
    }
    return tg_rw_error(TG_SDL_EFSEEK);
}

static int64_t tg_rw_size(tg_sdl_rw *rw)
{
    int64_t at = tg_rw_seek(rw, 0, SEEK_CUR);
    if (at < 0)
        return -1;
    int64_t end = tg_rw_seek(rw, 0, SEEK_END);
    tg_rw_seek(rw, at, SEEK_SET);
    return end;
}

static size_t tg_rw_io(tg_sdl_rw *rw, const char *fn, int code, const void *p, size_t size, size_t n)
{
    tg_call *k = tg_current(fn);
    uint32_t a[4] = {tg_unptr(k, p, fn), (uint32_t)size, (uint32_t)n, tg_rw_fp(rw)};
    size_t done = (uint32_t)tg_sdl_libc(fn, a, 4);
    if (done == 0 && (int32_t)tg_sdl_libc("ferror", a + 3, 1))
        tg_rw_error(code);
    return done;
}

static size_t tg_rw_read(tg_sdl_rw *rw, void *p, size_t size, size_t n)
{
    return tg_rw_io(rw, "fread", TG_SDL_EFREAD, p, size, n);
}

static size_t tg_rw_write(tg_sdl_rw *rw, const void *p, size_t size, size_t n)
{
    return tg_rw_io(rw, "fwrite", TG_SDL_EFWRITE, p, size, n);
}

static int tg_rw_close(tg_sdl_rw *rw)
{
    int r = 0;
    if (rw->data2) {
        uint32_t a[1] = {tg_rw_fp(rw)};
        if ((int32_t)tg_sdl_libc("fclose", a, 1) != 0)
            r = tg_rw_error(TG_SDL_EFWRITE);
    }
    ((void (*)(void *))tg_sdl_fn("SDL_FreeRW"))(rw);
    return r;
}

uint64_t tgh_SDL_RWFromFP(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t fp = tg_arg32(k, 0), autoclose = tg_arg32(k, 4);
    uint32_t g = 0;
    {
        tg_sdl_rw *rw = ((tg_sdl_rw * (*)(void)) tg_sdl_fn("SDL_AllocRW"))();
        if (rw) {
            rw->size = tg_rw_size;
            rw->seek = tg_rw_seek;
            rw->read = tg_rw_read;
            rw->write = tg_rw_write;
            rw->close = tg_rw_close;
            rw->type = 2;
            rw->data1 = (void *)(uintptr_t)fp;
            rw->data2 = (void *)(uintptr_t)(autoclose != 0);
            g = tg_handle(rw);
        }
    }
    tg_i386_set_eax(c, g);
    return tg_end(k, 0);
}

uint64_t tgh_SDL_GL_GetProcAddress(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t name = tg_arg32(k, 0);
    void *h = ((void *(*)(const void *))tg_sdl_fn("SDL_GL_GetProcAddress"))(tg_ptr(k, name));
    uint32_t g = h ? tg_guest_symbol("libGL.so.1", (const char *)mem + name) : 0;
    if (h && !g)
        fprintf(stderr, "relift: SDL_GL_GetProcAddress: %s has no thunk; the guest gets NULL\n", (const char *)mem + name);
    tg_i386_set_eax(c, g);
    return tg_end(k, 0);
}
