/** @file nvn_scratch.c
 * @brief Keep NVN's generated device description and shaders out of the test executable's directory.
 */
#include "runner.h"

#include <dirent.h>
#include <ftw.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

TEST(nvn_scratch_does_not_use_inherited_paths)
{
    const char *outside = getenv("RL_TEST_OUTSIDE");
    const char *shaders = getenv("RELIFT_NVN_SHADERS");
    const char *tmp = t_tmpdir();
    size_t len = strlen(tmp);
    CHECK(shaders && !strncmp(shaders, tmp, len) && shaders[len] == '/');
    CHECK(!getenv("RELIFT_NVN_TABLES"));
    const char *sdmc = getenv("RELIFT_SDMC");
    CHECK(sdmc && !strncmp(sdmc, tmp, len) && sdmc[len] == '/');
    CHECK(!getenv("RELIFT_NVN_TRACE"));
    CHECK(!getenv("RELIFT_A2C_TABLE") && !getenv("RELIFT_TIR_TABLE"));
    const char *cache = getenv("RELIFT_PIPELINE_CACHE");
    CHECK(cache && !strncmp(cache, tmp, len) && cache[len] == '/');

    char file[PATH_MAX];
    int n = snprintf(file, sizeof file, "%s/fixture", shaders);
    CHECK(n >= 0 && (size_t)n < sizeof file);
    FILE *f = fopen(file, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fclose(f), 0);
    CHECK_EQ(unlink(file), 0);

    if (!outside)
        return; /* The shell regression additionally checks the caller directory. */
    DIR *dir = opendir(outside);
    CHECK(dir != NULL);
    int entries = 0;
    for (struct dirent *e; (e = readdir(dir));)
        entries += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    CHECK_EQ(closedir(dir), 0);
    CHECK_EQ(entries, 0);
}

static char scratch[PATH_MAX];
static pid_t scratch_owner;

static int remove_entry(const char *path, const struct stat *st, int flags, struct FTW *ftw)
{
    (void)st;
    (void)flags;
    (void)ftw;
    return remove(path);
}

static void remove_scratch(void)
{
    if (getpid() == scratch_owner && nftw(scratch, remove_entry, 16, FTW_DEPTH | FTW_PHYS) != 0)
        perror("removing Switch test scratch");
}

static void set_folder(const char *var, const char *name)
{
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/%s", scratch, name);
    if (n < 0 || (size_t)n >= sizeof path || mkdir(path, 0700) != 0 || setenv(var, path, 1) != 0) {
        fprintf(stderr, "cannot set %s to a private Switch test directory\n", var);
        exit(2);
    }
}

/* Run before the Vulkan test constructor loads the driver (priority 200).
 * Each exec owns fresh scratch, even when its caller is another test. */
__attribute__((constructor(101))) static void isolate_test_paths(void)
{
    /* Optional external data and diagnostic outputs are off until a test explicitly
     * supplies its own fixture. With no table override, the shader folder holds tables too. */
    static const char *const overrides[] = {
        "RELIFT_A2C_TABLE", "RELIFT_AUDIO_SOURCE_TRACE", "RELIFT_CHEATS", "RELIFT_CONTROL", "RELIFT_DEV_SOCKET",
        "RELIFT_DLC", "RELIFT_DLSS_MODEL", "RELIFT_FONTS", "RELIFT_FONTS_FALLBACK", "RELIFT_FRAME_TRACE",
        "RELIFT_FSR4_DIR", "RELIFT_FSR4FG_DIR", "RELIFT_GPU_DRIVERS", "RELIFT_GPU_PROFILE_DUMP", "RELIFT_HUD_LOG",
        "RELIFT_INPUT_RECORD", "RELIFT_INPUT_REPLAY", "RELIFT_INPUT_SCRIPT",
        "RELIFT_KERNEL_LAYOUT", "RELIFT_MODS", "RELIFT_NVN_AB_CSV", "RELIFT_NVN_ATTR_CSV", "RELIFT_NVN_CAPTURE_DIFF",
        "RELIFT_NVN_DIFF", "RELIFT_NVN_DUMP_UPLOAD", "RELIFT_NVN_FLASH", "RELIFT_NVN_GPU_TRACE",
        "RELIFT_NVN_MIRROR_POOLS", "RELIFT_NVN_MOTION_DUMP", "RELIFT_NVN_POOL_DUMP", "RELIFT_NVN_POOL_USE_FILE",
        "RELIFT_NVN_RECORD", "RELIFT_NVN_SPV_OVERRIDE", "RELIFT_NVN_STATS", "RELIFT_NVN_TABLES",
        "RELIFT_NVN_TIMELINE", "RELIFT_NVN_TRACE", "RELIFT_OBJECT_MOTION_DUMP", "RELIFT_OBJECT_MOTION_RECORDS",
        "RELIFT_PIPE_KEYS", "RELIFT_PRESENT_CAPTURE", "RELIFT_PRESENT_FLASH", "RELIFT_PRESENT_TRACE", "RELIFT_PROFILE_FILE",
        "RELIFT_PROGRAMS", "RELIFT_RENDERDOC_CAPTURE", "RELIFT_RENDERDOC_DIR", "RELIFT_ROMFS", "RELIFT_SELF_WRITE_LOG",
        "RELIFT_SETTINGS_FOLLOW", "RELIFT_SYSDATA", "RELIFT_TIR_TABLE", "RELIFT_TRACE_FN", "RELIFT_TRIGGER_FILE",
        "RELIFT_UPSCALER_DUMP", "RELIFT_VK_CAPTURE", "RELIFT_XESS_DIR",
        "MESA_SHADER_CACHE_DIR", "__GL_SHADER_DISK_CACHE_PATH",
    };
    for (size_t i = 0; i < sizeof overrides / sizeof *overrides; ++i)
        if (unsetenv(overrides[i]) != 0) {
            perror(overrides[i]);
            exit(2);
        }
    if (!t_mkdtemp(scratch, sizeof scratch, "sw.XXXXXX")) {
        perror("creating Switch test scratch");
        exit(2);
    }
    scratch_owner = getpid();
    if (atexit(remove_scratch) != 0) {
        remove_scratch();
        exit(2);
    }
    set_folder("RELIFT_NVN_SHADERS", "shaders");
    set_folder("RELIFT_PIPELINE_CACHE", "pipelines");
    set_folder("RELIFT_SPIRV_VAL_CACHE", "spirv");
    set_folder("RELIFT_SDMC", "sdmc");
    set_folder("RELIFT_SAVE", "save");
    set_folder("RELIFT_REPORT_DIR", "reports");
    set_folder("XDG_DATA_HOME", "data");
    set_folder("XDG_CACHE_HOME", "cache");
    set_folder("XDG_CONFIG_HOME", "config");
}
