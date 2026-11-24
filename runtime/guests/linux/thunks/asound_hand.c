/**
 * @file asound_hand.c
 * @brief Hand-written libasound thunks: the printf- and scanf-style
 * functions, the error and log handlers (guest functions the host calls
 * with printf-style arguments, converted to i386 slots), key-list config
 * search, stdio streams of the guest's C library, and channel map lists.
 */
#include "tg.h"

#include <pthread.h>
#include <stdlib.h>

/** @brief The libasound soname. */
#define TG_ASOUND "libasound.so.2"

/** @brief The host libasound function name. */
static void *tg_asound_fn(const char *name)
{
    void *f = tg_dlsym(TG_ASOUND, name, NULL);
    if (!f)
        tg_fail(name, "missing in the host library " TG_ASOUND);
    return f;
}

/** @brief A guest C string as a host pointer (NULL for 0). */
static const char *tg_str(tg_call *k, uint32_t g)
{
    return g ? (const char *)k->mem + g : NULL;
}

/** @brief Formats with the host C library's printf, one conversion at a time. */
static char *tg_asound_format(tg_call *k, uint32_t fmt, uint32_t ap, size_t *len)
{
    return tg_vformat(k, fmt ? (const char *)k->mem + fmt : "(null)", ap, (tg_fmt1 *)snprintf, len);
}

uint64_t tgh_snd_lib_log(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    size_t n;
    char *s = tg_asound_format(k, tg_arg32(k, 24), k->esp + 4 + 28, &n);
    ((void (*)(int, int, const char *, int, const char *, int, const char *, ...))tg_asound_fn("snd_lib_log"))(
        (int)tg_arg32(k, 0), (int)tg_arg32(k, 4), tg_str(k, tg_arg32(k, 8)), (int)tg_arg32(k, 12),
        tg_str(k, tg_arg32(k, 16)), (int)tg_arg32(k, 20), "%s", s);
    free(s);
    return tg_end(k, 0);
}

uint64_t tgh_snd_lib_check(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    size_t n;
    char *s = tg_asound_format(k, tg_arg32(k, 20), k->esp + 4 + 24, &n);
    ((void (*)(int, const char *, int, const char *, int, const char *, ...))tg_asound_fn("snd_lib_check"))(
        (int)tg_arg32(k, 0), tg_str(k, tg_arg32(k, 4)), (int)tg_arg32(k, 8), tg_str(k, tg_arg32(k, 12)),
        (int)tg_arg32(k, 16), "%s", s);
    free(s);
    return tg_end(k, 0);
}

/** @brief snd_output_printf(out, "%s", text) on the host. */
static uint32_t tg_asound_output(tg_call *k, uint32_t fmt, uint32_t ap)
{
    size_t n;
    char *s = tg_asound_format(k, fmt, ap, &n);
    int r = ((int (*)(void *, const char *, ...))tg_asound_fn("snd_output_printf"))(
        tg_unhandle(tg_arg32(k, 0), "snd_output_printf"), "%s", s);
    free(s);
    return (uint32_t)r;
}

uint64_t tgh_snd_output_printf(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    tg_i386_set_eax(c, tg_asound_output(k, tg_arg32(k, 4), k->esp + 4 + 8));
    return tg_end(k, 0);
}

uint64_t tgh_snd_output_vprintf(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    tg_i386_set_eax(c, tg_asound_output(k, tg_arg32(k, 4), tg_arg32(k, 8)));
    return tg_end(k, 0);
}

/** @brief The host receiving one scanf conversion, and how its value goes back to the guest. */
typedef struct tg_scan {
    void *host;
    uint32_t guest;
    unsigned gsize;
    int kind;
} tg_scan;

/** @brief The kinds of tg_scan: written in place, an integer to narrow, a long double. */
enum { TG_SCAN_PLACE, TG_SCAN_INT, TG_SCAN_LDBL };

