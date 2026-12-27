/**
 * @file test_driver_cache.c
 * @brief The driver shader cache variables: set when unset, left alone when the user set them.
 */
#include "driver_cache.h"
#include "hostlib.h"
#include "runner.h"
#include <relift/settings.h>
#include <relift/appinfo.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <ftw.h>

static int remove_entry(const char *path, const struct stat *st, int flags, struct FTW *ftw)
{
    (void)st;
    (void)flags;
    (void)ftw;
    return remove(path);
}
static void clear_env(void)
{
    unsetenv("__GL_SHADER_DISK_CACHE_APP_NAME");
    unsetenv("MESA_SHADER_CACHE_DIR");
    unsetenv("MESA_SHADER_CACHE_MAX_SIZE");
    unsetenv("__GL_SHADER_DISK_CACHE_PATH");
    unsetenv("__GL_SHADER_DISK_CACHE_SIZE");
    unsetenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP");
}

/* A driver that is already mapped read its cache variables when it loaded: setting them now changes nothing, so the
 * setup must not claim the path (an affected run logged nvidia-<stamp> while the driver wrote ~/.cache/nvidia). */
TEST(driver_cache_claims_no_path_once_the_driver_is_loaded)
{
    clear_env();
    char base[PATH_MAX];
    CHECK(t_mkdtemp(base, sizeof base, "rl_driver_cache_XXXXXX"));
    static const char *const mapped[] = { "libc.so", NULL };
    rl_driver_cache_set_driver_libs(mapped);
    CHECK_EQ(rl_driver_cache_apply(base, "abc123"), -1);
    CHECK(getenv("__GL_SHADER_DISK_CACHE_PATH") == NULL);
    rl_driver_cache_set_driver_libs(NULL);
    CHECK_EQ(rl_driver_cache_apply(base, "abc123"), 5);
    rmdir(getenv("MESA_SHADER_CACHE_DIR"));
    rmdir(base);
    clear_env();
}

