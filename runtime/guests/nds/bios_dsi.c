/**
 * @file bios_dsi.c
 * @brief The DSi BIOS's own calls: SHA-1 (SWI 0x24 to 0x29), RSA (0x20 to
 * 0x23) and GetPitchTable as the DSi's ARM7 BIOS answers it.
 *
 * Fresh C from GBATEK ("BIOS SHA1 Functions (DSi only)", "BIOS RSA
 * Functions (DSi only)", "BIOS Function Summary"). The block compression of
 * SHA-1 and the modular exponentiation are Mbed TLS's (runtime/third_party/
 * mbedtls, Apache-2.0, configured by guests/nds/mbedtls_cfg); the 0x64-byte
 * SHA-1 structure, its fragment buffer and the padding follow GBATEK so a
 * program sees the same memory the console leaves. The RSA calls work on the
 * key the program passes in memory: a key that lies in the BIOS ROM is
 * refused, relift has no BIOS image and no keys.
 */
#include "bios_int.h"

#include <string.h>

#include "nds_int.h"

#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include <mbedtls/bignum.h>
#include <mbedtls/sha1.h>

/** @brief The size of an RSA block, key and signature in bytes (1024 bits). */
#define RSA_BYTES 128u
/** @brief The size of a SHA-1 digest in bytes. */
#define SHA1_BYTES 20u
/** @brief The offsets and size of the SHA-1 structure in guest memory. */
enum { ST_BITS = 0x14, ST_BUF = 0x1C, ST_FRAG = 0x5C, ST_SIZE = 0x60 };

/**
 * @brief GBATEK DSi NDS Mode: both processors revert to the original DS BIOS calls in compatibility mode.
 * coverage: nds/dsi bios.ndsmode
 */
bool nds_bios_dsi(const nds_bios_env *e)
{
    const nds_dsi *d = &e->m->dsi;
    return d->on && !(d->rom & (e->cpu == RL_NDS_ARM9 ? 0x2u : 0x200u));
}

/** @brief Whether the len bytes at a reach the BIOS ROM of the CPU; then *hit is the first address in it. */
static bool in_bios(const nds_bios_env *e, uint32_t a, uint32_t len, uint32_t *hit)
{
    if (len == 0)
        return false;
    uint64_t last = (uint64_t)a + len - 1u;
    if (e->cpu == RL_NDS_ARM9) {
        if (last < 0xFFFF0000u)
            return false;
        *hit = a > 0xFFFF0000u ? a : 0xFFFF0000u;
        return true;
    }
    if (a >= 0x10000u)
        return false;
    *hit = a;
    return true;
}

/** @brief Reads n bytes at a through the machine, by words when a is aligned. */
static void get_bytes(const nds_bios_env *e, uint32_t a, uint8_t *out, uint32_t n)
{
    uint32_t i = 0;
    if ((a & 3u) == 0) {
        for (; i + 4u <= n; i += 4u) {
            uint32_t v = nds_bios_ld(e, a + i, 4, i != 0);
            for (unsigned k = 0; k < 4; k++)
                out[i + k] = (uint8_t)(v >> (8 * k));
        }
    }
    for (; i < n; i++)
        out[i] = (uint8_t)nds_bios_ld(e, a + i, 1, false);
}

/** @brief Writes n bytes at a through the machine, by words when a is aligned. */
static void put_bytes(const nds_bios_env *e, uint32_t a, const uint8_t *in, uint32_t n)
{
    uint32_t i = 0;
    if ((a & 3u) == 0) {
        for (; i + 4u <= n; i += 4u) {
            uint32_t v = 0;
            for (unsigned k = 0; k < 4; k++)
                v |= (uint32_t)in[i + k] << (8 * k);
            nds_bios_st(e, a + i, 4, v, i != 0);
        }
    }
    for (; i < n; i++)
        nds_bios_st(e, a + i, 1, in[i], false);
}

/** @brief Stops the call: the program passed a pointer into the BIOS ROM, whose bytes relift does not have. */
static rl_nds_swi_status bios_data(rl_nds_bios_reset *out, uint32_t addr)
{
    /**
     * coverage: nds/dsi bios.rom.dsi
     */
    out->bios_addr = addr;
    return RL_NDS_SWI_BIOS_DATA;
}

/** @brief Where SHA-1 input comes from: the host or guest memory. */
typedef struct src {
    const nds_bios_env *e;
    const uint8_t *host;
    uint32_t addr;
} src;