uint64_t tgh_snd_input_scanf(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    const char *fmt = tg_str(k, tg_arg32(k, 4));
    uint32_t ap = k->esp + 4 + 8;
    tg_scan sc[32];
    unsigned n = 0;
    for (const char *f = fmt ? fmt : ""; *f; f++) {
        if (*f != '%')
            continue;
        f++;
        if (*f == '%')
            continue;
        if (*f == '*') {
            while (*f && !strchr("diouxXaeEfFgGsc[pn", *f))
                f++;
            if (*f == '[')
                while (*f && *f != ']')
                    f++;
            continue;
        }
        while (*f >= '0' && *f <= '9')
            f++;
        int lng = 0;
        while (*f && strchr("hlLqjzt", *f)) {
            lng += *f == 'h' ? -1 : *f == 'l' ? 1 : *f == 'L' || *f == 'q' || *f == 'j' ? 2 : 3;
            f++;
        }
        if (n == 32)
            tg_fail("snd_input_scanf", "more than 32 conversions");
        uint32_t g;
        memcpy(&g, mem + ap, 4);
        ap += 4;
        tg_scan *s = &sc[n++];
        s->guest = g;
        switch (*f) {
        case 's':
        case 'c':
            s->host = tg_ptr(k, g);
            s->kind = TG_SCAN_PLACE;
            break;
        case '[':
            s->host = tg_ptr(k, g);
            s->kind = TG_SCAN_PLACE;
            f++;
            if (*f == '^')
                f++;
            if (*f == ']')
                f++;
            while (*f && *f != ']')
                f++;
            break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
            if (lng >= 2) {
                s->host = tg_alloc(k, sizeof(long double));
                s->kind = TG_SCAN_LDBL;
            } else {
                s->host = tg_ptr(k, g);
                s->kind = TG_SCAN_PLACE;
            }
            break;
        default:
            s->host = tg_alloc(k, 8);
            s->kind = TG_SCAN_INT;
            s->gsize = lng == -2 ? 1 : lng == -1 ? 2 : lng == 2 ? 8 : 4;
            break;
        }
        if (!*f)
            break;
    }
    void *a[32] = {0};
    for (unsigned i = 0; i < n; i++)
        a[i] = sc[i].host;
    int r = ((int (*)(void *, const char *, ...))tg_asound_fn("snd_input_scanf"))(
        tg_unhandle(tg_arg32(k, 0), "snd_input_scanf"), fmt, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7],
        a[8], a[9], a[10], a[11], a[12], a[13], a[14], a[15], a[16], a[17], a[18], a[19], a[20], a[21], a[22],
        a[23], a[24], a[25], a[26], a[27], a[28], a[29], a[30], a[31]);
    for (unsigned i = 0; i < n && (int)i < r; i++) {
        if (!sc[i].guest)
            continue;
        if (sc[i].kind == TG_SCAN_INT)
            tg_put(k, sc[i].guest, sc[i].host, sc[i].gsize);
        else if (sc[i].kind == TG_SCAN_LDBL) {
            uint8_t b[12] = {0};
            memcpy(b, sc[i].host, 10);
            tg_put(k, sc[i].guest, b, 12);
        }
    }
    tg_i386_set_eax(c, (uint32_t)r);
    return tg_end(k, 0);
}

uint64_t tgh_snd_config_searchv(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    const char *keys[32] = {0};
    for (unsigned i = 0; i < 31; i++) {
        uint32_t g = tg_arg32(k, 8 + 4 * i);
        if (!g)
            break;
        keys[i] = (const char *)mem + g;
        if (i == 30)
            tg_fail("snd_config_searchv", "more than 30 keys");
    }
    void *found = NULL;
    uint32_t out = tg_arg32(k, 4);
    int r = ((int (*)(void *, void **, ...))tg_asound_fn("snd_config_searchv"))(
        tg_unhandle(tg_arg32(k, 0), "snd_config_searchv"), out ? &found : NULL, keys[0], keys[1], keys[2],
        keys[3], keys[4], keys[5], keys[6], keys[7], keys[8], keys[9], keys[10], keys[11], keys[12], keys[13],
        keys[14], keys[15], keys[16], keys[17], keys[18], keys[19], keys[20], keys[21], keys[22], keys[23],
        keys[24], keys[25], keys[26], keys[27], keys[28], keys[29], keys[30], (const char *)NULL);
    if (out && r >= 0) {
        uint32_t t = tg_handle(found);
        tg_put(k, out, &t, 4);
    }
    tg_i386_set_eax(c, (uint32_t)r);
    return tg_end(k, 0);
}

/** @brief snd_input_stdio_attach or snd_output_stdio_attach over a guest stream. */
static uint64_t tg_asound_attach(rl_ctx *c, uint8_t *mem, const char *fn, const char *mode)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t out = tg_arg32(k, 0), fp = tg_arg32(k, 4), cl = tg_arg32(k, 8);
    FILE *f = fp ? tg_host_file(fp, mode, cl != 0) : NULL;
    void *h = NULL;
    int r = ((int (*)(void **, FILE *, int))tg_asound_fn(fn))(&h, f, cl != 0 || f != NULL);
    if (r >= 0 && out) {
        uint32_t t = tg_handle(h);
        tg_put(k, out, &t, 4);
    }
    tg_i386_set_eax(c, (uint32_t)r);
    return tg_end(k, 0);
}

