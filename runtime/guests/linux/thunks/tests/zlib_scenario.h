/**
 * @file zlib_scenario.h
 * @brief One zlib workload, built two ways: natively for i386 against the
 * real i386 libz (zlib_native.c), and on the host calling the generated
 * thunks with i386 data in a guest window (zlib_harness.c). Both print the
 * same report; the test compares them byte for byte.
 *
 * The includer defines gaddr (a guest address), galloc, gp (guest address
 * to host pointer), the z_stream offsets ZS_* and the zc_* calls, each
 * taking and returning 32-bit guest values the way i386 code passes them,
 * and guest_alloc_fn and guest_free_fn: guest addresses of functions that
 * call guest_zalloc and guest_zfree (the stream's allocator callbacks).
 */
#include <stdio.h>
#include <string.h>

static uint32_t r32(gaddr a)
{
    uint32_t v;
    memcpy(&v, gp(a), 4);
    return v;
}

static void w32(gaddr a, uint32_t v)
{
    memcpy(gp(a), &v, 4);
}

static uint32_t sum(gaddr a, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ gp(a)[i]) * 16777619u;
    return h;
}

static gaddr gstr(const char *s)
{
    size_t n = strlen(s) + 1;
    gaddr a = galloc(n);
    memcpy(gp(a), s, n);
    return a;
}

static const char *cstr(uint32_t a)
{
    return a ? (const char *)gp(a) : "(null)";
}

/**
 * @brief Counts of the allocator callbacks. The byte total is not reported:
 * zlib's internal state holds pointers, so the host's 64-bit zlib asks for
 * more than the i386 one, which is the host library's behavior, not the
 * thunks'.
 */
static uint32_t zalloc_calls, zalloc_bytes, zfree_calls, zbad_opaque;
static const uint32_t ZOPAQUE = 0x5eed;

/** @brief The guest's allocator for zlib: counts and allocates in guest memory. */
static uint32_t guest_zalloc(uint32_t opaque, uint32_t items, uint32_t size)
{
    zalloc_calls++;
    zalloc_bytes += items * size;
    zbad_opaque += opaque != ZOPAQUE;
    return galloc((size_t)items * size);
}

/** @brief The guest's free for zlib: counts. */
static void guest_zfree(uint32_t opaque, uint32_t p)
{
    zfree_calls++;
    zbad_opaque += opaque != ZOPAQUE || p == 0;
}

/** @brief Deflates src in small pieces through strm; returns the output size. */
static uint32_t pump(gaddr strm, gaddr src, uint32_t n, gaddr dst, uint32_t cap, int deflating)
{
    uint32_t fed = 0, steps = 0;
    int r = 0;
    for (;;) {
        if (r32(strm + ZS_avail_in) == 0 && fed < n) {
            uint32_t piece = n - fed < 3000 ? n - fed : 3000;
            w32(strm + ZS_next_in, src + fed);
            w32(strm + ZS_avail_in, piece);
            fed += piece;
        }
        uint32_t done = r32(strm + ZS_total_out);
        uint32_t room = cap - done < 1000 ? cap - done : 1000;
        w32(strm + ZS_next_out, dst + done);
        w32(strm + ZS_avail_out, room);
        int flush = fed == n ? 4 : 0;
        r = deflating ? (int)zc_deflate(strm, (uint32_t)flush) : (int)zc_inflate(strm, 0);
        steps++;
        if (r == 1 || r < 0 || steps > 100000)
            break;
    }
    printf("  %s: r=%d steps=%u total_in=%u total_out=%u adler=%08x data_type=%u msg=%s\n",
           deflating ? "deflate" : "inflate", r, steps, r32(strm + ZS_total_in),
           r32(strm + ZS_total_out), r32(strm + ZS_adler), r32(strm + ZS_data_type),
           cstr(r32(strm + ZS_msg)));
    return r32(strm + ZS_total_out);
}

