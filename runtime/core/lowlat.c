/**
 * @file lowlat.c
 * @brief Low latency presents: see lowlat.h.
 */
#include "core.h"
#include "lowlat.h"

#include <relift/settings.h>

#include <stdlib.h>
#include <string.h>

#define ST_ANTI_LAG_FEATURES 1000476000
#define ST_ANTI_LAG_DATA 1000476001
#define ST_ANTI_LAG_PRESENTATION 1000476002
#define ST_LATENCY_SLEEP_MODE 1000505000
#define ST_LATENCY_SLEEP 1000505001
#define ST_SET_LATENCY_MARKER 1000505002
#define ST_SWAPCHAIN_LATENCY 1000505007
#define ST_SEMAPHORE_TYPE 1000207002
#define ST_SEMAPHORE_WAIT 1000207004
#define MARKER_PRESENT_START 4
#define MARKER_PRESENT_END 5

typedef struct {
    int32_t sType;
    void *next;
    uint32_t antiLag;
} anti_lag_features;
typedef struct {
    int32_t sType;
    void *next;
    int32_t stage;
    uint64_t frame;
} anti_lag_presentation;
typedef struct {
    int32_t sType;
    const void *next;
    int32_t mode;
    uint32_t max_fps;
    const anti_lag_presentation *presentation;
} anti_lag_data;
typedef struct {
    int32_t sType;
    const void *next;
    uint32_t low_latency, boost, interval_us;
} sleep_mode;
typedef struct {
    int32_t sType;
    const void *next;
    rlvk_handle semaphore;
    uint64_t value;
} sleep_info;
typedef struct {
    int32_t sType;
    const void *next;
    uint64_t present_id;
    int32_t marker;
} marker_info;
typedef struct {
    int32_t sType;
    const void *next;
    uint32_t enable;
} swapchain_latency;
typedef struct {
    int32_t sType;
    const void *next;
    int32_t type;
    uint64_t initial;
} sem_type;
typedef struct {
    int32_t sType;
    const void *next;
    uint32_t flags, count;
    const rlvk_handle *sems;
    const uint64_t *values;
} sem_wait;

typedef rlvk_result(RLVK_CALL *set_mode_fn)(rlvk_handle, rlvk_handle, const sleep_mode *);
typedef rlvk_result(RLVK_CALL *sleep_fn)(rlvk_handle, rlvk_handle, const sleep_info *);
typedef void(RLVK_CALL *marker_fn)(rlvk_handle, rlvk_handle, const marker_info *);
typedef void(RLVK_CALL *anti_lag_fn)(rlvk_handle, const anti_lag_data *);

static rl_lowlat_kind g_kind;
static bool g_asked_nv, g_asked_amd;
static anti_lag_features g_amd_feat = { ST_ANTI_LAG_FEATURES, NULL, 1 };
static set_mode_fn g_set_mode;
static sleep_fn g_sleep;
static marker_fn g_marker;
static anti_lag_fn g_anti_lag;
static swapchain_latency g_sc = { ST_SWAPCHAIN_LATENCY, NULL, 1 };
static rlvk_handle g_sem;
static uint64_t g_sem_value;

rl_lowlat_kind rl_lowlat_pick(bool on, bool has_nv, bool has_amd)
{
    if (!on)
        return RL_LOWLAT_OFF;
    return has_nv ? RL_LOWLAT_REFLEX : has_amd ? RL_LOWLAT_ANTILAG : RL_LOWLAT_OFF;
}

const char *rl_lowlat_name(rl_lowlat_kind k)
{
    return k == RL_LOWLAT_REFLEX ? "NVIDIA Reflex" : k == RL_LOWLAT_ANTILAG ? "AMD Anti-Lag" : "off";
}

static bool has_ext(const rlvk_dev *d, const char *name)
{
    uint32_t n = 0;
    if (d->vkEnumerateDeviceExtensionProperties(d->phys, NULL, &n, NULL) != RLVK_SUCCESS || !n)
        return false;
    rlvk_extension_properties *e = calloc(n, sizeof *e);
    if (!e)
        return false;
    bool found = false;
    if (d->vkEnumerateDeviceExtensionProperties(d->phys, NULL, &n, e) >= RLVK_SUCCESS)
        for (uint32_t i = 0; i < n && !found; i++)
            found = !strcmp(e[i].extensionName, name);
    free(e);
    return found;
}

static bool wanted(void) { return rl_settings_def(RL_LOWLAT_KEY) && rl_setting_bool(RL_LOWLAT_KEY); }

