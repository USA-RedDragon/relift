/**
 * @file test_spirvval.c
 * @brief rl_spirv_check passes a valid module and stops the process at an
 * invalid one, when the runner found a validator.
 */
#include "runner.h"

#include "spirvval.h"

#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <unistd.h>

/** @brief The smallest valid compute module: an empty main with a local size of 1. */
static const uint32_t empty_compute[] = {
    0x07230203u, 0x00010600u, 0x00070000u, 0x00000005u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0003000eu,
    0x00000000u, 0x00000001u, 0x0005000fu, 0x00000005u, 0x00000001u, 0x6e69616du, 0x00000000u, 0x00060010u,
    0x00000001u, 0x00000011u, 0x00000001u, 0x00000001u, 0x00000001u, 0x00020013u, 0x00000002u, 0x00030021u,
    0x00000003u, 0x00000002u, 0x00050036u, 0x00000002u, 0x00000001u, 0x00000000u, 0x00000003u, 0x000200f8u,
    0x00000004u, 0x000100fdu, 0x00010038u,
};

/** @brief Checks the SPIR-V words in the file at path (the child of child_passes). */
static int check_child(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 90;
    static uint32_t words[1 << 16];
    size_t n = fread(words, 4, sizeof words / 4, f);
    fclose(f);
    rl_spirv_check(words, n, "the test module");
    return 0;
}

/** @brief Whether a child that checks the n words at w exits normally. */
static bool child_passes(const uint32_t *w, size_t n)
{
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "relift-spv-XXXXXX");
    if (fd < 0)
        return false;
    bool wrote = write(fd, w, n * 4) == (ssize_t)(n * 4);
    close(fd);
    int st = wrote ? t_child(check_child, path, NULL, 0) : -1;
    remove(path);
    return st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

TEST(spirv_check_stops_at_an_invalid_module)
{
    if (!getenv(RL_SPIRV_VAL_ENV))
        return;
    CHECK(child_passes(empty_compute, sizeof empty_compute / 4));
    uint32_t bad[sizeof empty_compute / 4];
    memcpy(bad, empty_compute, sizeof bad);
    bad[sizeof bad / 4 - 2] = 0x00010000u;
    CHECK(!child_passes(bad, sizeof bad / 4));
}

#if defined(RL_TEST_SPIRV_TOOLS)
TEST(spirv_runner_validates_without_an_external_program)
{
    CHECK_EQ(setenv("PATH", "/nonexistent", 1), 0);
    CHECK_EQ(setenv(RL_SPIRV_VAL_ENV, "spirv-val --target-env vulkan1.3 -", 1), 0);
    CHECK(child_passes(empty_compute, sizeof empty_compute / 4));
    uint32_t bad[sizeof empty_compute / 4];
    memcpy(bad, empty_compute, sizeof bad);
    bad[sizeof bad / 4 - 2] = 0x00010000u;
    CHECK(!child_passes(bad, sizeof bad / 4));
}
#endif
