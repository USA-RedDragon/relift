#include "tc.h"

TEST(ldrro_appears_through_sm)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    CHECK_EQ(tc_open_service_result(c, heap, "ldr:ro"), 0);
    CHECK_EQ(tc_open_service_result(c, heap, "ro:1"), 0);
}
