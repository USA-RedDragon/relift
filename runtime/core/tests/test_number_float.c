#include "runner.h"
#include "number.h"
#include <string.h>

TEST(number_float_checks_input_and_range)
{
    static const char *bad[] = { "", "junk", "1x", " 1", "+1", "-1", "nan", "inf", "1e9999", "1e-9999", "0", "10.1" };
    char error[128];
    double value = 42;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        CHECK(!rl_number_double("RATE", bad[i], 0.001, 10.0, &value, error, sizeof error));
        CHECK_EQ(value, 42);
        CHECK(strstr(error, "RATE") != NULL);
    }
    CHECK(rl_number_double("RATE", ".001", 0.001, 10.0, &value, error, sizeof error));
    CHECK(value == 0.001);
    CHECK(rl_number_double("RATE", "1e1", 0.001, 10.0, &value, error, sizeof error));
    CHECK(value == 10.0);
}
