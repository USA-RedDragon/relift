#include "runner.h"
#include "number.h"

#include <string.h>

TEST(number_u64_checked_range_and_syntax)
{
    struct item { const char *text; bool valid; uint64_t value; };
    static const struct item cases[] = {
        { "0", true, 0 }, { "4294967295", true, UINT32_MAX },
        { "garbage", false, 0 }, { "-1", false, 0 }, { "1x", false, 0 },
        { "", false, 0 }, { "4294967296", false, 0 },
        { "18446744073709551616", false, 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        uint64_t result = 99;
        char error[160] = { 0 };
        bool ok = rl_number_u64("--test", cases[i].text, 10, 0, UINT32_MAX, &result, error, sizeof error);
        CHECK_EQ(ok, cases[i].valid);
        if (ok)
            CHECK_EQ(result, cases[i].value);
        else {
            CHECK(strstr(error, "--test") != NULL);
            CHECK(strstr(error, "0..4294967295") != NULL);
        }
    }
}

TEST(number_i64_signed_range_and_syntax)
{
    static const struct { const char *text; bool valid; int64_t value; } cases[] = {
        { "-2147483648", true, INT32_MIN }, { "-1", true, -1 }, { "0", true, 0 },
        { "2147483647", true, INT32_MAX }, { "-2147483649", false, 0 },
        { "2147483648", false, 0 }, { "-", false, 0 }, { "+1", false, 0 },
        { "12x", false, 0 }, { "9223372036854775808", false, 0 },
        { "-9223372036854775809", false, 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        int64_t result = 99;
        char error[160] = { 0 };
        bool ok = rl_number_i64("--signed", cases[i].text, 10, INT32_MIN, INT32_MAX, &result, error, sizeof error);
        CHECK_EQ(ok, cases[i].valid);
        if (ok)
            CHECK_EQ(result, cases[i].value);
        else {
            CHECK(strstr(error, "--signed") != NULL);
            CHECK(strstr(error, "-2147483648..2147483647") != NULL);
        }
    }
}

TEST(number_u64_full_width_and_base_zero)
{
    uint64_t n = 0;
    char error[160];
    CHECK(rl_number_u64("x", "18446744073709551615", 10, 0, UINT64_MAX, &n, error, sizeof error));
    CHECK_EQ(n, UINT64_MAX);
    CHECK(rl_number_u64("x", "0xffffffff", 0, 0, UINT32_MAX, &n, error, sizeof error));
    CHECK_EQ(n, UINT32_MAX);
    CHECK(rl_number_u64("x", "deadbeef", 16, 0, UINT32_MAX, &n, error, sizeof error));
    CHECK_EQ(n, UINT32_C(0xdeadbeef));
    CHECK(!rl_number_u64("x", "0x100000000", 0, 0, UINT32_MAX, &n, error, sizeof error));
    CHECK(!rl_number_u64("x", "0", 10, 1, UINT64_MAX, &n, error, sizeof error));
}
