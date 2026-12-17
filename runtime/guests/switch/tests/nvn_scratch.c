/** @file nvn_scratch.c
 * @brief Keep NVN's generated device description and shaders out of the test executable's directory.
 */
#include "runner.h"

#include <ftw.h>
#include <stdlib.h>
#include <unistd.h>

static char shader_dir[PATH_MAX];
static pid_t shader_dir_owner;

static int remove_entry(const char *path, const struct stat *st, int flags, struct FTW *ftw)
{
    (void)st;
    (void)flags;
    (void)ftw;
    return remove(path);
}

static void remove_shader_dir(void)
{
    if (getpid() == shader_dir_owner && nftw(shader_dir, remove_entry, 16, FTW_DEPTH | FTW_PHYS) != 0)
        perror("removing NVN test shaders");
}

__attribute__((constructor)) static void isolate_test_shaders(void)
{
    /* The table-location child explicitly tests the real executable-relative default. */
    const char *configured = getenv("RELIFT_NVN_SHADERS");
    if (getenv("RL_SHADER_EXPECT") || (configured && configured[0] == '/'))
        return;
    if (!t_mkdtemp(shader_dir, sizeof shader_dir, "relift-nvn-shaders-XXXXXX")) {
        perror("creating NVN test shader directory");
        exit(2);
    }
    shader_dir_owner = getpid();
    if (atexit(remove_shader_dir) != 0) {
        remove_shader_dir();
        exit(2);
    }
    if (setenv("RELIFT_NVN_SHADERS", shader_dir, 1) != 0) {
        perror("setting NVN test shader directory");
        exit(2);
    }
}