TEST(driver_cache_bounds_nvidia_and_mesa_in_the_same_game_folder)
{
    clear_env();
    char base[PATH_MAX];
    CHECK(t_mkdtemp(base, sizeof base, "rl_driver_cache_XXXXXX"));
    CHECK_EQ(rl_driver_cache_apply(base, "abc123"), 5);
    char want[PATH_MAX + 32];
    snprintf(want, sizeof want, "%s/game-abc123", base);
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_PATH"), want));
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_SIZE"), "8589934592"));
    CHECK(!getenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP"));
    CHECK(getenv("MESA_SHADER_CACHE_DIR") && !strcmp(getenv("MESA_SHADER_CACHE_DIR"), want));
    CHECK(getenv("MESA_SHADER_CACHE_MAX_SIZE") && !strcmp(getenv("MESA_SHADER_CACHE_MAX_SIZE"), "8G"));
    struct stat st;
    CHECK(stat(want, &st) == 0 && S_ISDIR(st.st_mode));
    clear_env();
    CHECK_EQ(rl_driver_cache_apply(base, NULL), 5);
    snprintf(want, sizeof want, "%s/game-shared", base);
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_PATH"), want));
    CHECK(stat(want, &st) == 0);
    rmdir(want);
    snprintf(want, sizeof want, "%s/game-abc123", base);
    rmdir(want);
    rmdir(base);
    clear_env();
}

TEST(driver_cache_accepts_a_configured_base_link)
{
    clear_env();
    char root[PATH_MAX], base[PATH_MAX + 16], target[PATH_MAX + 16], game[PATH_MAX + 32];
    CHECK(t_mkdtemp(root, sizeof root, "rl_driver_cache_XXXXXX"));
    snprintf(base, sizeof base, "%s/alias", root);
    snprintf(target, sizeof target, "%s/target", root);
    snprintf(game, sizeof game, "%s/game-link", target);
    CHECK_EQ(mkdir(target, 0700), 0);
    CHECK_EQ(symlink("target", base), 0);
    CHECK_EQ(rl_driver_cache_apply(base, "link"), 5);
    struct stat st;
    CHECK_EQ(stat(game, &st), 0);
    CHECK(S_ISDIR(st.st_mode));
    snprintf(game, sizeof game, "%s/game-link", base);
    CHECK(!strcmp(getenv("MESA_SHADER_CACHE_DIR"), game));
    rl_driver_cache_rearm();
    clear_env();
    CHECK_EQ(nftw(root, remove_entry, 16, FTW_DEPTH | FTW_PHYS), 0);
}

TEST(driver_cache_setup_rejects_links_below_the_user_folder)
{
    clear_env();
    char root[PATH_MAX], alias[PATH_MAX + 16], cache[PATH_MAX + 32], target[PATH_MAX + 16];
    CHECK(t_mkdtemp(root, sizeof root, "rl_driver_cache_XXXXXX"));
    char abs[PATH_MAX];
    CHECK(realpath(root, abs));
    char *xdg = getenv("XDG_DATA_HOME") ? strdup(getenv("XDG_DATA_HOME")) : NULL;
    CHECK_EQ(setenv("XDG_DATA_HOME", abs, 1), 0);
    snprintf(alias, sizeof alias, "%s/relift", root);
    snprintf(target, sizeof target, "%s/target", root);
    snprintf(cache, sizeof cache, "%s/driver-cache", alias);
    CHECK_EQ(mkdir(target, 0700), 0);
    CHECK_EQ(symlink("target", alias), 0);
    CHECK_EQ(symlink(".", cache), 0);
    rl_driver_cache_rearm();
    rl_driver_cache_setup();
    CHECK(!getenv("MESA_SHADER_CACHE_DIR"));
    CHECK_EQ(unlink(cache), 0);
    CHECK_EQ(mkdir(cache, 0700), 0);
    rl_driver_cache_rearm();
    rl_driver_cache_setup();
    CHECK(getenv("MESA_SHADER_CACHE_DIR"));
    struct stat st;
    CHECK_EQ(stat(getenv("MESA_SHADER_CACHE_DIR"), &st), 0);
    CHECK(S_ISDIR(st.st_mode));
    rl_driver_cache_rearm();
    clear_env();
    if (xdg)
        CHECK_EQ(setenv("XDG_DATA_HOME", xdg, 1), 0);
    else
        CHECK_EQ(unsetenv("XDG_DATA_HOME"), 0);
    free(xdg);
    CHECK_EQ(nftw(root, remove_entry, 16, FTW_DEPTH | FTW_PHYS), 0);
}

/* Sparse files model a full disk cache without spending GiBs in the suite. The newest game gets room to grow. */
TEST(driver_cache_evicts_oversize_and_least_recently_used_games)
{
    char base[PATH_MAX];
    CHECK(t_mkdtemp(base, sizeof base, "rl_driver_cache_XXXXXX"));
    char dir[PATH_MAX + 32], file[PATH_MAX + 64];
    for (int i = 0; i < 4; i++) {
        snprintf(dir, sizeof dir, "%s/game-%d", base, i);
        CHECK_EQ(mkdir(dir, 0700), 0);
        snprintf(file, sizeof file, "%s/cache.bin", dir);
        FILE *f = fopen(file, "w");
        CHECK(f != NULL);
        CHECK_EQ(ftruncate(fileno(f), RL_DRIVER_CACHE_SIZE + (i == 3)), 0);
        fclose(f);
        struct timespec when[2] = { { 100 + i, 0 }, { 100 + i, 0 } };
        CHECK_EQ(utimensat(AT_FDCWD, dir, when, 0), 0);
    }
    clear_env();
    CHECK_EQ(rl_driver_cache_apply(base, "new"), 5);
    for (int i = 0; i < 4; i++) {
        snprintf(dir, sizeof dir, "%s/game-%d", base, i);
        snprintf(file, sizeof file, "%s/cache.bin", dir);
        CHECK_EQ(access(file, F_OK) == 0, i == 1 || i == 2);
        unlink(file);
        rmdir(dir);
    }
    rmdir(getenv("MESA_SHADER_CACHE_DIR"));
    rmdir(base);
    clear_env();
}

TEST(driver_cache_protects_running_games_and_does_not_follow_links)
{
    clear_env();
    char base[PATH_MAX];
    CHECK(t_mkdtemp(base, sizeof base, "rl_driver_cache_XXXXXX"));
    CHECK_EQ(rl_driver_cache_apply(base, "live"), 5);
    char file[PATH_MAX + 32], link[PATH_MAX + 32], outside[PATH_MAX + 32];
    snprintf(file, sizeof file, "%s/game-live/cache", base);
    FILE *f = fopen(file, "w");
    CHECK(f != NULL);
    CHECK_EQ(ftruncate(fileno(f), RL_DRIVER_CACHE_SIZE + 1), 0);
    fclose(f);
    snprintf(outside, sizeof outside, "%s/keep", base);
    CHECK_EQ(mkdir(outside, 0700), 0);
    snprintf(link, sizeof link, "%s/game-live/link", base);
    CHECK_EQ(symlink("../keep", link), 0);
    clear_env();
    /* The previous apply's shared lock is still held when this scan starts. */
    CHECK_EQ(rl_driver_cache_apply(base, "second"), 5);
    CHECK_EQ(access(file, F_OK), 0);
    clear_env();
    CHECK_EQ(rl_driver_cache_apply(base, "second"), 5);
    CHECK(access(file, F_OK) != 0);
    CHECK_EQ(rmdir(outside), 0);
    CHECK_EQ(rmdir(getenv("MESA_SHADER_CACHE_DIR")), 0);
    CHECK_EQ(rmdir(base), 0);
    clear_env();
}

TEST(driver_cache_title_with_a_separator_remains_one_component)
{
    clear_env();
    char base[PATH_MAX];
    CHECK(t_mkdtemp(base, sizeof base, "rl_driver_cache_XXXXXX"));
    CHECK_EQ(rl_driver_cache_apply(base, "Project A/B"), 5);
    const char *key = getenv("__GL_SHADER_DISK_CACHE_APP_NAME");
    CHECK(key && !strchr(key, '/'));
    CHECK_EQ(rmdir(getenv("MESA_SHADER_CACHE_DIR")), 0);
    CHECK_EQ(rmdir(base), 0);
    clear_env();
}

TEST(driver_cache_leaves_what_the_user_set)
{
    clear_env();
    setenv("__GL_SHADER_DISK_CACHE_APP_NAME", "mine", 1);
    setenv("MESA_SHADER_CACHE_DIR", "/mesa", 1);
    setenv("MESA_SHADER_CACHE_MAX_SIZE", "20M", 1);
    setenv("__GL_SHADER_DISK_CACHE_PATH", "/mine", 1);
    setenv("__GL_SHADER_DISK_CACHE_SIZE", "5", 1);
    setenv("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP", "0", 1);
    CHECK_EQ(rl_driver_cache_apply("./rl_driver_cache_unused", "abc"), 0);
    CHECK(!strcmp(getenv("__GL_SHADER_DISK_CACHE_APP_NAME"), "mine"));
    CHECK(!strcmp(getenv("MESA_SHADER_CACHE_DIR"), "/mesa"));
    CHECK(!strcmp(getenv("MESA_SHADER_CACHE_MAX_SIZE"), "20M"));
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
    char base[PATH_MAX];
    CHECK(t_mkdtemp(base, sizeof base, "rl_driver_cache_XXXXXX"));
    char abs[PATH_MAX];
    CHECK(realpath(base, abs) != NULL);
    const char *xdg = getenv("XDG_DATA_HOME");
    char keep[PATH_MAX] = "";
    if (xdg)
        snprintf(keep, sizeof keep, "%s", xdg);
    setenv("XDG_DATA_HOME", abs, 1);
    rl_settings_set_app("driver-cache-test");
    rl_settings_set_game("0400feedcafe0000");
    rl_driver_cache_rearm();
    (void)rl_hostlib_vulkan_gipa();
    const char *p = getenv("__GL_SHADER_DISK_CACHE_PATH");
    CHECK(p != NULL && !strncmp(p, abs, strlen(abs)));
    CHECK(strstr(p, "/relift/driver-cache/game-0400feedcafe0000") != NULL);
    const char *name = getenv("__GL_SHADER_DISK_CACHE_APP_NAME");
    CHECK(name && !strcmp(name, "game-0400feedcafe0000"));
    rl_settings_set_game(NULL);
    /* Without a cartridge id, settings use argv[0]. The embedded project title is stable across renames. */
    static const char *const langs[] = { "default" }, *const names[] = { "example" };
    rl_app_set_identity(langs, names, 1, NULL, NULL, 0);
    char *argv[] = { "./arm-B", NULL };
    rl_settings_args(1, argv);
    clear_env();
    rl_driver_cache_rearm();
    rl_driver_cache_setup();
    name = getenv("__GL_SHADER_DISK_CACHE_APP_NAME");
    CHECK(name && !strcmp(name, "game-example"));
    rl_app_set_identity(NULL, NULL, 0, NULL, NULL, 0);
    rl_settings_set_game(NULL);
    CHECK_EQ(nftw(abs, remove_entry, 16, FTW_DEPTH | FTW_PHYS), 0);
    if (xdg)
        setenv("XDG_DATA_HOME", keep, 1);
    else
        unsetenv("XDG_DATA_HOME");
    rl_settings_set_app(NULL);
    rl_driver_cache_rearm();
    clear_env();
}

/* Use the normal startup path without redirecting XDG_DATA_HOME inside this test. */
TEST(driver_cache_defaults_to_the_runner_sandbox)
{
    clear_env();
    rl_settings_set_app(NULL);
    rl_settings_set_game(NULL);
    rl_driver_cache_rearm();
    rl_driver_cache_setup();
    const char *root = getenv("XDG_DATA_HOME");
    const char *path = getenv("MESA_SHADER_CACHE_DIR");
    struct stat st;
    CHECK(root && *root && path && !strncmp(path, root, strlen(root)) && path[strlen(root)] == '/');
    CHECK(stat(path, &st) == 0 && S_ISDIR(st.st_mode));
    rl_driver_cache_rearm();
    clear_env();
}

/* A program that never names itself still gets the cache, under relift's own user folder. */
TEST(driver_cache_is_set_up_for_a_program_that_never_named_itself)
{
    clear_env();
    char base[PATH_MAX];
    CHECK(t_mkdtemp(base, sizeof base, "rl_driver_cache_XXXXXX"));
    char abs[PATH_MAX];
    CHECK(realpath(base, abs) != NULL);
    const char *xdg = getenv("XDG_DATA_HOME");
    char keep[PATH_MAX] = "";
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
    CHECK_EQ(nftw(abs, remove_entry, 16, FTW_DEPTH | FTW_PHYS), 0);
    if (xdg)
        setenv("XDG_DATA_HOME", keep, 1);
    else
        unsetenv("XDG_DATA_HOME");
    rl_driver_cache_rearm();
    clear_env();
}
#endif