uint64_t tgh_snd_input_stdio_attach(rl_ctx *c, uint8_t *mem)
{
    return tg_asound_attach(c, mem, "snd_input_stdio_attach", "r");
}

uint64_t tgh_snd_output_stdio_attach(rl_ctx *c, uint8_t *mem)
{
    return tg_asound_attach(c, mem, "snd_output_stdio_attach", "w");
}

/** @brief Channel map lists given to the guest: its copy and the host list. */
static struct {
    uint32_t guest;
    void **host;
} tg_chmaps[32];
static pthread_mutex_t tg_chmaps_lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief A guest copy of a host channel map list (all members are 32-bit, so items copy as they are). */
static uint32_t tg_chmaps_out(tg_call *k, void **h)
{
    if (!h)
        return 0;
    size_t n = 0, bytes = 0;
    for (; h[n]; n++) {
        unsigned channels;
        memcpy(&channels, (uint8_t *)h[n] + 4, 4);
        bytes += 8 + 4 * (size_t)channels;
    }
    uint8_t *blk = tg_heap_malloc(4 * (n + 1) + bytes);
    if (!blk)
        tg_fail("snd_pcm_query_chmaps", "out of guest memory");
    uint32_t g = (uint32_t)(blk - k->mem), at = g + 4 * (uint32_t)(n + 1);
    for (size_t i = 0; i < n; i++) {
        unsigned channels;
        memcpy(&channels, (uint8_t *)h[i] + 4, 4);
        memcpy(k->mem + at, h[i], 8 + 4 * (size_t)channels);
        memcpy(blk + 4 * i, &at, 4);
        at += 8 + 4 * channels;
    }
    memset(blk + 4 * n, 0, 4);
    pthread_mutex_lock(&tg_chmaps_lock);
    size_t i = 0;
    while (i < 32 && tg_chmaps[i].guest)
        i++;
    if (i == 32)
        tg_fail("snd_pcm_query_chmaps", "more than 32 channel map lists held");
    tg_chmaps[i].guest = g;
    tg_chmaps[i].host = h;
    pthread_mutex_unlock(&tg_chmaps_lock);
    return g;
}

uint64_t tgh_snd_pcm_query_chmaps(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    void **h = ((void **(*)(void *))tg_asound_fn("snd_pcm_query_chmaps"))(tg_unhandle(tg_arg32(k, 0), "snd_pcm_query_chmaps"));
    tg_i386_set_eax(c, tg_chmaps_out(k, h));
    return tg_end(k, 0);
}

uint64_t tgh_snd_pcm_query_chmaps_from_hw(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    void **h = ((void **(*)(int, int, int, int))tg_asound_fn("snd_pcm_query_chmaps_from_hw"))(
        (int)tg_arg32(k, 0), (int)tg_arg32(k, 4), (int)tg_arg32(k, 8), (int)tg_arg32(k, 12));
    tg_i386_set_eax(c, tg_chmaps_out(k, h));
    return tg_end(k, 0);
}

uint64_t tgh_snd_pcm_free_chmaps(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t g = tg_arg32(k, 0);
    void **h = NULL;
    pthread_mutex_lock(&tg_chmaps_lock);
    for (size_t i = 0; g && i < 32; i++) {
        if (tg_chmaps[i].guest == g) {
            h = tg_chmaps[i].host;
            tg_chmaps[i].guest = 0;
        }
    }
    pthread_mutex_unlock(&tg_chmaps_lock);
    if (g && !h)
        tg_fail("snd_pcm_free_chmaps", "a list the host library did not make");
    if (h) {
        ((void (*)(void **))tg_asound_fn("snd_pcm_free_chmaps"))(h);
        tg_heap_free(mem + g);
    }
    return tg_end(k, 0);
}

/** @brief The guest's error handler, local error handler, log handler and local log handler. */
static uint32_t tg_err_fn, tg_err_local_fn, tg_log_fn, tg_log_local_fn;

