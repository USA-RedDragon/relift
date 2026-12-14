/**
 * @file test_driver_cache.c
 * @brief The driver shader cache variables: set when unset, left alone when the user set them.
 */
#include "driver_cache.h"
#include "hostlib.h"
#include "runner.h"
#include <relift/settings.h>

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

/* A driver that is already mapped read its cache variables when it loaded: setting them now changes nothing, so the
 * setup must not claim the path (the Scarlet run logged nvidia-<stamp> while the driver wrote ~/.cache/nvidia). */
TEST(driver_cache_claims_no_path_once_the_driver_is_loaded)
{
    clear_env();
    char base[] = "./rl_driver_cache_XXXXXX";
    CHECK(mkdtemp(base) != NULL);
    static const char *const mapped[] = { "libc.so", NULL };
    rl_driver_cache_set_driver_libs(mapped);
    CHECK_EQ(rl_driver_cache_apply(base, "abc123"), -1);
    CHECK(getenv("__GL_SHADER_DISK_CACHE_PATH") == NULL);
    rl_driver_cache_set_driver_libs(NULL);
    CHECK_EQ(rl_driver_cache_apply(base, "abc123"), 3);
    clear_env();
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

/* A game links the Vulkan loader and never opens it through rl_hostlib_open: asking for the loader's entry point (the
 * path every instance takes) must set the cache up first. */
TEST(driver_cache_is_set_up_when_the_vulkan_entry_point_is_asked_for)
{
    clear_env();
    char base[] = "./rl_driver_cache_XXXXXX";
    CHECK(mkdtemp(base) != NULL);
    char abs[1024];
    CHECK(realpath(base, abs) != NULL);
    const char *xdg = getenv("XDG_DATA_HOME");
    char keep[1024] = "";
    if (xdg)
        snprintf(keep, sizeof keep, "%s", xdg);
    setenv("XDG_DATA_HOME", abs, 1);
    rl_settings_set_app("driver-cache-test");
    rl_driver_cache_rearm();
    (void)rl_hostlib_vulkan_gipa();
    const char *p = getenv("__GL_SHADER_DISK_CACHE_PATH");
    CHECK(p != NULL && !strncmp(p, abs, strlen(abs)));
    CHECK(getenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP") != NULL);
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", abs);
    CHECK_EQ(system(cmd), 0);
    if (xdg)
        setenv("XDG_DATA_HOME", keep, 1);
    else
        unsetenv("XDG_DATA_HOME");
    rl_settings_set_app(NULL);
    rl_driver_cache_rearm();
    clear_env();
}

/* A program that never names itself still gets the cache, under relift's own user folder. */
TEST(driver_cache_is_set_up_for_a_program_that_never_named_itself)
{
    clear_env();
    char base[] = "./rl_driver_cache_XXXXXX";
    CHECK(mkdtemp(base) != NULL);
    char abs[1024];
    CHECK(realpath(base, abs) != NULL);
    const char *xdg = getenv("XDG_DATA_HOME");
    char keep[1024] = "";
    if (xdg)
        snprintf(keep, sizeof keep, "%s", xdg);
    setenv("XDG_DATA_HOME", abs, 1);
    rl_settings_set_app(NULL);
    rl_driver_cache_rearm();
    rl_driver_cache_setup();
    const char *p = getenv("__GL_SHADER_DISK_CACHE_PATH");
    CHECK(p != NULL && !strncmp(p, abs, strlen(abs)));
    struct stat st;
    CHECK(p && stat(p, &st) == 0 && S_ISDIR(st.st_mode));
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", abs);
    CHECK_EQ(system(cmd), 0);
    if (xdg)
        setenv("XDG_DATA_HOME", keep, 1);
    else
        unsetenv("XDG_DATA_HOME");
    rl_driver_cache_rearm();
    clear_env();
}
#endif
