/**
 * @file gpu_hold.c
 * @brief The GPU clock hold on a desktop: see gpu_hold.h. The request is an amdgpu context made on the device's DRM
 * render node (VK_EXT_physical_device_drm names it) that asks for a stable power state; the node stays open until
 * the process ends, and the driver puts the level back then.
 */
#include "core.h"
#include "gpu_hold.h"

#include <relift/settings.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *rl_gpu_hold_name(rl_gpu_hold_state s)
{
    return s == RL_GPU_HOLD_PEAK ? "peak" : s == RL_GPU_HOLD_STANDARD ? "standard" : "none";
}

bool rl_gpu_hold_handheld_apu(const char *device_name)
{
    return device_name && (strstr(device_name, "Custom GPU 0405") || strstr(device_name, "Custom GPU 0932"));
}

rl_gpu_hold_state rl_gpu_hold_choose(const rl_gpu_hold_facts *f, const char **why)
{
    const char *e = f->setting ? f->setting : "auto";
    if (!strcmp(e, "off")) {
        *why = "gpu.clock_hold is off";
        return RL_GPU_HOLD_NONE;
    }
    if (!f->amd) {
        *why = "not an AMD GPU";
        return RL_GPU_HOLD_NONE;
    }
    if (!strcmp(e, "peak")) {
        *why = "gpu.clock_hold is peak";
        return RL_GPU_HOLD_PEAK;
    }
    if (!strcmp(e, "standard")) {
        *why = "gpu.clock_hold is standard";
        return RL_GPU_HOLD_STANDARD;
    }
    if (!f->handheld) {
        *why = "auto holds a handheld's APU only (peak or standard asks for it here)";
        return RL_GPU_HOLD_NONE;
    }
    if (!f->level) {
        *why = "the GPU's power level could not be read";
        return RL_GPU_HOLD_NONE;
    }
    if (strcmp(f->level, "auto")) {
        *why = "the GPU's power level was chosen (not auto): it stays";
        return RL_GPU_HOLD_NONE;
    }
    *why = "auto on a handheld's APU";
    return RL_GPU_HOLD_PEAK;
}

#if defined(__linux__) && !defined(__ANDROID__)

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <unistd.h>

/** @brief union drm_amdgpu_ctx of the kernel's amdgpu_drm.h, written out so the build needs no kernel headers. */
typedef union amdgpu_ctx {
    struct {
        uint32_t op, flags, ctx_id;
        int32_t priority;
    } in;
    struct {
        uint32_t ctx_id, pad;
    } alloc;
    struct {
        uint64_t flags;
        uint32_t hangs, reset_status;
    } state;
    struct {
        uint32_t flags, pad;
    } pstate;
} amdgpu_ctx;

_Static_assert(sizeof(amdgpu_ctx) == 16, "union drm_amdgpu_ctx is 16 bytes");

enum { OP_ALLOC_CTX = 1, OP_SET_STABLE_PSTATE = 6 };
/** @brief DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_CTX, union drm_amdgpu_ctx): 'd', 0x40 + 2. */
#define IOCTL_AMDGPU_CTX _IOWR('d', 0x40 + 0x02, amdgpu_ctx)

/** @brief VkPhysicalDeviceProperties up to the device name (the rest as in vkdev.c). */
typedef struct props {
    uint32_t apiVersion, driverVersion, vendorID, deviceID;
    int32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    uint64_t rest[128];
} props;

/** @brief VkPhysicalDeviceDrmPropertiesEXT. */
typedef struct drm_props {
    int32_t sType;
    void *next;
    uint32_t hasPrimary, hasRender;
    int64_t primaryMajor, primaryMinor, renderMajor, renderMinor;
} drm_props;

/** @brief VkPhysicalDeviceProperties2 with the properties kept out of the way. */
typedef struct props2 {
    int32_t sType;
    void *next;
    props p;
} props2;

#define ST_PROPS_2 1000059001
#define ST_DRM_PROPS 1000353000

static int g_node = -1;

bool rl_gpu_hold_active(void) { return g_node >= 0; }