static void scenario(void)
{
    printf("zlibVersion %s\n", cstr(zc_zlibVersion()));
    printf("zError(-3) %s\n", cstr(zc_zError((uint32_t)-3)));
    gaddr tab = zc_get_crc_table();
    printf("crc table [1]=%08x [255]=%08x\n", r32(tab + 4), r32(tab + 1020));

    uint32_t n = 70000;
    gaddr src = galloc(n);
    for (uint32_t i = 0; i < n; i++)
        gp(src)[i] = (uint8_t)("the quick brown fox "[i % 20] ^ ((i / 997) & 3));
    uint32_t c1 = zc_crc32(0, src, 30000), c2 = zc_crc32(0, src + 30000, n - 30000);
    uint32_t a1 = zc_adler32(1, src, 30000), a2 = zc_adler32(1, src + 30000, n - 30000);
    printf("crc32 %08x adler32 %08x\n", zc_crc32(0, src, n), zc_adler32(1, src, n));
    printf("crc32_combine %08x adler32_combine %08x\n", zc_crc32_combine(c1, c2, n - 30000),
           zc_adler32_combine(a1, a2, n - 30000));
    printf("crc32(NULL) %08x\n", zc_crc32(0, 0, 0));

    uint32_t bound = zc_compressBound(n);
    printf("compressBound %u\n", bound);
    gaddr dst = galloc(bound), dlen = galloc(4);
    w32(dlen, bound);
    int r = (int)zc_compress2(dst, dlen, src, n, 9);
    uint32_t clen = r32(dlen);
    printf("compress2 r=%d len=%u sum=%08x\n", r, clen, sum(dst, clen));
    gaddr back = galloc(n), blen = galloc(4);
    w32(blen, n);
    r = (int)zc_uncompress(back, blen, dst, clen);
    printf("uncompress r=%d len=%u same=%d\n", r, r32(blen), memcmp(gp(back), gp(src), n) == 0);
    w32(blen, 10);
    r = (int)zc_uncompress(back, blen, dst, clen);
    printf("uncompress short r=%d len=%u\n", r, r32(blen));

    gaddr ver = gstr("1.3.2");
    gaddr strm = galloc(ZS_SIZE);
    r = (int)zc_deflateInit2_(strm, 6, 8, 31, 8, 0, ver, ZS_SIZE);
    printf("deflateInit2_ r=%d msg=%s bound=%u\n", r, cstr(r32(strm + ZS_msg)), zc_deflateBound(strm, n));
    gaddr gz = galloc(bound + 64);
    uint32_t gzlen = pump(strm, src, n, gz, bound + 64, 1);
    printf("  gzip sum=%08x\n", sum(gz, gzlen));
    printf("deflateEnd r=%d\n", (int)zc_deflateEnd(strm));

    gaddr is = galloc(ZS_SIZE);
    r = (int)zc_inflateInit2_(is, 47, ver, ZS_SIZE);
    printf("inflateInit2_ r=%d\n", r);
    gaddr out = galloc(n);
    uint32_t olen = pump(is, gz, gzlen, out, n, 0);
    printf("  inflated %u same=%d\n", olen, olen == n && memcmp(gp(out), gp(src), n) == 0);
    printf("inflateEnd r=%d\n", (int)zc_inflateEnd(is));

    gaddr bad = gstr("this is not zlib data at all");
    gaddr bs = galloc(ZS_SIZE);
    r = (int)zc_inflateInit_(bs, ver, ZS_SIZE);
    w32(bs + ZS_next_in, bad);
    w32(bs + ZS_avail_in, 28);
    w32(bs + ZS_next_out, out);
    w32(bs + ZS_avail_out, 100);
    r = (int)zc_inflate(bs, 0);
    printf("inflate bad r=%d msg=%s total_in=%u\n", r, cstr(r32(bs + ZS_msg)), r32(bs + ZS_total_in));
    zc_inflateEnd(bs);

    gaddr cs = galloc(ZS_SIZE);
    w32(cs + ZS_zalloc, guest_alloc_fn());
    w32(cs + ZS_zfree, guest_free_fn());
    w32(cs + ZS_opaque, ZOPAQUE);
    r = (int)zc_deflateInit_(cs, 9, ver, ZS_SIZE);
    printf("deflateInit_ with guest allocator r=%d calls=%u bytes>0 %d\n", r, zalloc_calls, zalloc_bytes > 0);
    printf("  zalloc field kept %d\n", r32(cs + ZS_zalloc) == guest_alloc_fn());
    gaddr co = galloc(bound + 64);
    uint32_t colen = pump(cs, src, n, co, bound + 64, 1);
    printf("  sum=%08x\n", sum(co, colen));
    r = (int)zc_deflateEnd(cs);
    printf("deflateEnd r=%d zalloc=%u zfree=%u bad=%u\n", r, zalloc_calls, zfree_calls, zbad_opaque);

    gaddr sa = galloc(ZS_SIZE), sb = galloc(ZS_SIZE);
    zc_deflateInit_(sa, 1, ver, ZS_SIZE);
    w32(sa + ZS_next_in, src);
    w32(sa + ZS_avail_in, 20000);
    gaddr oa = galloc(bound), ob = galloc(bound);
    w32(sa + ZS_next_out, oa);
    w32(sa + ZS_avail_out, bound);
    zc_deflate(sa, 0);
    r = (int)zc_deflateCopy(sb, sa);
    printf("deflateCopy r=%d\n", r);
    uint32_t done = r32(sa + ZS_total_out);
    memcpy(gp(ob), gp(oa), done);
    w32(sb + ZS_next_out, ob + done);
    zc_deflateParams(sb, 9, 0);
    for (int s = 0; s < 2; s++) {
        gaddr st = s ? sb : sa;
        w32(st + ZS_next_in, src + 20000);
        w32(st + ZS_avail_in, n - 20000);
        r = (int)zc_deflate(st, 4);
        uint32_t t = r32(st + ZS_total_out);
        printf("  stream %c r=%d total_out=%u sum=%08x\n", 'a' + s, r, t, sum(s ? ob : oa, t));
        zc_deflateEnd(st);
    }
}
