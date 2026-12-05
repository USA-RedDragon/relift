/**
 * @file zlib_harness.c
 * @brief The zlib scenario on the host through the generated thunks: guest
 * data in i386 layout in a guest window, each call framed as an i386 cdecl
 * call on a guest stack and run by its thunk, which calls the host's 64-bit
 * libz.so.1. Until the x86 CPU layer exists this file stands in for it: it
 * defines the tg_i386_* register functions over a small register file.
 */
#include "harness.h"

extern const tg_lib tg_lib_z;

#define CALL(name, ...)                                                                            \
    ({                                                                                             \
        const uint32_t a_[] = {0, __VA_ARGS__};                                                    \
        harness_call(&tg_lib_z, name, a_ + 1, sizeof a_ / 4 - 1);                                \
    })

/** @brief The i386 z_stream layout, written out independently of the generator. */
#define ZS_SIZE 56u
#define ZS_next_in 0
#define ZS_avail_in 4
#define ZS_total_in 8
#define ZS_next_out 12
#define ZS_avail_out 16
#define ZS_total_out 20
#define ZS_msg 24
#define ZS_data_type 44
#define ZS_adler 48
#define ZS_zalloc 32
#define ZS_zfree 36
#define ZS_opaque 40

static uint32_t zc_zlibVersion(void) { return harness_call(&tg_lib_z, "zlibVersion", NULL, 0); }
static uint32_t zc_zError(uint32_t e) { return CALL("zError", e); }
static uint32_t zc_get_crc_table(void) { return harness_call(&tg_lib_z, "get_crc_table", NULL, 0); }
static uint32_t zc_crc32(uint32_t c, gaddr b, uint32_t n) { return CALL("crc32", c, b, n); }
static uint32_t zc_adler32(uint32_t c, gaddr b, uint32_t n) { return CALL("adler32", c, b, n); }
static uint32_t zc_crc32_combine(uint32_t a, uint32_t b, uint32_t n) { return CALL("crc32_combine", a, b, n); }
static uint32_t zc_adler32_combine(uint32_t a, uint32_t b, uint32_t n) { return CALL("adler32_combine", a, b, n); }
static uint32_t zc_compressBound(uint32_t n) { return CALL("compressBound", n); }
static uint32_t zc_compress2(gaddr d, gaddr dl, gaddr s, uint32_t n, uint32_t l) { return CALL("compress2", d, dl, s, n, l); }
static uint32_t zc_uncompress(gaddr d, gaddr dl, gaddr s, uint32_t n) { return CALL("uncompress", d, dl, s, n); }
static uint32_t zc_deflateInit_(gaddr s, uint32_t l, gaddr v, uint32_t sz) { return CALL("deflateInit_", s, l, v, sz); }
static uint32_t zc_deflateInit2_(gaddr s, uint32_t l, uint32_t m, uint32_t w, uint32_t ml, uint32_t st, gaddr v, uint32_t sz) { return CALL("deflateInit2_", s, l, m, w, ml, st, v, sz); }
static uint32_t zc_deflateBound(gaddr s, uint32_t n) { return CALL("deflateBound", s, n); }
static uint32_t zc_deflate(gaddr s, uint32_t f) { return CALL("deflate", s, f); }
static uint32_t zc_deflateEnd(gaddr s) { return CALL("deflateEnd", s); }
static uint32_t zc_deflateCopy(gaddr d, gaddr s) { return CALL("deflateCopy", d, s); }
static uint32_t zc_deflateParams(gaddr s, uint32_t l, uint32_t st) { return CALL("deflateParams", s, l, st); }
static uint32_t zc_inflateInit_(gaddr s, gaddr v, uint32_t sz) { return CALL("inflateInit_", s, v, sz); }
static uint32_t zc_inflateInit2_(gaddr s, uint32_t w, gaddr v, uint32_t sz) { return CALL("inflateInit2_", s, w, v, sz); }
static uint32_t zc_inflate(gaddr s, uint32_t f) { return CALL("inflate", s, f); }
static uint32_t zc_inflateEnd(gaddr s) { return CALL("inflateEnd", s); }

static uint32_t guest_zalloc(uint32_t opaque, uint32_t items, uint32_t size);
static void guest_zfree(uint32_t opaque, uint32_t p);

static uint32_t stand_in_alloc(rl_ctx *c, uint8_t *m)
{
    return guest_zalloc(harness_arg(c, m, 0), harness_arg(c, m, 1), harness_arg(c, m, 2));
}

static uint32_t stand_in_free(rl_ctx *c, uint8_t *m)
{
    guest_zfree(harness_arg(c, m, 0), harness_arg(c, m, 1));
    return 0;
}

static uint32_t guest_alloc_fn(void)
{
    static uint32_t a;
    return a ? a : (a = harness_guest(stand_in_alloc));
}

static uint32_t guest_free_fn(void)
{
    static uint32_t a;
    return a ? a : (a = harness_guest(stand_in_free));
}

#include "zlib_scenario.h"

int main(void)
{
    harness_init();
    scenario();
    return 0;
}
