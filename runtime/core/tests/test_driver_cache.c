/**
 * @file test_driver_cache.c
 * @brief The driver shader cache variables: set when unset, left alone when the user set them.
 */
#include "driver_cache.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__) && !defined(__ANDROID__)
static void clear_env(void)
{
    unsetenv("__GL_SHADER_DISK_CACHE_PATH");
    unsetenv("__GL_SHADER_DISK_CACHE_SIZE");
    unsetenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP");
}

TEST(driver_cache_sets_all_three_and_makes_the_folder)
{
    clear_env();
    char base[] = "./rl_driver_cache_XXXXXX";
    CHECK(mkdtemp(base) != NULL);
    CHECK_EQ(rl_driver_cache_apply(base, "abc123"), 3);
    char want[256];
    snprintf(want, sizeof want, "%s/nvidia-abc123", base);
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_PATH"), want));
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_SIZE"), "34359738368"));
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP"), "1"));
    struct stat st;
    CHECK(stat(want, &st) == 0 && S_ISDIR(st.st_mode));
    clear_env();
    CHECK_EQ(rl_driver_cache_apply(base, NULL), 3);
    snprintf(want, sizeof want, "%s/nvidia-shared", base);
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_PATH"), want));
    CHECK(stat(want, &st) == 0);
    rmdir(want);
    snprintf(want, sizeof want, "%s/nvidia-abc123", base);
    rmdir(want);
    rmdir(base);
    clear_env();
}

TEST(driver_cache_leaves_what_the_user_set)
{
    clear_env();
    setenv("__GL_SHADER_DISK_CACHE_PATH", "/mine", 1);
    setenv("__GL_SHADER_DISK_CACHE_SIZE", "5", 1);
    setenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP", "0", 1);
    CHECK_EQ(rl_driver_cache_apply("./rl_driver_cache_unused", "abc"), 0);
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_PATH"), "/mine"));
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_SIZE"), "5"));
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP"), "0"));
    struct stat st;
    CHECK(stat("./rl_driver_cache_unused", &st) != 0);
    clear_env();
}
#endif
