#include "nvn/nvn_attr.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "t.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>

enum { THREADS = 4 };
static atomic_int ready;
static int flag_cache = -1;
static int8_t flag_ab = -1;

static void start_together(void)
{
    atomic_fetch_add(&ready, 1);
    while (atomic_load(&ready) < THREADS)
        sched_yield();
}

static void *read_flag(void *arg)
{
    int *out = arg;
    start_together();
    *out = nvn_flag_on("RELIFT_NVN_TEST_THREADS_FLAG", &flag_cache, &flag_ab);
    return NULL;
}

TEST(nvn_a_flag_several_threads_read_first_at_once_has_one_value)
{
    unsetenv("RELIFT_NVN_AB");
    unsetenv("RELIFT_NVN_TEST_THREADS_FLAG");
    atomic_store(&ready, 0);
    pthread_t th[THREADS];
    int got[THREADS];
    for (int i = 0; i < THREADS; i++)
        CHECK_EQ(pthread_create(&th[i], NULL, read_flag, &got[i]), 0);
    for (int i = 0; i < THREADS; i++) {
        CHECK_EQ(pthread_join(th[i], NULL), 0);
        CHECK_EQ(got[i], 1);
    }
    CHECK_EQ(flag_cache, 1);
    CHECK_EQ(flag_ab, 0);
}

static void *count_calls(void *arg)
{
    start_together();
    for (int i = 0; i < 1000; i++)
        nvn_vk_count_guest_call(arg);
    return NULL;
}

TEST(nvn_guest_calls_counted_on_several_threads_at_once_take_their_own_slots)
{
    static char names[THREADS][24] = { "nvnTestThreadsCallA", "nvnTestThreadsCallB", "nvnTestThreadsCallC",
                                       "nvnTestThreadsCallD" };
    atomic_store(&ready, 0);
    pthread_t th[THREADS];
    for (int i = 0; i < THREADS; i++)
        CHECK_EQ(pthread_create(&th[i], NULL, count_calls, names[i]), 0);
    for (int i = 0; i < THREADS; i++)
        CHECK_EQ(pthread_join(th[i], NULL), 0);
    for (int i = 0; i < THREADS; i++)
        CHECK_EQ(nvn_vk_guest_call_count(names[i]), 1000);
    CHECK_EQ(nvn_vk_guest_call_count("nvnTestThreadsUncounted"), 0);
}

TEST(nvn_flag_warm_reads_stay_inline_and_keep_their_values)
{
    unsetenv("RELIFT_NVN_AB");
    setenv("RELIFT_NVN_WARM_FLAG_ON", "1", 1);
    setenv("RELIFT_NVN_WARM_FLAG_OFF", "0", 1);
    setenv("RELIFT_NVN_WARM_FLAG_CHECK", "check", 1);
    unsetenv("RELIFT_NVN_WARM_FLAG_UNSET");
    int on = -1, off = -1, chk = -1, dflt = -1;
    int8_t a1 = -1, a2 = -1, a3 = -1, a4 = -1;
    CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_ON", &on, &a1), 1);
    CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_OFF", &off, &a2), 0);
    CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_CHECK", &chk, &a3), 2);
    CHECK_EQ(nvn_flag_on("RELIFT_NVN_WARM_FLAG_UNSET", &dflt, &a4), 1);
    uint64_t n = nvn_flag_slow_calls();
    for (int i = 0; i < 1000000; i++) {
        CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_ON", &on, &a1), 1);
        CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_OFF", &off, &a2), 0);
        CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_CHECK", &chk, &a3), 2);
        CHECK_EQ(nvn_flag_on("RELIFT_NVN_WARM_FLAG_UNSET", &dflt, &a4), 1);
    }
    CHECK_EQ(nvn_flag_slow_calls(), n);
    setenv("RELIFT_NVN_AB_ORDER", "fixed", 1);
    setenv("RELIFT_NVN_AB", "WARM_FLAG_ON:1", 1);
    int on2 = -1;
    int8_t b = -1;
    CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_ON", &on2, &b), 0);
    CHECK_EQ(nvn_ab_arm_now(), 0);
    nvn_ab_present(1);
    CHECK_EQ(nvn_ab_arm_now(), 1);
    n = nvn_flag_slow_calls();
    for (int i = 0; i < 1000; i++)
        CHECK_EQ(nvn_flag("RELIFT_NVN_WARM_FLAG_ON", &on2, &b), 1);
    CHECK_EQ(nvn_flag_slow_calls(), n);
}
