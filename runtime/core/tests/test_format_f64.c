#include "relift/format_f64.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#if defined(RL_FORMAT_F64_STANDALONE) && defined(__GLIBC__)
#include <fenv.h>
#endif

static int known_answers(void)
{
    static const struct {
        uint64_t bits;
        char conversion;
        int precision;
        bool alternate;
        const char *expected;
    } cases[] = {
        { UINT64_C(0x3ff8000000000000), 'f', 0, false, "2" },
        { UINT64_C(0x4004000000000000), 'f', 0, false, "2" },
        { UINT64_C(0x3fe0000000000000), 'f', 0, true, "0." },
        { UINT64_C(0xbfe0000000000000), 'f', 0, false, "-0" },
        { UINT64_C(0x3fe0000000000001), 'f', 0, false, "1" },
        { UINT64_C(0x3fdfffffffffffff), 'f', 0, false, "0" },
        { UINT64_C(0x4023000000000000), 'g', 0, false, "1e+01" },
        { UINT64_C(0x40c387c000000000), 'G', 4, true, "1.000E+04" },
        { UINT64_C(0x3f1a36e2eb1c432d), 'g', 3, false, "0.0001" },
        { UINT64_C(0x3ee4f8b588e368f1), 'g', 3, true, "1.00e-05" },
        { UINT64_C(0x3ff4000000000000), 'e', 1, false, "1.2e+00" },
        { UINT64_C(0x3ffc000000000000), 'E', 1, false, "1.8E+00" },
        { UINT64_C(0x400921fb54442d18), 'f', 5, false, "3.14159" },
        { UINT64_C(0x3ff0000000000000), 'f', -1, false, "1.000000" },
        { UINT64_C(0x3ff0000000000000), 'A', -1, false, "0X1P+0" },
        { UINT64_C(0x3ff8000000000000), 'a', 0, true, "0x2.p+0" },
        { UINT64_C(0x3ff0800000000000), 'a', 1, false, "0x1.0p+0" },
        { UINT64_C(0x3ff1800000000000), 'a', 1, false, "0x1.2p+0" },
        { UINT64_C(0x3ff0000000000001), 'a', -1, false, "0x1.0000000000001p+0" },
        { UINT64_C(0x000fffffffffffff), 'a', 0, false, "0x1p-1022" },
        { UINT64_C(0x0000000000000001), 'a', -1, false, "0x0.0000000000001p-1022" },
        { UINT64_C(0x0000000000000001), 'g', 17, false, "4.9406564584124654e-324" },
        { UINT64_C(0x0000000000000001), 'f', 3, false, "0.000" },
        { UINT64_C(0x8000000000000000), 'g', -1, true, "-0.00000" },
        { UINT64_C(0x8000000000000000), 'a', -1, false, "-0x0p+0" },
        { UINT64_C(0x0000000000000000), 'e', 0, true, "0.e+00" },
        { UINT64_C(0x7ff0000000000000), 'f', 0, false, "inf" },
        { UINT64_C(0xfff0000000000000), 'G', 0, false, "-INF" },
        { UINT64_C(0x7ff0000000000001), 'e', 0, false, "nan" },
        { UINT64_C(0xfff8000000000001), 'A', 0, true, "-NAN" },
        { UINT64_C(0x3fb999999999999a), 'g', 17, false, "0.10000000000000001" },
        { UINT64_C(0x44b52d02c7e14af6), 'f', 0, false, "99999999999999991611392" },
        { UINT64_C(0x7fefffffffffffff), 'f', 0, false,
          "1797693134862315708145274237317043567980705675258449965989174768031572607800285387605895586327668781715404589535"
          "1438246423432132688946418276846754670353751698604991057655128207624549009038932894407586850845513394230458323690"
          "3222948165808559332123348274797826204144723168738177180919299881250404026184124858368" },
    };
    char buf[RL_FORMAT_F64_CAPACITY];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        size_t len = strlen(cases[i].expected);
        for (size_t cap = 0; cap <= len + 2; ++cap) {
            memset(buf, '!', sizeof(buf));
            int n = rl_format_f64(cap ? buf : NULL, cap, cases[i].bits, cases[i].conversion, cases[i].precision,
                                  cases[i].alternate);
            size_t prefix = cap > len ? len : cap ? cap - 1 : 0;
            if (n != (int)len || (cap && (memcmp(buf, cases[i].expected, prefix) != 0 || buf[prefix] != '\0')) ||
                buf[cap ? prefix + 1 : 0] != '!') {
                fprintf(stderr, "case %zu (%%%c, precision %d, capacity %zu): expected %s, returned %d\n", i,
                        cases[i].conversion, cases[i].precision, cap, cases[i].expected, n);
                return 1;
            }
        }
    }
    int p = RL_FORMAT_F64_MAX_PRECISION;
    uint64_t max = UINT64_C(0xffefffffffffffff);
    int n = rl_format_f64(buf, sizeof(buf), max, 'f', p, false);
    if (n != p + 311 || n + 1 != RL_FORMAT_F64_CAPACITY || buf[0] != '-' || buf[310] != '.' || buf[n] != 0 ||
        strspn(buf + 311, "0") != (size_t)p) {
        fprintf(stderr, "largest finite magnitude at maximum precision\n");
        return 1;
    }
    buf[n] = '!';
    if (rl_format_f64(buf, (size_t)n, max, 'f', p, false) != n || buf[n - 1] != '\0' || buf[n] != '!') {
        fprintf(stderr, "maximum precision one-byte-short output\n");
        return 1;
    }
    static const char subnormal_digits[] =
        "4940656458412465441765687928682213723650598026143247644255856825006755072702087518652998363616359923"
        "7979656469544571773092665671035593979639877479601078187812630071319031140452784581716784898210368871"
        "8636056998730723050006387409153564984387312473397273169615140031715385398074126238565591171026658556"
        "6867681870395603106249319452715914924553293054565444011274801297099995419319894090804165633245247571"
        "4786901472678015935523861155013480352649347201937902681071074917033322268447533357208324319360923828"
        "9345836806010601150616980975307834227731832924790498252473077637592724787465608477820373446969953364"
        "7017972677717585125660551199131504891101451037862738167250955837389733598993664809941164205702637090"
        "279242767544565229087538682506419718265533447265625";
    size_t zeros = 1074 - strlen(subnormal_digits);
    n = rl_format_f64(buf, sizeof(buf), 1, 'f', 1074, false);
    if (n != 1076 || strncmp(buf, "0.", 2) != 0 || strspn(buf + 2, "0") != zeros ||
        strcmp(buf + 2 + zeros, subnormal_digits) != 0) {
        fprintf(stderr, "smallest subnormal at exact decimal precision\n");
        return 1;
    }
    buf[n] = '!';
    if (rl_format_f64(buf, (size_t)n, 1, 'f', 1074, false) != n || buf[n - 1] != '\0' || buf[n] != '!' ||
        strncmp(buf + 2 + zeros, subnormal_digits, strlen(subnormal_digits) - 1) != 0) {
        fprintf(stderr, "smallest subnormal one-byte-short output\n");
        return 1;
    }
    if (rl_format_f64(buf, 2, max, 'f', p + 1, false) != -1 || buf[0] != '\0' ||
        rl_format_f64(NULL, 0, max, 'x', p, false) != -1 ||
        rl_format_f64(NULL, 0, max, 'g', -2, false) != -1 || rl_format_f64(NULL, 1, max, 'g', p, false) != -1) {
        fprintf(stderr, "precision boundary or invalid argument\n");
        return 1;
    }
    return 0;
}

