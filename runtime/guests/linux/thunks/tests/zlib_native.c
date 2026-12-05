/**
 * @file zlib_native.c
 * @brief The oracle: the zlib scenario as a native i386 program against the
 * real i386 libz.so.1 (build with zig cc -target x86-linux-gnu).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <zlib.h>

_Static_assert(sizeof(void *) == 4, "build this for i386");

typedef uint32_t gaddr;

static gaddr galloc(size_t n)
{
    return (gaddr)(uintptr_t)calloc(1, n);
}

static uint8_t *gp(gaddr a)
{
    return (uint8_t *)(uintptr_t)a;
}

#define P(a) ((void *)(uintptr_t)(a))
#define ZS_SIZE ((uint32_t)sizeof(z_stream))
#define ZS_next_in offsetof(z_stream, next_in)
#define ZS_avail_in offsetof(z_stream, avail_in)
#define ZS_total_in offsetof(z_stream, total_in)
#define ZS_next_out offsetof(z_stream, next_out)
#define ZS_avail_out offsetof(z_stream, avail_out)
#define ZS_total_out offsetof(z_stream, total_out)
#define ZS_msg offsetof(z_stream, msg)
#define ZS_data_type offsetof(z_stream, data_type)
#define ZS_adler offsetof(z_stream, adler)
#define ZS_zalloc offsetof(z_stream, zalloc)
#define ZS_zfree offsetof(z_stream, zfree)
#define ZS_opaque offsetof(z_stream, opaque)

static uint32_t zc_zlibVersion(void) { return (uint32_t)(uintptr_t)zlibVersion(); }
static uint32_t zc_zError(uint32_t e) { return (uint32_t)(uintptr_t)zError((int)e); }
static uint32_t zc_get_crc_table(void) { return (uint32_t)(uintptr_t)get_crc_table(); }
static uint32_t zc_crc32(uint32_t c, gaddr b, uint32_t n) { return (uint32_t)crc32(c, P(b), n); }
static uint32_t zc_adler32(uint32_t c, gaddr b, uint32_t n) { return (uint32_t)adler32(c, P(b), n); }
static uint32_t zc_crc32_combine(uint32_t a, uint32_t b, uint32_t n) { return (uint32_t)crc32_combine(a, b, (z_off_t)n); }
static uint32_t zc_adler32_combine(uint32_t a, uint32_t b, uint32_t n) { return (uint32_t)adler32_combine(a, b, (z_off_t)n); }
static uint32_t zc_compressBound(uint32_t n) { return (uint32_t)compressBound(n); }
static uint32_t zc_compress2(gaddr d, gaddr dl, gaddr s, uint32_t n, uint32_t l) { return (uint32_t)compress2(P(d), P(dl), P(s), n, (int)l); }
static uint32_t zc_uncompress(gaddr d, gaddr dl, gaddr s, uint32_t n) { return (uint32_t)uncompress(P(d), P(dl), P(s), n); }
static uint32_t zc_deflateInit_(gaddr s, uint32_t l, gaddr v, uint32_t sz) { return (uint32_t)deflateInit_(P(s), (int)l, P(v), (int)sz); }
static uint32_t zc_deflateInit2_(gaddr s, uint32_t l, uint32_t m, uint32_t w, uint32_t ml, uint32_t st, gaddr v, uint32_t sz) { return (uint32_t)deflateInit2_(P(s), (int)l, (int)m, (int)w, (int)ml, (int)st, P(v), (int)sz); }
static uint32_t zc_deflateBound(gaddr s, uint32_t n) { return (uint32_t)deflateBound(P(s), n); }
static uint32_t zc_deflate(gaddr s, uint32_t f) { return (uint32_t)deflate(P(s), (int)f); }
static uint32_t zc_deflateEnd(gaddr s) { return (uint32_t)deflateEnd(P(s)); }
static uint32_t zc_deflateCopy(gaddr d, gaddr s) { return (uint32_t)deflateCopy(P(d), P(s)); }
static uint32_t zc_deflateParams(gaddr s, uint32_t l, uint32_t st) { return (uint32_t)deflateParams(P(s), (int)l, (int)st); }
static uint32_t zc_inflateInit_(gaddr s, gaddr v, uint32_t sz) { return (uint32_t)inflateInit_(P(s), P(v), (int)sz); }
static uint32_t zc_inflateInit2_(gaddr s, uint32_t w, gaddr v, uint32_t sz) { return (uint32_t)inflateInit2_(P(s), (int)w, P(v), (int)sz); }
static uint32_t zc_inflate(gaddr s, uint32_t f) { return (uint32_t)inflate(P(s), (int)f); }
static uint32_t zc_inflateEnd(gaddr s) { return (uint32_t)inflateEnd(P(s)); }

static uint32_t guest_zalloc(uint32_t opaque, uint32_t items, uint32_t size);
static void guest_zfree(uint32_t opaque, uint32_t p);

static voidpf native_alloc(voidpf op, uInt items, uInt size)
{
    return (voidpf)(uintptr_t)guest_zalloc((uint32_t)(uintptr_t)op, items, size);
}

static void native_free(voidpf op, voidpf p)
{
    guest_zfree((uint32_t)(uintptr_t)op, (uint32_t)(uintptr_t)p);
}

static uint32_t guest_alloc_fn(void) { return (uint32_t)(uintptr_t)native_alloc; }
static uint32_t guest_free_fn(void) { return (uint32_t)(uintptr_t)native_free; }

#include "zlib_scenario.h"

int main(void)
{
    scenario();
    return 0;
}