static bool read_line(const char *path, char *out, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool ok = fgets(out, (int)n, f) != NULL;
    fclose(f);
    if (ok)
        out[strcspn(out, "\r\n")] = 0;
    return ok;
}

static bool has_drm_ext(const rlvk_dev *d)
{
    for (uint32_t i = 0; i < d->ndevice_exts; i++)
        if (!strcmp(d->device_exts[i], "VK_EXT_physical_device_drm"))
            return true;
    return false;
}

void rl_gpu_hold_start(const rlvk_dev *d)
{
    const char *setting = rl_settings_def(RL_GPU_HOLD_KEY) ? rl_setting_str(RL_GPU_HOLD_KEY) : "auto";
    props pr = { 0 };
    typedef void(RLVK_CALL * props_fn)(rlvk_handle, props *);
    props_fn get = (props_fn)d->gipa(d->instance, "vkGetPhysicalDeviceProperties");
    if (!get)
        return;
    get(d->phys, &pr);
    rl_gpu_hold_facts f = { .amd = pr.vendorID == 0x1002, .setting = setting };
    const char *sd = getenv("SteamDeck");
    f.handheld = rl_gpu_hold_handheld_apu(pr.deviceName) || (sd && !strcmp(sd, "1") && pr.deviceType == 1);
    if (!f.amd || !strcmp(setting, "off"))
        return;
    typedef void(RLVK_CALL * props2_fn)(rlvk_handle, props2 *);
    props2_fn get2 = (props2_fn)d->gipa(d->instance, "vkGetPhysicalDeviceProperties2");
    if (!get2)
        get2 = (props2_fn)d->gipa(d->instance, "vkGetPhysicalDeviceProperties2KHR");
    drm_props dp = { .sType = ST_DRM_PROPS };
    props2 p2 = { .sType = ST_PROPS_2, .next = &dp };
    if (get2 && has_drm_ext(d))
        get2(d->phys, &p2);
    if (!dp.hasRender) {
        rl_log(RL_LOG_INFO, "gpu", "GPU clock hold: none (the driver names no render node for this GPU)");
        return;
    }
    char level[64], path[256];
    snprintf(path, sizeof path, "/sys/dev/char/%d:%d/device/power_dpm_force_performance_level", (int)dp.renderMajor,
             (int)dp.renderMinor);
    f.level = read_line(path, level, sizeof level) ? level : NULL;
    const char *why = "";
    rl_gpu_hold_state st = rl_gpu_hold_choose(&f, &why);
    if (st == RL_GPU_HOLD_NONE) {
        rl_log(RL_LOG_INFO, "gpu", "GPU clock hold: none (%s)", why);
        return;
    }
    snprintf(path, sizeof path, "/dev/dri/renderD%d", (int)dp.renderMinor);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        rl_log(RL_LOG_WARN, "gpu", "GPU clock hold: %s cannot be opened", path);
        return;
    }
    amdgpu_ctx c;
    memset(&c, 0, sizeof c);
    c.in.op = OP_ALLOC_CTX;
    if (ioctl(fd, IOCTL_AMDGPU_CTX, &c) != 0) {
        rl_log(RL_LOG_WARN, "gpu", "GPU clock hold: the driver made no context on %s", path);
        close(fd);
        return;
    }
    uint32_t id = c.alloc.ctx_id;
    memset(&c, 0, sizeof c);
    c.in.op = OP_SET_STABLE_PSTATE;
    c.in.ctx_id = id;
    c.in.flags = (uint32_t)st;
    if (ioctl(fd, IOCTL_AMDGPU_CTX, &c) != 0) {
        rl_log(RL_LOG_WARN, "gpu", "GPU clock hold: the driver refused the %s state", rl_gpu_hold_name(st));
        close(fd);
        return;
    }
    g_node = fd;
    rl_log(RL_LOG_INFO, "gpu", "GPU clock hold: %s on %s (%s)", rl_gpu_hold_name(st), path, why);
}

#else

bool rl_gpu_hold_active(void) { return false; }

void rl_gpu_hold_start(const rlvk_dev *d) { (void)d; }

#endif
