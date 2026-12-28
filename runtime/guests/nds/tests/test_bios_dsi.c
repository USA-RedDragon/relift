/**
 * @file test_bios_dsi.c
 * @brief The DSi BIOS calls in DSi mode: SHA-1 (SWI 0x24 to 0x29) against the FIPS 180 vectors and an independent
 * model of GBATEK's chained "Mess" hash, RSA (0x20 to 0x23) with a throwaway 1024-bit test key generated for these
 * tests (no console key), the refusal of a key in the BIOS ROM, IntrWait's IE2 check word, GetPitchTable, and the DS
 * mode keeping its old numbers.
 */
#include "ndst.h"

#include <string.h>

#include "bios.h"
#include "nds_int.h"

/** @brief The 32-bit word of the tests. */
typedef uint32_t u32;

#define SCFG_ROM 0x04004000u
#define RAM 0x02100000u

/**
 * @brief A synthetic 1024-bit RSA public key GENERATED for these tests (a one-off script with a fixed random seed; the
 * private half was discarded), and signatures over test blocks made with it. No console key or console-derived value.
 */
static const char test_key_generated_1024[] =
    "d134e505273082702c8ca84cad6bedd10a489f3683677406c85a9117e5ba2e18"
    "36075e3246929b5744f2a513bb63cdbb04233c3bbd3742224900d257a8474f8e"
    "dfd4c291ef77e99b7c76d7119414f52a28a6f4c4ff2727584ec77effa4e1c2e4"
    "6dcc99b5b99664a50e9fc50e532ac063aabd4462f955a49786e2c71cae51bd03";
/** @brief A signature over "00 01 FF.. 00" and the SHA-1 of "abc". */
static const char sig_plain_hex[] =
    "947b116192a7b9b1097ed1105856e10abceb286f1b56aa4dd130000b114d0d55"
    "dca774044f14d3ef33ce3df1ffa6f2f21f7b4ae85cdcfebeba1d1de219b3437b"
    "b0aa6943dd418a7f9469598eff5c20cb10e1000932f44170f5db484749d23c24"
    "8796b61bd5c4d8278162f08988c9d3ab106218a91735351f048f8fcdf50c2468";
/** @brief A signature over the same padding and the five-chunk OpenPGP SHA-1 header of "abc". */
static const char sig_pgp_hex[] =
    "a26315ff00b503034c3d1f9d09d0bd25901bb1031e44e50b96d06d269d4cf610"
    "73492e51a464acf806a602f76d3fec5e6855e08ce022a278f624516be88955f8"
    "ba69b5d608f100ac7c53786f85010816b4c3ac0d64a1bc99200c317e9b418982"
    "59198bc5d6911b059a268d5fc7e4a4a335948f9049744179af481602cbd7d947";
/** @brief A signature over 00 00 followed by 126 bytes (i * 7 + 3). */
static const char sig_raw_hex[] =
    "55cfbe569c8f310170e6a28da0a932c5ecbddc3d3e92f7883fbd85da8d66235f"
    "48a5a1704b0686af5cb08ba7570958f605a99078ee3e30a9201e572574893e19"
    "09e02ff84f952dbe16cdf067411ed23cc595104e6fc0a41d22a015e3802b1e9f"
    "e8fba44ba822a7bef79c532cd5c58721f92929766278c6ff14ca30a6d9e29576";
/** @brief A signature over a block that starts 00 02 instead of 00 01. */
static const char sig_badpad_hex[] =
    "75488d226fbbfbb3f79ec59a02cd4169349297f9972c6f3fcfbe87f4e323820c"
    "7452d2c296bcb340e5d07083426698985b22bddb04b43fcbedeb59f016b7d417"
    "8d3625d30784d71d433455fde8f0a5868d5b9e224fc7fbef4db6801b575d5232"
    "8997b01809f54334c17e7adf5130b17c58e51489d1b4b58be84248f18ba56fca";

/** @brief One call of SWI n on cpu; the other CPU's clock is moved far ahead so timed accesses never wait. */
static rl_nds_swi_status call(ndst *t, unsigned cpu, unsigned n, u32 r[4], rl_nds_bios_hooks *hooks, rl_nds_bios_reset *reset)
{
    ndst_to(t, cpu == RL_NDS_ARM9 ? RL_NDS_ARM7 : RL_NDS_ARM9, rl_sched_now(t->k[cpu]) + (1ull << 40));
    return rl_nds_bios_swi(t->m, cpu, n, r, hooks, reset);
}