void rl_lowlat_build(const rlvk_dev *d, rl_vkdev_build *b)
{
    g_asked_nv = g_asked_amd = false;
    if (!wanted() || !d->surfaces)
        return;
    bool nv = has_ext(d, "VK_NV_low_latency2"), amd = has_ext(d, "VK_AMD_anti_lag");
    rl_lowlat_kind k = rl_lowlat_pick(true, nv, amd);
    if (k == RL_LOWLAT_REFLEX && rl_vkdev_add_ext(b, "VK_NV_low_latency2"))
        g_asked_nv = true;
    else if (k == RL_LOWLAT_ANTILAG && rl_vkdev_add_ext(b, "VK_AMD_anti_lag")) {
        g_amd_feat.next = NULL;
        rl_vkdev_chain(b, &g_amd_feat);
        g_asked_amd = true;
    }
}

void rl_lowlat_start(const rlvk_dev *d)
{
    g_kind = RL_LOWLAT_OFF;
    if (g_asked_nv) {
        g_set_mode = (set_mode_fn)d->vkGetDeviceProcAddr(d->device, "vkSetLatencySleepModeNV");
        g_sleep = (sleep_fn)d->vkGetDeviceProcAddr(d->device, "vkLatencySleepNV");
        g_marker = (marker_fn)d->vkGetDeviceProcAddr(d->device, "vkSetLatencyMarkerNV");
        sem_type st = { ST_SEMAPHORE_TYPE, NULL, 1, 0 };
        rlvk_semaphore_create_info si = { .sType = RLVK_ST_SEMAPHORE_CREATE_INFO, .pNext = &st };
        if (g_set_mode && g_sleep && g_marker && d->checked_WaitSemaphores &&
            d->vkCreateSemaphore(d->device, &si, NULL, &g_sem) == RLVK_SUCCESS)
            g_kind = RL_LOWLAT_REFLEX;
    } else if (g_asked_amd) {
        g_anti_lag = (anti_lag_fn)d->vkGetDeviceProcAddr(d->device, "vkAntiLagUpdateAMD");
        if (g_anti_lag)
            g_kind = RL_LOWLAT_ANTILAG;
    }
    if (wanted())
        rl_log(RL_LOG_INFO, "gpu", "low latency: %s%s", rl_lowlat_name(g_kind),
               g_kind == RL_LOWLAT_OFF ? " (this GPU's driver has neither VK_NV_low_latency2 nor VK_AMD_anti_lag)" : "");
}

rl_lowlat_kind rl_lowlat_active(void) { return g_kind; }

bool rl_lowlat_wants_present_id(void) { return g_kind == RL_LOWLAT_REFLEX; }

const void *rl_lowlat_swapchain_chain(void) { return g_kind == RL_LOWLAT_REFLEX ? &g_sc : NULL; }

void rl_lowlat_swapchain_made(const rlvk_dev *d, rlvk_handle swapchain)
{
    if (g_kind != RL_LOWLAT_REFLEX)
        return;
    sleep_mode m = { ST_LATENCY_SLEEP_MODE, NULL, 1, 0, 0 };
    rlvk_result r = g_set_mode(d->device, swapchain, &m);
    if (r != RLVK_SUCCESS)
        rl_log(RL_LOG_WARN, "gpu", "Reflex: vkSetLatencySleepModeNV failed (VkResult %d)", (int)r);
}

void rl_lowlat_present_begin(const rlvk_dev *d, rlvk_handle swapchain, uint64_t id)
{
    if (g_kind == RL_LOWLAT_REFLEX && id) {
        marker_info m = { ST_SET_LATENCY_MARKER, NULL, id, MARKER_PRESENT_START };
        g_marker(d->device, swapchain, &m);
    } else if (g_kind == RL_LOWLAT_ANTILAG) {
        anti_lag_presentation p = { ST_ANTI_LAG_PRESENTATION, NULL, 1, id };
        anti_lag_data a = { ST_ANTI_LAG_DATA, NULL, 1, 0, &p };
        g_anti_lag(d->device, &a);
    }
}

void rl_lowlat_present_end(const rlvk_dev *d, rlvk_handle swapchain, uint64_t id)
{
    static uint64_t frame;
    if (g_kind == RL_LOWLAT_REFLEX && id) {
        marker_info m = { ST_SET_LATENCY_MARKER, NULL, id, MARKER_PRESENT_END };
        g_marker(d->device, swapchain, &m);
        sleep_info s = { ST_LATENCY_SLEEP, NULL, g_sem, ++g_sem_value };
        if (g_sleep(d->device, swapchain, &s) == RLVK_SUCCESS) {
            sem_wait w = { ST_SEMAPHORE_WAIT, NULL, 0, 1, &g_sem, &g_sem_value };
            rl_vkdev_result(d->checked_WaitSemaphores(d->device, &w, 100000000ull));
        }
    } else if (g_kind == RL_LOWLAT_ANTILAG) {
        anti_lag_presentation p = { ST_ANTI_LAG_PRESENTATION, NULL, 0, ++frame };
        anti_lag_data a = { ST_ANTI_LAG_DATA, NULL, 1, 0, &p };
        g_anti_lag(d->device, &a);
    }
}