#ifdef RL_FORMAT_F64_STANDALONE
#if defined(__GLIBC__)
static int check_libc(void)
{
    static const int precision[] = { -1, 0, 1, 6, 17, 53, 1201 };
    static const char conversions[] = "fFeEgGaA";
    char got[RL_FORMAT_F64_CAPACITY];
    char want[RL_FORMAT_F64_CAPACITY];
    uint64_t bits = UINT64_C(0x43852c27be09266e);
    for (unsigned i = 0; i < 100000; ++i) {
        bits ^= bits << 13;
        bits ^= bits >> 7;
        bits ^= bits << 17;
        double value;
        memcpy(&value, &bits, sizeof(value));
        for (size_t j = 0; j < sizeof(precision) / sizeof(precision[0]); ++j) {
            for (size_t k = 0; k < sizeof(conversions) - 1; ++k) {
                char conv = conversions[k];
                bool alt = (i ^ k) & 1;
                char format[] = { '%', alt ? '#' : '*', '.', '*', conv, '\0' };
                int expected = alt ? snprintf(want, sizeof(want), format, precision[j], value)
                                   : snprintf(want, sizeof(want), format, 0, precision[j], value);
                int actual = rl_format_f64(got, sizeof(got), bits, conv, precision[j], alt);
                if (actual != expected || strcmp(got, want) != 0) {
                    fprintf(stderr, "bits %016" PRIx64 " %s %d: expected %d '%s', got %d '%s'\n", bits, format,
                            precision[j], expected, want, actual, got);
                    return 1;
                }
            }
        }
    }
    puts("glibc: 100000 random binary64 patterns, seven precisions, eight conversions (5600000 comparisons)");
    return 0;
}
#endif

int main(int argc, char **argv)
{
    if (known_answers()) return 1;
    puts("binary64 fixed answers passed");
#if defined(__GLIBC__)
    if (fesetround(FE_UPWARD) || known_answers() || fesetround(FE_DOWNWARD) || known_answers() ||
        fesetround(FE_TONEAREST))
        return 1;
    if (argc > 1 && strcmp(argv[1], "--glibc") == 0) return check_libc();
#else
    (void)argc;
    (void)argv;
#endif
    return 0;
}
#else
#include "runner.h"

TEST(format_f64_known_answers) { CHECK(known_answers() == 0); }
#endif
