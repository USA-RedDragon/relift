#include "core.h"
#include "runner.h"

TEST(thread_priority_scaling_anchors_normal_and_never_inverts)
{
    const struct { int min, normal, max; } ranges[] = {
        { -2, 0, 2 }, { 0, 0, 0 }, { 1, 1, 99 }, { 15, 31, 47 },
    };
    const uint32_t normal_rank = 767 - 700, max_rank = 767 - 256;
    for (size_t i = 0; i < sizeof ranges / sizeof ranges[0]; i++) {
        const int low = ranges[i].min, normal = ranges[i].normal, high = ranges[i].max;
        CHECK_EQ(rl_thread_priority_scale(0, normal_rank, max_rank, low, normal, high), low);
        CHECK_EQ(rl_thread_priority_scale(max_rank, normal_rank, max_rank, low, normal, high), high);
        CHECK_EQ(rl_thread_priority_scale(normal_rank, normal_rank, max_rank, low, normal, high), normal);
        CHECK(rl_thread_priority_scale(767 - 600, normal_rank, max_rank, low, normal, high) >= normal);
        int last = low;
        for (uint32_t rank = 0; rank <= max_rank; rank++) {
            int actual = rl_thread_priority_scale(rank, normal_rank, max_rank, low, normal, high);
            CHECK(actual >= last && actual <= high);
            CHECK(rank < normal_rank ? actual <= normal : actual >= normal);
            last = actual;
        }
    }
}