static ndst *dsi(void)
{
    ndst *t = ndst_new();
    rl_nds_set_dsi(t->m, true);
    return t;
}

static rl_nds_swi_status swi9(ndst *t, unsigned n, u32 r[4], rl_nds_bios_reset *reset)
{
    return call(t, RL_NDS_ARM9, n, r, NULL, reset);
}

static void poke(ndst *t, u32 a, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        w9(t, a + (u32)i, 1, b[i]);
}

static void peek(ndst *t, u32 a, void *p, size_t n)
{
    uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        b[i] = (uint8_t)r9(t, a + (u32)i, 1);
}

static unsigned hexv(char c) { return (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10); }

static void unhex(const char *h, uint8_t *out)
{
    for (size_t i = 0; h[i]; i += 2)
        out[i / 2] = (uint8_t)(hexv(h[i]) << 4 | hexv(h[i + 1]));
}

static bool digest_is(ndst *t, u32 a, const char *hex)
{
    uint8_t want[20], got[20];
    unhex(hex, want);
    peek(t, a, got, 20);
    return memcmp(want, got, 20) == 0;
}

static const char ABC_SHA1[] = "a9993e364706816aba3e25717850c26c9cd0d89d";

static u32 ignored_lz_callback(void *user, u32 fn, const u32 args[4])
{
    return r9(user, args[0], fn == 0 ? 4 : 1);
}

TEST(dsi_bios_ignores_reserved_calls_and_mirrors_their_numbers)
{
    ndst *t = dsi();
    rl_nds_bios_hooks hooks = {.call = ignored_lz_callback, .user = t};
    const u32 original[] = {RAM, RAM + 0x20, 0x12345678u, RAM + 0x100};
    const unsigned ignored[] = {0x12, 0x2B, 0x52, 0x6B, 0x92, 0xEB};
    w9(t, RAM, 4, 0x00000210u);
    w9(t, RAM + 4, 4, 0x00BBAA00u);
    w9(t, original[3] + 8, 4, 1);
    w9(t, original[1], 2, 0xCDEFu);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        for (unsigned i = 0; i < sizeof ignored / sizeof ignored[0]; i++) {
            u32 r[4];
            memcpy(r, original, sizeof r);
            CHECK_EQ(call(t, cpu, ignored[i], r, &hooks, NULL), RL_NDS_SWI_OK);
            CHECK(memcmp(r, original, sizeof r) == 0);
            CHECK_EQ(r9(t, original[1], 2), 0xCDEFu);
        }
    }
    rl_nds_set_dsi(t->m, false);
    u32 r[4];
    memcpy(r, original, sizeof r);
    CHECK_EQ(swi9(t, 0x2B, r, NULL), RL_NDS_SWI_INVALID);
    CHECK_EQ(call(t, RL_NDS_ARM9, 0x12, r, &hooks, NULL), RL_NDS_SWI_OK);
    CHECK_EQ(r9(t, original[1], 2), 0xBBAAu);
}

TEST(dsi_bios_callback_lz77_swi_01_writes_odd_byte_tail)
{
    ndst *t = dsi();
    rl_nds_bios_hooks hooks = {.call = ignored_lz_callback, .user = t};
    w9(t, RAM, 4, 0x00000310u);
    w9(t, RAM + 4, 4, 0xCCBBAA00u);
    w9(t, RAM + 0x108, 4, 1);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        u32 r[4] = {RAM, RAM + 0x20, 0, RAM + 0x100};
        w9(t, r[1], 4, 0xDEADBEEFu);
        CHECK_EQ(call(t, cpu, 0x01, r, &hooks, NULL), RL_NDS_SWI_OK);
        CHECK_EQ(r[0], 3);
        CHECK_EQ(r9(t, RAM + 0x20, 4), 0xDECCBBAAu);
    }
}

TEST(dsi_bios_undefined_calls_hang_instead_of_using_the_ds_table)
{
    ndst *t = dsi();
    const unsigned undefined[] = {0x00, 0x0A, 0x0F, 0x2A, 0x2C, 0x7F, 0xC0};
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        for (unsigned i = 0; i < sizeof undefined / sizeof undefined[0]; i++) {
            u32 r[4] = {0};
            rl_nds_bios_reset reset;
            CHECK_EQ(call(t, cpu, undefined[i], r, NULL, &reset), RL_NDS_SWI_HANG);
        }
    }
}

