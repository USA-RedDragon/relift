#include "runner.h"
#include "flashwatch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

TEST(flashwatch_threshold_numeric_validation)
{
    T_SCOPED_DIR(tmp);
    CHECK(t_scoped_dir_make(&tmp, "flashwatch-number-XXXXXX"));
    char spec[16384], path[8192];
    snprintf(path, sizeof path, "%s/watch", tmp.path);
    static const char *bad[] = { "0", "-1", "+1", "1x", " 1", "1 ", "1.0",
                                 "268435456", "4294967295", "18446744073709551615", "18446744073709551616" };
    rl_flashwatch f;
    struct stat st;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        snprintf(spec, sizeof spec, "%s:%s", path, bad[i]);
        CHECK(!rl_flashwatch_open(&f, spec));
        CHECK(!rl_flashwatch_on(&f));
        CHECK(stat(path, &st) != 0);
    }
    static const struct { const char *value; uint32_t expected; } good[] = {
        { "1", 16 }, { "0001", 16 }, { "10", 160 }, { "268435455", UINT32_MAX - 15u }
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        snprintf(spec, sizeof spec, "%s:%s", path, good[i].value);
        CHECK(rl_flashwatch_open(&f, spec));
        CHECK_EQ(f.jump.threshold, good[i].expected);
        CHECK(strcmp(f.dir, path) == 0);
        rl_flashwatch_close(&f);
        CHECK_EQ(rmdir(path), 0);
    }
    CHECK(rl_flashwatch_open(&f, path));
    CHECK_EQ(f.jump.threshold, 0);
    rl_flashwatch_close(&f);
    CHECK_EQ(rmdir(path), 0);
    size_t len = (size_t)snprintf(spec, sizeof spec, "%s:", path);
    memset(spec + len, '0', 1200);
    memcpy(spec + len + 1200, "1", 2);
    CHECK(rl_flashwatch_open(&f, spec));
    CHECK_EQ(f.jump.threshold, 16);
    rl_flashwatch_close(&f);
    CHECK_EQ(rmdir(path), 0);
#ifndef _WIN32
    CHECK_EQ(chdir(tmp.path), 0);
    CHECK(rl_flashwatch_open(&f, "a:1"));
    CHECK_EQ(f.jump.threshold, 16);
    CHECK(strcmp(f.dir, "a") == 0);
    rl_flashwatch_close(&f);
    CHECK_EQ(rmdir("a"), 0);
#endif
    memset(spec, 'a', sizeof f.dir);
    spec[sizeof f.dir] = 0;
    CHECK(!rl_flashwatch_open(&f, spec));
    CHECK(!rl_flashwatch_on(&f));
}

#ifndef _WIN32
TEST(flashwatch_colon_folder_names)
{
    T_SCOPED_DIR(tmp);
    CHECK(t_scoped_dir_make(&tmp, "flashwatch-colon-XXXXXX"));
    char path[8192], spec[16384];
    snprintf(path, sizeof path, "%s/foo:bar", tmp.path);
    rl_flashwatch f;
    CHECK(rl_flashwatch_open(&f, path));
    CHECK(strcmp(f.dir, path) == 0);
    CHECK_EQ(f.jump.threshold, 0);
    rl_flashwatch_close(&f);
    CHECK_EQ(rmdir(path), 0);
    snprintf(spec, sizeof spec, "%s:1", path);
    CHECK(rl_flashwatch_open(&f, spec));
    CHECK(strcmp(f.dir, path) == 0);
    CHECK_EQ(f.jump.threshold, 16);
    rl_flashwatch_close(&f);
    CHECK_EQ(rmdir(path), 0);
    snprintf(path, sizeof path, "%s/foo:123/", tmp.path);
    CHECK(rl_flashwatch_open(&f, path));
    CHECK(strcmp(f.dir, path) == 0);
    CHECK_EQ(f.jump.threshold, 0);
    rl_flashwatch_close(&f);
    CHECK_EQ(rmdir(path), 0);
    snprintf(path, sizeof path, "%s/trailing:", tmp.path);
    CHECK(rl_flashwatch_open(&f, path));
    CHECK(strcmp(f.dir, path) == 0);
    CHECK_EQ(f.jump.threshold, 0);
    rl_flashwatch_close(&f);
    CHECK_EQ(rmdir(path), 0);
}
#endif