static void src_take(src *s, uint8_t *out, uint32_t n)
{
    if (s->host) {
        memcpy(out, s->host, n);
        s->host += n;
    } else {
        get_bytes(s->e, s->addr, out, n);
        s->addr += n;
    }
}

/** @brief A SHA-1 structure in host memory: the console's 0x64-byte one without its callback. */
typedef struct sha1 {
    uint32_t h[5];
    uint64_t bits;
    uint8_t buf[64];
    uint32_t frag;
} sha1;

static const uint32_t sha1_iv[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void put_le32(uint8_t *p, uint32_t v)
{
    for (unsigned k = 0; k < 4; k++)
        p[k] = (uint8_t)(v >> (8 * k));
}

/** @brief SHA1_Default_Callback for one block: Mbed TLS's compression function. */
static void sha1_block(sha1 *s, const uint8_t b[64])
{
    mbedtls_sha1_context c;
    mbedtls_sha1_init(&c);
    memcpy(c.state, s->h, sizeof s->h);
    (void)mbedtls_internal_sha1_process(&c, b);
    memcpy(s->h, c.state, sizeof s->h);
    mbedtls_sha1_free(&c);
}

/** @brief SHA1_Update: len bytes from in, as GBATEK's pseudo code orders the fragment and the full blocks. */
static void sha1_update(sha1 *s, src *in, uint32_t len)
{
    s->bits += (uint64_t)len * 8u;
    if (s->frag && (uint64_t)s->frag + len >= 64u) {
        uint32_t n = 64u - s->frag;
        src_take(in, s->buf + s->frag, n);
        len -= n;
        sha1_block(s, s->buf);
        s->frag = 0;
    }
    uint8_t blk[64];
    for (; len >= 64u; len -= 64u) {
        src_take(in, blk, 64);
        sha1_block(s, blk);
    }
    if (len) {
        src_take(in, s->buf + s->frag, len);
        s->frag += len;
    }
}

static void sha1_init(sha1 *s)
{
    memcpy(s->h, sha1_iv, sizeof sha1_iv);
    s->bits = 0;
    s->frag = 0;
}

/** @brief SHA1_Finish: pads, hashes the length, restores the length counter and returns the digest. */
static void sha1_finish(sha1 *s, uint8_t out[SHA1_BYTES])
{
    uint64_t total = s->bits;
    uint8_t be[8], one = 0x80, zero = 0;
    for (unsigned i = 0; i < 8; i++)
        be[i] = (uint8_t)(total >> (56 - 8 * i));
    src x = {.host = &one};
    sha1_update(s, &x, 1);
    while (s->frag != 0x38u) {
        x = (src){.host = &zero};
        sha1_update(s, &x, 1);
    }
    x = (src){.host = be};
    sha1_update(s, &x, 8);
    s->bits = total;
    for (unsigned i = 0; i < 5; i++)
        for (unsigned k = 0; k < 4; k++)
            out[4 * i + k] = (uint8_t)(s->h[i] >> (24 - 8 * k));
}

/** @brief Loads the structure at a (state, length, fragment and its size). */
static void sha1_load(const nds_bios_env *e, sha1 *s, uint32_t a)
{
    uint8_t raw[ST_SIZE];
    get_bytes(e, a, raw, ST_SIZE);
    for (unsigned i = 0; i < 5; i++)
        s->h[i] = le32(raw + 4 * i);
    s->bits = (uint64_t)le32(raw + ST_BITS) | (uint64_t)le32(raw + ST_BITS + 4) << 32;
    memcpy(s->buf, raw + ST_BUF, 64);
    s->frag = le32(raw + ST_FRAG) & 63u;
}

/** @brief Stores the structure at a back, leaving the callback word alone. */
static void sha1_store(const nds_bios_env *e, const sha1 *s, uint32_t a)
{
    uint8_t raw[ST_SIZE];
    for (unsigned i = 0; i < 5; i++)
        put_le32(raw + 4 * i, s->h[i]);
    put_le32(raw + ST_BITS, (uint32_t)s->bits);
    put_le32(raw + ST_BITS + 4, (uint32_t)(s->bits >> 32));
    memcpy(raw + ST_BUF, s->buf, 64);
    put_le32(raw + ST_FRAG, s->frag);
    put_bytes(e, a, raw, ST_SIZE);
}

/** @brief SWI 0x24 SHA1_Init(r0 = struct): the start values, a zero length and an empty fragment. */
static void swi_sha1_init(const nds_bios_env *e, uint32_t r[4])
{
    /**
     * coverage: nds/dsi bios.swi.0x24
     */
    uint8_t raw[ST_BUF];
    for (unsigned i = 0; i < 5; i++)
        put_le32(raw + 4 * i, sha1_iv[i]);
    memset(raw + ST_BITS, 0, 8);
    put_bytes(e, r[0], raw, ST_BUF);
    nds_bios_st(e, r[0] + ST_FRAG, 4, 0, false);
}

/** @brief SWI 0x25 SHA1_Update(r0 = struct, r1 = src, r2 = len). */
static rl_nds_swi_status swi_sha1_update(const nds_bios_env *e, uint32_t r[4], rl_nds_bios_reset *out)
{
    /**
     * coverage: nds/dsi bios.swi.0x25
     */
    uint32_t hit;
    if (in_bios(e, r[1], r[2], &hit))
        return bios_data(out, hit);
    sha1 s;
    sha1_load(e, &s, r[0]);
    src in = {.e = e, .addr = r[1]};
    sha1_update(&s, &in, r[2]);
    sha1_store(e, &s, r[0]);
    return RL_NDS_SWI_OK;
}

/** @brief SWI 0x26 SHA1_Finish(r0 = dst, r1 = struct). */
static void swi_sha1_finish(const nds_bios_env *e, uint32_t r[4])
{
    /**
     * coverage: nds/dsi bios.swi.0x26
     */
    sha1 s;
    uint8_t digest[SHA1_BYTES];
    sha1_load(e, &s, r[1]);
    sha1_finish(&s, digest);
    sha1_store(e, &s, r[1]);
    put_bytes(e, r[0], digest, SHA1_BYTES);
}

/** @brief SWI 0x27 SHA1_Init_Update_Finish(r0 = dst, r1 = src, r2 = len); r0 = 1. */
static rl_nds_swi_status swi_sha1_all(const nds_bios_env *e, uint32_t r[4], rl_nds_bios_reset *out)
{
    /**
     * coverage: nds/dsi bios.swi.0x27
     */
    uint32_t hit;
    if (in_bios(e, r[1], r[2], &hit))
        return bios_data(out, hit);
    sha1 s;
    uint8_t digest[SHA1_BYTES];
    sha1_init(&s);
    src in = {.e = e, .addr = r[1]};
    sha1_update(&s, &in, r[2]);
    sha1_finish(&s, digest);
    put_bytes(e, r[0], digest, SHA1_BYTES);
    r[0] = 1;
    return RL_NDS_SWI_OK;
}

/** @brief SWI 0x28 SHA1_Compare_20_Bytes(r0 = a, r1 = b): r0 = 1 when equal, 0 when different or either is null. */
static rl_nds_swi_status swi_sha1_compare(const nds_bios_env *e, uint32_t r[4], rl_nds_bios_reset *out)
{
    /**
     * coverage: nds/dsi bios.swi.0x28
     */
    uint32_t hit;
    if (r[0] == 0 || r[1] == 0) {
        r[0] = 0;
        return RL_NDS_SWI_OK;
    }
    if (in_bios(e, r[0], SHA1_BYTES, &hit) || in_bios(e, r[1], SHA1_BYTES, &hit))
        return bios_data(out, hit);
    uint8_t a[SHA1_BYTES], b[SHA1_BYTES];
    get_bytes(e, r[0], a, SHA1_BYTES);
    get_bytes(e, r[1], b, SHA1_BYTES);
    r[0] = memcmp(a, b, SHA1_BYTES) == 0;
    return RL_NDS_SWI_OK;
}

/** @brief SWI 0x29 SHA1_Init_Update_Finish_Mess(r0 = dst, r1 = dstlen, r2 = src, r3 = srclen): GBATEK's chained hashes, with its carry. */
static rl_nds_swi_status swi_sha1_mess(const nds_bios_env *e, uint32_t r[4], rl_nds_bios_reset *out)
{
    /**
     * coverage: nds/dsi bios.swi.0x29
     */
    uint32_t dst = r[0], dstlen = r[1], hit;
    if (dst == 0) {
        r[0] = 1;
        return RL_NDS_SWI_OK;
    }
    if (r[2] == 0 && r[3] != 0) {
        r[0] = 0;
        return RL_NDS_SWI_OK;
    }
    if (in_bios(e, r[2], r[3], &hit))
        return bios_data(out, hit);
    sha1 s;
    uint8_t first[SHA1_BYTES], second[SHA1_BYTES];
    sha1_init(&s);
    src in = {.e = e, .addr = r[2]};
    sha1_update(&s, &in, r[3]);
    sha1_finish(&s, first);
    while (dstlen) {
        int i = 0x13;
        do {
            first[i] = (uint8_t)(first[i] + 1u);
            i--;
        } while (i >= 0 && first[i + 1] == 0x01);
        src again = {.host = first};
        sha1_update(&s, &again, SHA1_BYTES);
        sha1_finish(&s, second);
        uint32_t n = dstlen < SHA1_BYTES ? dstlen : SHA1_BYTES;
        put_bytes(e, dst, second, n);
        dst += n;
        dstlen -= n;
    }
    r[0] = 1;
    return RL_NDS_SWI_OK;
}

/** @brief out = in ^ 65537 mod key, all 128 bytes big-endian; false when the key is no usable modulus. */
static bool rsa_public(const uint8_t key[RSA_BYTES], const uint8_t in[RSA_BYTES], uint8_t out[RSA_BYTES])
{
    mbedtls_mpi a, ex, n, x;
    mbedtls_mpi_init(&a);
    mbedtls_mpi_init(&ex);
    mbedtls_mpi_init(&n);
    mbedtls_mpi_init(&x);
    bool ok = mbedtls_mpi_read_binary(&a, in, RSA_BYTES) == 0 && mbedtls_mpi_read_binary(&n, key, RSA_BYTES) == 0 &&
              mbedtls_mpi_lset(&ex, 0x10001) == 0 && mbedtls_mpi_exp_mod(&x, &a, &ex, &n, NULL) == 0 &&
              mbedtls_mpi_write_binary(&x, out, RSA_BYTES) == 0;
    mbedtls_mpi_free(&a);
    mbedtls_mpi_free(&ex);
    mbedtls_mpi_free(&n);
    mbedtls_mpi_free(&x);
    return ok;
}

/** @brief Reads the signature and the key, refusing a pointer into the BIOS ROM, and decrypts: false when the key fails. */
static rl_nds_swi_status rsa_block(const nds_bios_env *e, uint32_t src_a, uint32_t key_a, uint8_t blk[RSA_BYTES], bool *ok,
                                   rl_nds_bios_reset *out)
{
    uint32_t hit;
    if (in_bios(e, key_a, RSA_BYTES, &hit) || in_bios(e, src_a, RSA_BYTES, &hit))
        return bios_data(out, hit);
    uint8_t key[RSA_BYTES], sig[RSA_BYTES];
    get_bytes(e, src_a, sig, RSA_BYTES);
    get_bytes(e, key_a, key, RSA_BYTES);
    *ok = rsa_public(key, sig, blk);
    return RL_NDS_SWI_OK;
}

/** @brief SWI 0x20 RSA_Init_crypto_heap(r0 = heap_nfo, r1 = start, r2 = size): the rounded heap bounds, which the calls here do not use. */
static void swi_rsa_init(const nds_bios_env *e, uint32_t r[4])
{
    /**
     * coverage: nds/dsi bios.swi.0x20
     */
    uint32_t start = (r[1] + 3u) & ~3u, end = (r[1] + r[2]) & ~3u;
    nds_bios_st(e, r[0], 4, start, false);
    nds_bios_st(e, r[0] + 4u, 4, end, true);
    nds_bios_st(e, r[0] + 8u, 4, end - start, true);
}

/** @brief SWI 0x21 RSA_Decrypt(r0 = heap_nfo, r1 = ptr_nfo, r2 = len_dest): the block without its leading zero bytes at dst; r0 = 1 or 0. */
static rl_nds_swi_status swi_rsa_decrypt(const nds_bios_env *e, uint32_t r[4], rl_nds_bios_reset *out)
{
    /**
     * coverage: nds/dsi bios.swi.0x21
     */
    uint32_t dst = nds_bios_ld(e, r[1], 4, false), src_a = nds_bios_ld(e, r[1] + 4u, 4, true), key_a = nds_bios_ld(e, r[1] + 8u, 4, true);
    uint8_t blk[RSA_BYTES];
    bool ok;
    rl_nds_swi_status st = rsa_block(e, src_a, key_a, blk, &ok, out);
    if (st != RL_NDS_SWI_OK)
        return st;
    if (!ok) {
        r[0] = 0;
        return RL_NDS_SWI_OK;
    }
    unsigned skip = 0;
    while (skip < RSA_BYTES && blk[skip] == 0)
        skip++;
    put_bytes(e, dst, blk + skip, RSA_BYTES - skip);
    nds_bios_st(e, r[2], 4, RSA_BYTES - skip, false);
    r[0] = 1;
    return RL_NDS_SWI_OK;
}

/** @brief Removes the "00 01 FF.. 00" padding of blk (at least eight FF bytes): the data's offset, or false. */
static bool rsa_unpad(const uint8_t blk[RSA_BYTES], unsigned *off)
{
    if (blk[0] != 0 || blk[1] != 1)
        return false;
    unsigned i = 2;
    while (i < RSA_BYTES && blk[i] == 0xFF)
        i++;
    if (i - 2 < 8 || i >= RSA_BYTES || blk[i] != 0)
        return false;
    *off = i + 1;
    return true;
}

/** @brief The SHA-1 value of the five ASN.1 chunks (tags 30, 30, 06, 05, 04) in d: the contents of the first four are skipped. */
static bool openpgp_sha1(const uint8_t *d, unsigned n, const uint8_t **sha)
{
    unsigned p = 0;
    if (n < 2 || d[0] != 0x30)
        return false;
    p = 2;
    if (p + 2 > n || d[p] != 0x30)
        return false;
    p += 2;
    if (p + 2 > n || d[p] != 0x06)
        return false;
    p += 2u + d[p + 1];
    if (p + 2 > n || d[p] != 0x05)
        return false;
    p += 2;
    if (p + 2 > n || d[p] != 0x04 || d[p + 1] != SHA1_BYTES)
        return false;
    p += 2;
    if (p + SHA1_BYTES > n)
        return false;
    *sha = d + p;
    return true;
}

/** @brief SWI 0x22 and 0x23 (r0 = heap_nfo, r1 = dst, r2 = src, r3 = key): the unpadded data, or with openpgp the SHA-1 inside; r0 = 1 or 0. */
static rl_nds_swi_status swi_rsa_unpad(const nds_bios_env *e, uint32_t r[4], bool openpgp, rl_nds_bios_reset *out)
{
    /**
     * coverage: nds/dsi bios.swi.0x22 bios.swi.0x23
     */
    uint8_t blk[RSA_BYTES];
    bool ok;
    rl_nds_swi_status st = rsa_block(e, r[2], r[3], blk, &ok, out);
    if (st != RL_NDS_SWI_OK)
        return st;
    unsigned off = 0;
    const uint8_t *data = blk;
    unsigned len = 0;
    ok = ok && rsa_unpad(blk, &off);
    if (ok) {
        data = blk + off;
        len = RSA_BYTES - off;
        if (openpgp) {
            ok = openpgp_sha1(data, len, &data);
            len = SHA1_BYTES;
        }
    }
    if (ok)
        put_bytes(e, r[1], data, len);
    r[0] = ok ? 1u : 0u;
    return RL_NDS_SWI_OK;
}

rl_nds_swi_status nds_bios_dsi_swi(const nds_bios_env *e, unsigned number, uint32_t r[4], rl_nds_bios_reset *out)
{
    switch (number) {
    case 0x20:
        swi_rsa_init(e, r);
        return RL_NDS_SWI_OK;
    case 0x21:
        return swi_rsa_decrypt(e, r, out);
    case 0x22:
        return swi_rsa_unpad(e, r, false, out);
    case 0x23:
        return swi_rsa_unpad(e, r, true, out);
    case 0x24:
        swi_sha1_init(e, r);
        return RL_NDS_SWI_OK;
    case 0x25:
        return swi_sha1_update(e, r, out);
    case 0x26:
        swi_sha1_finish(e, r);
        return RL_NDS_SWI_OK;
    case 0x27:
        return swi_sha1_all(e, r, out);
    case 0x28:
        return swi_sha1_compare(e, r, out);
    default:
        return swi_sha1_mess(e, r, out);
    }
}

/**
 * coverage: nds/dsi bios.swi.changed
 */
rl_nds_swi_status nds_bios_dsi_pitch(uint32_t r[4])
{
    int32_t i = (int32_t)r[0];
    if (i >= 0 && i < 64) {
        r[0] = rl_nds_bios_sine((unsigned)i);
        return RL_NDS_SWI_OK;
    }
    if (i >= -0x46A && i < -0x46A + 0x300) {
        r[0] = rl_nds_bios_pitch((unsigned)(i + 0x46A));
        return RL_NDS_SWI_OK;
    }
    r[0] = 0;
    return RL_NDS_SWI_UNKNOWN_RESULT;
}