/** @brief Calls guest function fn with head slots, then the host varargs of fmt as i386 slots appended. */
static void tg_asound_call(uint32_t fn, const uint32_t *head, unsigned nhead, const char *fmt, va_list *ap, int as_va_list)
{
    tg_call *k = tg_current("libasound handler");
    unsigned nva;
    uint32_t va = tg_va_to_guest(k, fmt, ap, &nva);
    uint32_t slots[96];
    memcpy(slots, head, 4 * nhead);
    unsigned n = nhead;
    if (as_va_list) {
        slots[n++] = va;
    } else {
        if (nva > sizeof slots / 4 - n)
            tg_fail("libasound handler", "too many arguments");
        memcpy(slots + n, k->mem + va, 4 * nva);
        n += nva;
    }
    tg_i386_call_guest(k->c, k->mem, fn, slots, n, NULL);
    tg_heap_free(k->mem + va);
}

static void tg_err_tramp(const char *file, int line, const char *function, int err, const char *fmt, ...)
{
    tg_call *k = tg_current("snd_lib_error handler");
    uint32_t head[5] = {tg_str_out(k, file), (uint32_t)line, tg_str_out(k, function), (uint32_t)err, tg_str_out(k, fmt)};
    va_list ap;
    va_start(ap, fmt);
    tg_asound_call(tg_err_fn, head, 5, fmt, &ap, 0);
    va_end(ap);
}

static void tg_err_local_tramp(const char *file, int line, const char *function, int err, const char *fmt, va_list arg)
{
    tg_call *k = tg_current("snd_lib_error local handler");
    uint32_t head[5] = {tg_str_out(k, file), (uint32_t)line, tg_str_out(k, function), (uint32_t)err, tg_str_out(k, fmt)};
    va_list ap;
    va_copy(ap, arg);
    tg_asound_call(tg_err_local_fn, head, 5, fmt, &ap, 1);
    va_end(ap);
}

/** @brief A log handler trampoline for the guest function in *slot. */
static void tg_log_common(uint32_t fn, int prio, int iface, const char *file, int line, const char *function, int err,
                          const char *fmt, va_list arg)
{
    tg_call *k = tg_current("snd_lib_log handler");
    uint32_t head[7] = {(uint32_t)prio, (uint32_t)iface, tg_str_out(k, file), (uint32_t)line, tg_str_out(k, function),
                        (uint32_t)err, tg_str_out(k, fmt)};
    va_list ap;
    va_copy(ap, arg);
    tg_asound_call(fn, head, 7, fmt, &ap, 1);
    va_end(ap);
}

static void tg_log_tramp(int prio, int iface, const char *file, int line, const char *function, int err, const char *fmt,
                         va_list arg)
{
    tg_log_common(tg_log_fn, prio, iface, file, line, function, err, fmt, arg);
}

static void tg_log_local_tramp(int prio, int iface, const char *file, int line, const char *function, int err,
                               const char *fmt, va_list arg)
{
    tg_log_common(tg_log_local_fn, prio, iface, file, line, function, err, fmt, arg);
}

uint64_t tgh_snd_lib_error_set_handler(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    tg_err_fn = tg_arg32(k, 0);
    int r = ((int (*)(void *))tg_asound_fn("snd_lib_error_set_handler"))(tg_err_fn ? (void *)tg_err_tramp : NULL);
    tg_i386_set_eax(c, (uint32_t)r);
    return tg_end(k, 0);
}

uint64_t tgh_snd_lib_error_set_local(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t old = tg_err_local_fn;
    tg_err_local_fn = tg_arg32(k, 0);
    ((void *(*)(void *))tg_asound_fn("snd_lib_error_set_local"))(tg_err_local_fn ? (void *)tg_err_local_tramp : NULL);
    tg_i386_set_eax(c, old);
    return tg_end(k, 0);
}

uint64_t tgh_snd_lib_log_set_handler(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t old = tg_log_fn;
    tg_log_fn = tg_arg32(k, 0);
    ((void *(*)(void *))tg_asound_fn("snd_lib_log_set_handler"))(tg_log_fn ? (void *)tg_log_tramp : NULL);
    tg_i386_set_eax(c, old);
    return tg_end(k, 0);
}

uint64_t tgh_snd_lib_log_set_local(rl_ctx *c, uint8_t *mem)
{
    tg_call kk, *k = &kk;
    tg_begin(k, c, mem);
    uint32_t old = tg_log_local_fn;
    tg_log_local_fn = tg_arg32(k, 0);
    ((void *(*)(void *))tg_asound_fn("snd_lib_log_set_local"))(tg_log_local_fn ? (void *)tg_log_local_tramp : NULL);
    tg_i386_set_eax(c, old);
    return tg_end(k, 0);
}