TEST(ds_mode_has_no_rsa_or_sha1_calls_and_keeps_its_numbers)
{
    ndst *t = ndst_new();
    rl_nds_bios_reset reset;
    static const unsigned numbers[] = {0x02, 0x19, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x64};
    for (unsigned i = 0; i < sizeof numbers / sizeof *numbers; i++) {
        u32 r[4] = {RAM, RAM, 0, 0};
        CHECK_EQ(swi9(t, numbers[i], r, &reset), RL_NDS_SWI_INVALID);
        CHECK_EQ(call(t, RL_NDS_ARM7, numbers[i], r, NULL, &reset), RL_NDS_SWI_INVALID);
    }
    u32 r[4] = {5, 0, 0, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x1B, r, NULL, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r[0], rl_nds_bios_pitch(5));
}

TEST(dsi_sha1_of_the_fips_vectors)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    poke(t, RAM, "abc", 3);
    u32 r[4] = {RAM + 0x1000u, RAM, 3, 0};
    CHECK_EQ(swi9(t, 0x27, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r[0], 1);
    CHECK(digest_is(t, RAM + 0x1000u, ABC_SHA1));
    const char *m448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    poke(t, RAM, m448, strlen(m448));
    u32 r2[4] = {RAM + 0x1000u, RAM, (u32)strlen(m448), 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x27, r2, NULL, &reset), RL_NDS_SWI_OK);
    CHECK(digest_is(t, RAM + 0x1000u, "84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
}

TEST(dsi_sha1_init_update_finish_of_a_million_a_in_odd_pieces)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    const u32 st = RAM, buf = RAM + 0x1000u, out = RAM + 0x4000u;
    uint8_t a[1000];
    memset(a, 'a', sizeof a);
    poke(t, buf, a, sizeof a);
    poke(t, buf + 0x1001u + 1000u, a, sizeof a);
    u32 r[4] = {st, 0, 0, 0};
    CHECK_EQ(swi9(t, 0x24, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r9(t, st, 4), 0x67452301u);
    CHECK_EQ(r9(t, st + 0x10, 4), 0xC3D2E1F0u);
    CHECK_EQ(r9(t, st + 0x14, 4), 0);
    CHECK_EQ(r9(t, st + 0x5C, 4), 0);
    for (unsigned i = 0; i < 1000; i++) {
        u32 s[4] = {st, i & 1u ? buf + 0x1001u + 1000u : buf, 1000, 0};
        CHECK_EQ(swi9(t, 0x25, s, &reset), RL_NDS_SWI_OK);
        if (i == 0) {
            CHECK_EQ(r9(t, st + 0x14, 4), 8000);
            CHECK_EQ(r9(t, st + 0x5C, 4), 1000 % 64);
            CHECK_EQ(r9(t, st + 0x1C, 1), 'a');
        }
    }
    CHECK_EQ(r9(t, st + 0x14, 4), 8000000u);
    u32 f[4] = {out, st, 0, 0};
    CHECK_EQ(swi9(t, 0x26, f, &reset), RL_NDS_SWI_OK);
    CHECK(digest_is(t, out, "34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
    CHECK_EQ(r9(t, st + 0x14, 4), 8000000u);
}

TEST(dsi_sha1_update_merges_a_fragment_with_new_data)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    const u32 st = RAM, buf = RAM + 0x1000u, out = RAM + 0x4000u;
    poke(t, buf, "abc", 3);
    u32 r[4] = {st, 0, 0, 0};
    CHECK_EQ(swi9(t, 0x24, r, &reset), RL_NDS_SWI_OK);
    for (unsigned i = 0; i < 3; i++) {
        u32 s[4] = {st, buf + i, 1, 0};
        CHECK_EQ(swi9(t, 0x25, s, &reset), RL_NDS_SWI_OK);
        CHECK_EQ(r9(t, st + 0x5C, 4), i + 1);
        CHECK_EQ(r9(t, st + 0x1C + i, 1), (u32)"abc"[i]);
    }
    u32 f[4] = {out, st, 0, 0};
    CHECK_EQ(swi9(t, 0x26, f, &reset), RL_NDS_SWI_OK);
    CHECK(digest_is(t, out, ABC_SHA1));
}

TEST(dsi_sha1_compare_and_mess)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    uint8_t d[20];
    unhex(ABC_SHA1, d);
    poke(t, RAM, d, 20);
    poke(t, RAM + 0x100u, d, 20);
    u32 r[4] = {RAM, RAM + 0x100u, 0, 0};
    CHECK_EQ(swi9(t, 0x28, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r[0], 1);
    w9(t, RAM + 0x100u + 19u, 1, d[19] ^ 1u);
    u32 r2[4] = {RAM, RAM + 0x100u, 0, 0};
    CHECK_EQ(swi9(t, 0x28, r2, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r2[0], 0);
    u32 r3[4] = {0, RAM, 0, 0};
    CHECK_EQ(swi9(t, 0x28, r3, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r3[0], 0);

    poke(t, RAM + 0x200u, "abc", 3);
    u32 m[4] = {RAM + 0x300u, 45, RAM + 0x200u, 3};
    CHECK_EQ(swi9(t, 0x29, m, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(m[0], 1);
    uint8_t got[45], want[45];
    unhex("61fe4c10c48a8312881b3a8b88ed811060e27e978d331ae80294c2f6047bdbeb8dcf5f45c2800b34f4cecbebc4", want);
    peek(t, RAM + 0x300u, got, 45);
    CHECK(memcmp(got, want, 45) == 0);
    CHECK_EQ(r9(t, RAM + 0x300u + 45u, 1), 0);

    u32 c[4] = {RAM + 0x400u, 20, RAM + 0x500u, 8};
    poke(t, RAM + 0x500u, "carry137", 8);
    CHECK_EQ(swi9(t, 0x29, c, &reset), RL_NDS_SWI_OK);
    CHECK(digest_is(t, RAM + 0x400u, "0736d081f1612e14f5d4da53ec046a4d14f5a87d"));
    u32 z[4] = {0, 20, RAM, 3};
    CHECK_EQ(swi9(t, 0x29, z, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(z[0], 1);
    u32 n[4] = {RAM + 0x600u, 20, 0, 3};
    CHECK_EQ(swi9(t, 0x29, n, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(n[0], 0);
}

/** @brief Puts the test key at RAM and a signature at RAM + 0x100. */
static void place(ndst *t, const char *sig_hex)
{
    uint8_t key[128], sig[128];
    unhex(test_key_generated_1024, key);
    unhex(sig_hex, sig);
    poke(t, RAM, key, 128);
    poke(t, RAM + 0x100u, sig, 128);
}

TEST(dsi_rsa_init_sets_the_heap_bounds)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    u32 r[4] = {RAM, RAM + 0x1003u, 0x1000, 0};
    CHECK_EQ(swi9(t, 0x20, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r9(t, RAM, 4), RAM + 0x1004u);
    CHECK_EQ(r9(t, RAM + 4u, 4), RAM + 0x2000u);
    CHECK_EQ(r9(t, RAM + 8u, 4), 0xFFCu);
}

TEST(dsi_rsa_decrypt_strips_leading_zero_bytes)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    place(t, sig_raw_hex);
    w9(t, RAM + 0x200u, 4, RAM + 0x400u);
    w9(t, RAM + 0x204u, 4, RAM + 0x100u);
    w9(t, RAM + 0x208u, 4, RAM);
    u32 r[4] = {RAM + 0x1000u, RAM + 0x200u, RAM + 0x300u, 0};
    CHECK_EQ(swi9(t, 0x21, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r[0], 1);
    CHECK_EQ(r9(t, RAM + 0x300u, 4), 126);
    CHECK_EQ(r9(t, RAM + 0x400u, 1), 0x03);
    CHECK_EQ(r9(t, RAM + 0x400u + 1u, 1), 0x0A);
    CHECK_EQ(r9(t, RAM + 0x400u + 125u, 1), 0x6E);
    place(t, sig_plain_hex);
    u32 p[4] = {RAM + 0x1000u, RAM + 0x200u, RAM + 0x300u, 0};
    CHECK_EQ(swi9(t, 0x21, p, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r9(t, RAM + 0x300u, 4), 127);
    CHECK_EQ(r9(t, RAM + 0x400u, 1), 0x01);
}

TEST(dsi_rsa_decrypt_unpad_gives_the_sha1_and_refuses_bad_padding)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    place(t, sig_plain_hex);
    u32 r[4] = {RAM + 0x1000u, RAM + 0x400u, RAM + 0x100u, RAM};
    CHECK_EQ(swi9(t, 0x22, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r[0], 1);
    CHECK(digest_is(t, RAM + 0x400u, ABC_SHA1));
    CHECK_EQ(r9(t, RAM + 0x400u + 20u, 1), 0);
    place(t, sig_badpad_hex);
    u32 b[4] = {RAM + 0x1000u, RAM + 0x500u, RAM + 0x100u, RAM};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x22, b, NULL, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(b[0], 0);
    CHECK_EQ(r9(t, RAM + 0x500u, 4), 0);
    place(t, sig_plain_hex);
    w9(t, RAM + 0x10u, 1, r9(t, RAM + 0x10u, 1) ^ 0x40u);
    u32 k[4] = {RAM + 0x1000u, RAM + 0x600u, RAM + 0x100u, RAM};
    CHECK_EQ(swi9(t, 0x22, k, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(k[0], 0);
}

TEST(dsi_rsa_openpgp_sha1_reads_the_five_chunks)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    place(t, sig_pgp_hex);
    u32 r[4] = {RAM + 0x1000u, RAM + 0x400u, RAM + 0x100u, RAM};
    CHECK_EQ(swi9(t, 0x23, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r[0], 1);
    CHECK(digest_is(t, RAM + 0x400u, ABC_SHA1));
    place(t, sig_plain_hex);
    u32 p[4] = {RAM + 0x1000u, RAM + 0x500u, RAM + 0x100u, RAM};
    CHECK_EQ(swi9(t, 0x23, p, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(p[0], 0);
    CHECK_EQ(r9(t, RAM + 0x500u, 4), 0);
}

TEST(dsi_rsa_with_a_key_in_the_bios_rom_stops_naming_the_address)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset = {0};
    place(t, sig_plain_hex);
    u32 r[4] = {RAM + 0x1000u, RAM + 0x400u, RAM + 0x100u, 0xFFFF87F4u};
    CHECK_EQ(swi9(t, 0x22, r, &reset), RL_NDS_SWI_BIOS_DATA);
    CHECK_EQ(reset.bios_addr, 0xFFFF87F4u);
    CHECK_EQ(r9(t, RAM + 0x400u, 4), 0);
    u32 o[4] = {RAM + 0x1000u, RAM + 0x400u, RAM + 0x100u, 0xFFFEFFF0u};
    CHECK_EQ(swi9(t, 0x23, o, &reset), RL_NDS_SWI_BIOS_DATA);
    CHECK_EQ(reset.bios_addr, 0xFFFF0000u);
    w9(t, RAM + 0x200u, 4, RAM + 0x400u);
    w9(t, RAM + 0x204u, 4, RAM + 0x100u);
    w9(t, RAM + 0x208u, 4, 0x00000100u);
    u32 d[4] = {RAM + 0x1000u, RAM + 0x200u, RAM + 0x300u, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x21, d, NULL, &reset), RL_NDS_SWI_BIOS_DATA);
    CHECK_EQ(reset.bios_addr, 0x100u);
    u32 s[4] = {RAM + 0x400u, 0x0000FFF0u, 32, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x27, s, NULL, &reset), RL_NDS_SWI_BIOS_DATA);
    CHECK_EQ(reset.bios_addr, 0xFFF0u);
}

TEST(dsi_calls_follow_scfg_rom_and_mirror_above_0x40)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    u32 r[4] = {RAM, 0, 0, 0};
    CHECK_EQ(swi9(t, 0x64, r, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r9(t, RAM, 4), 0x67452301u);
    w7(t, SCFG_ROM, 4, 0x200);
    u32 q[4] = {RAM, 0, 0, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x24, q, NULL, &reset), RL_NDS_SWI_INVALID);
    u32 s[4] = {RAM, 0, 0, 0};
    CHECK_EQ(swi9(t, 0x24, s, &reset), RL_NDS_SWI_OK);
}

/** @brief The interrupt window of the DSi ARM7 tests: acknowledges IF and ORs the bits into the two check words. */
static uint32_t g_or_old, g_or_new;

static bool dsi_handler(void *user)
{
    ndst *t = user;
    uint32_t iflag = rl_nds_read(t->m, RL_NDS_ARM7, 0x04000214u, 4);
    if (!iflag)
        return false;
    rl_nds_write(t->m, RL_NDS_ARM7, 0x04000214u, 4, iflag);
    rl_nds_write(t->m, RL_NDS_ARM7, 0x0380FFF8u, 4, rl_nds_read(t->m, RL_NDS_ARM7, 0x0380FFF8u, 4) | g_or_old);
    rl_nds_write(t->m, RL_NDS_ARM7, 0x0380FFC0u, 4, rl_nds_read(t->m, RL_NDS_ARM7, 0x0380FFC0u, 4) | g_or_new);
    return true;
}

TEST(ds_mode_arm7_intr_wait_ignores_the_extended_mask_after_mode_change)
{
    ndst *t = dsi();
    rl_nds_set_dsi(t->m, false);
    rl_nds_bios_reset reset;
    w7(t, 0x0380FFF8u, 4, RL_NDS_IRQ_VBLANK | RL_NDS_IRQ_TIMER0);
    w7(t, 0x0380FFC0u, 4, 0x100u);
    u32 r[4] = {0, RL_NDS_IRQ_VBLANK, 0x100u, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x04, r, NULL, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r7(t, 0x0380FFF8u, 4), RL_NDS_IRQ_TIMER0);
    CHECK_EQ(r7(t, 0x0380FFC0u, 4), 0x100u);
}

TEST(dsi_arm7_intr_wait_with_r2_waits_on_the_ie2_check_word_only)
{
    ndst *t = dsi();
    rl_nds_bios_hooks hooks = {.user = t, .irq = dsi_handler};
    rl_nds_bios_reset reset;
    rl_nds_write(t->m, RL_NDS_ARM7, 0x04000210u, 4, RL_NDS_IRQ_VBLANK);
    rl_nds_write(t->m, RL_NDS_ARM7, 0x0380FFF8u, 4, RL_NDS_IRQ_VBLANK);
    rl_nds_write(t->m, RL_NDS_ARM7, 0x0380FFC0u, 4, 0x100u);
    rl_nds_request_irq(t->m, RL_NDS_ARM7, RL_NDS_IRQ_VBLANK);
    g_or_old = RL_NDS_IRQ_VBLANK;
    g_or_new = 0x100u;
    u32 r[4] = {0, RL_NDS_IRQ_VBLANK, 0x100u, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x04, r, &hooks, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(rl_nds_read(t->m, RL_NDS_ARM7, 0x0380FFC0u, 4), 0);
    CHECK_EQ(rl_nds_read(t->m, RL_NDS_ARM7, 0x0380FFF8u, 4), RL_NDS_IRQ_VBLANK);
}

TEST(dsi_arm7_intr_wait_without_r2_and_vblank_intr_wait_keep_the_ds_protocol)
{
    ndst *t = dsi();
    rl_nds_bios_hooks hooks = {.user = t, .irq = dsi_handler};
    rl_nds_bios_reset reset;
    rl_nds_write(t->m, RL_NDS_ARM7, 0x04000210u, 4, RL_NDS_IRQ_VBLANK);
    rl_nds_write(t->m, RL_NDS_ARM7, 0x0380FFF8u, 4, RL_NDS_IRQ_VBLANK);
    u32 r[4] = {0, RL_NDS_IRQ_VBLANK, 0, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x04, r, &hooks, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(rl_nds_read(t->m, RL_NDS_ARM7, 0x0380FFF8u, 4), 0);
    rl_nds_request_irq(t->m, RL_NDS_ARM7, RL_NDS_IRQ_VBLANK);
    g_or_old = RL_NDS_IRQ_VBLANK;
    g_or_new = 0;
    u32 v[4] = {7, 7, 0x100u, 7};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x05, v, &hooks, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(rl_nds_read(t->m, RL_NDS_ARM7, 0x0380FFF8u, 4), 0);
}

TEST(dsi_arm7_get_pitch_table_reads_the_sine_tables_place)
{
    ndst *t = dsi();
    rl_nds_bios_reset reset;
    u32 r[4] = {3, 0, 0, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x1B, r, NULL, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(r[0], rl_nds_bios_sine(3));
    u32 p[4] = {(u32)(5 - 0x46A), 0, 0, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x1B, p, NULL, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(p[0], rl_nds_bios_pitch(5));
    u32 q[4] = {(u32)(0x2FF - 0x46A), 0, 0, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x1B, q, NULL, &reset), RL_NDS_SWI_OK);
    CHECK_EQ(q[0], rl_nds_bios_pitch(0x2FF));
    u32 u[4] = {100, 0, 0, 0};
    CHECK_EQ(call(t, RL_NDS_ARM7, 0x1B, u, NULL, &reset), RL_NDS_SWI_UNKNOWN_RESULT);
    CHECK_EQ(u[0], 0);
}
