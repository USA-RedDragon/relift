/**
 * @file hwprofile.c
 * @brief The hardware profile (relift/hwprofile.h): the facts, the rules that pick every game's defaults from them,
 * and the profile file that says when the hardware changed.
 */
#include <relift/hwprofile.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/upscale.h>

#include "core.h"
#include "dlss.h"
#include "hwprofile_int.h"
#include "number.h"
#include "vendorup.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

/* ------------------------------------------------------------------ the rules (pure) */

/* GPU memory steps of the tiers in MB: 4.5, 6.5, 11.5 and 13 GB. 12 GB cards report 12,000 to 12,288 MB, and a 10 or
 * 11 GB card is tier 3. */
static const uint32_t g_tier_mb[] = { 4608, 6656, 11776, 13312 };

int rl_hw_tier(const rl_hw *h)
{
    if (h->shared_memory || !h->vram_mb)
        return 1;
    int t = 5;
    for (int i = 0; i < 4; i++)
        if (h->vram_mb <= g_tier_mb[i]) {
            t = i + 1;
            break;
        }
    if (h->ram_mb && h->ram_mb < 12288 && t > 2)
        t = 2;
    return t;
}

static void add(rl_hw_choice *c, const char *text)
{
    size_t n = strlen(c->why);
    snprintf(c->why + n, sizeof c->why - n, "%s%s", n ? "; " : "", text);
}

void rl_hw_choose(const rl_hw *h, rl_hw_choice *c)
{
    memset(c, 0, sizeof *c);
    c->tier = rl_hw_tier(h);
    c->upscaler = RL_UPSCALE_AUTO;
    c->quality = RL_UPSCALE_QUALITY_GAME;
    c->dlss_model = RL_DLSS_MODEL_AUTO;
    char b[160];
    if (h->shared_memory)
        add(c, "the GPU shares the system's memory: tier 1");
    else if (!h->vram_mb)
        add(c, "the GPU's memory is not known: tier 1");
    else {
        snprintf(b, sizeof b, "%u MB of GPU memory: tier %d", (unsigned)h->vram_mb, c->tier);
        add(c, b);
        if (h->ram_mb && h->ram_mb < 12288 && c->tier == 2 && h->vram_mb > g_tier_mb[1])
            add(c, "under 12 GB of RAM: held at tier 2");
    }
    static const uint32_t by_tier[] = { 0, 0, RL_UPSCALE_QUALITY_PERFORMANCE, RL_UPSCALE_QUALITY_BALANCED,
                                        RL_UPSCALE_QUALITY_QUALITY, RL_UPSCALE_QUALITY_QUALITY };
    static const char *const names[] = { "", "", "Performance", "Balanced", "Quality", "Quality" };
    if (c->tier >= 2 && h->dlss_ready) {
        c->upscaler = RL_UPSCALE_DLSS;
        c->quality = by_tier[c->tier];
        snprintf(b, sizeof b, "an NVIDIA GPU with matrix units and NVIDIA's DLSS file: DLSS %s", names[c->tier]);
        add(c, b);
    } else if (c->tier >= 2 && h->fsr4_ready) {
        c->upscaler = RL_UPSCALE_FSR4;
        c->quality = by_tier[c->tier];
        add(c, "the AMD Vulkan driver and library offer FSR 4");
    } else if (h->xess_ready) {
        c->upscaler = RL_UPSCALE_XESS;
        c->quality = c->tier >= 2 ? by_tier[c->tier] : RL_UPSCALE_QUALITY_PERFORMANCE;
        add(c, "the Vulkan driver and library offer XeSS");
    } else {
        add(c, h->vendor_id == RL_HW_NVIDIA && h->matrix && !h->dlss_ready
                   ? "the game's own upscaler, else relift's (DLSS can run here once NVIDIA's DLSS file is added)"
               : h->fp8_matrix ? "the game's own upscaler, else relift's (no FSR 4 provider found)"
                               : "the game's own upscaler, else relift's");
    }
    /* A shared-memory GPU beside 4 threads or fewer: a third of each side, a ninth of the pixels. */
    if (h->shared_memory && h->threads > 0 && h->threads <= 4) {
        c->quality = RL_UPSCALE_QUALITY_ULTRA_PERFORMANCE;
        add(c, "4 threads or fewer: drawn at 33%");
    }
    c->upscale_scale = c->tier >= 4 ? 0 : c->tier >= 2 ? 3 : 2;
    /* Qualcomm's Adreno has hardware multiply-add that the exact tables emulate step by step, and it is not
     * an NVIDIA GPU, whose results the console's math matches. */
    if (h->vendor_id == RL_HW_QUALCOMM) {
        c->native_math = true;
        add(c, "a Qualcomm GPU: native shader math (the setting gpu.math=exact keeps the console's results)");
    }
}

uint64_t rl_hw_fingerprint(const rl_hw *h)
{
    uint64_t f = 1469598103934665603ull;
    const uint64_t parts[] = { h->vendor_id, h->device_id,        h->vram_mb >> 8, h->screen_w,
                               h->screen_h,  h->dlss_ready,       h->fsr4_ready,   h->xess_ready, h->mesh,
                               h->shared_memory, (uint64_t)h->ram_mb >> 10 };
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++)
        f = (f ^ parts[i]) * 1099511628211ull;
    return f;
}

float rl_upscale_quality_share(uint32_t q)
{
    static const float share[] = { 0.0f, 1.0f, 2.0f / 3.0f, 0.58f, 0.5f, 1.0f / 3.0f };
    return q < RL_UPSCALE_QUALITIES ? share[q] : 0.0f;
}

float rl_upscale_share(void)
{
    if (rl_post_ssaa_scale() || rl_upscale_native_aa(rl_setting_enum("picture.aa")) != RL_UPSCALE_OFF)
        return 1.0f;
    uint32_t q = rl_setting_enum("picture.upscale_quality");
    if (q == RL_UPSCALE_QUALITY_GAME) {
        /* A game drawing at output size has no upscale pass for a requested provider to replace. */
        uint32_t u = rl_setting_enum("picture.upscaler");
        if (u == RL_UPSCALE_DLSS || u == RL_UPSCALE_FSR4 || u == RL_UPSCALE_XESS)
            q = RL_UPSCALE_QUALITY_QUALITY;
    }
    return rl_upscale_quality_share(q);
}

void rl_hw_describe(const rl_hw *h, char *out, size_t size)
{
    snprintf(out, size, "%s (driver %s), %u MB %s memory%s%s, CPU %s, %u cores (%u fast), %u threads, %u MB of RAM",
             h->gpu[0] ? h->gpu : "unknown GPU", h->driver[0] ? h->driver : "?", (unsigned)h->vram_mb,
             h->shared_memory ? "shared" : "own", h->matrix ? ", matrix units" : "", h->dlss_ready ? ", DLSS ready" : "",
             h->cpu[0] ? h->cpu : "unknown", (unsigned)h->cores, (unsigned)h->big_cores, (unsigned)h->threads,
             (unsigned)h->ram_mb);
}

/* ------------------------------------------------------------------ CPU and memory */

#if !defined(_WIN32) && !defined(__APPLE__)
static long read_long(const char *path)
{
    FILE *f = fopen(path, "r");
    long v = -1;
    if (f) {
        if (fscanf(f, "%ld", &v) != 1)
            v = -1;
        fclose(f);
    }
    return v;
}
#endif

void rl_hw_cpu(rl_hw *h)
{
#if defined(_WIN32)
    MEMORYSTATUSEX m = { .dwLength = sizeof m };
    if (GlobalMemoryStatusEx(&m))
        h->ram_mb = (uint32_t)(m.ullTotalPhys >> 20);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    h->threads = si.dwNumberOfProcessors;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    uint8_t *buf = len ? malloc(len) : NULL;
    if (buf && GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
        BYTE top = 0;
        uint32_t n = 0, at_top = 0;
        for (DWORD o = 0; o < len;) {
            PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX e = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + o);
            n++;
            if (e->Processor.EfficiencyClass > top)
                top = e->Processor.EfficiencyClass, at_top = 0;
            if (e->Processor.EfficiencyClass == top)
                at_top++;
            o += e->Size;
        }
        h->cores = n;
        h->big_cores = at_top;
    }
    free(buf);
#elif defined(__APPLE__)
    uint64_t mem = 0;
    int v = 0;
    size_t sz = sizeof mem;
    if (!sysctlbyname("hw.memsize", &mem, &sz, NULL, 0))
        h->ram_mb = (uint32_t)(mem >> 20);
    sz = sizeof v;
    if (!sysctlbyname("hw.logicalcpu", &v, &sz, NULL, 0))
        h->threads = (uint32_t)v;
    sz = sizeof v;
    if (!sysctlbyname("hw.physicalcpu", &v, &sz, NULL, 0))
        h->cores = (uint32_t)v;
    sz = sizeof v;
    h->big_cores = !sysctlbyname("hw.perflevel0.physicalcpu", &v, &sz, NULL, 0) ? (uint32_t)v : h->cores;
    sz = sizeof h->cpu;
    if (sysctlbyname("machdep.cpu.brand_string", h->cpu, &sz, NULL, 0))
        h->cpu[0] = 0;
#else
    long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page > 0)
        h->ram_mb = (uint32_t)(((uint64_t)pages * (uint64_t)page) >> 20);
    long n = sysconf(_SC_NPROCESSORS_CONF);
    h->threads = n > 0 ? (uint32_t)n : 0;
    /* Physical cores: distinct (package, core) pairs; the fast class: cores whose top clock is within 10% of the
     * highest (Android's big.LITTLE, Intel's P and E cores). */
    enum { MAXC = 1024 };
    static long key[MAXC], freq[MAXC];
    uint32_t nk = 0;
    long top = 0;
    for (long i = 0; i < n && i < MAXC; i++) {
        char p[160];
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%ld/topology/core_id", i);
        long core = read_long(p);
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%ld/topology/physical_package_id", i);
        long pkg = read_long(p);
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", i);
        long f = read_long(p);
        if (core < 0)
            continue;
        long k = (pkg < 0 ? 0 : pkg) * 65536 + core;
        uint32_t j = 0;
        while (j < nk && key[j] != k)
            j++;
        if (j == nk) {
            key[nk] = k;
            freq[nk++] = f;
        }
        if (f > top)
            top = f;
    }
    h->cores = nk;
    h->big_cores = 0;
    for (uint32_t j = 0; j < nk; j++)
        if (top <= 0 || freq[j] * 10 >= top * 9)
            h->big_cores++;
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        if (strncmp(line, "model name", 10) && strncmp(line, "Hardware", 8))
            continue;
        char *c = strchr(line, ':');
        if (!c)
            continue;
        c++;
        while (*c == ' ' || *c == '\t')
            c++;
        c[strcspn(c, "\n")] = 0;
        snprintf(h->cpu, sizeof h->cpu, "%s", c);
        break;
    }
    if (f)
        fclose(f);
#if defined(__ANDROID__)
    char soc[PROP_VALUE_MAX] = "";
    if (__system_property_get("ro.soc.model", soc) > 0)
        snprintf(h->cpu, sizeof h->cpu, "%s", soc);
#endif
#endif
}

/* ------------------------------------------------------------------ the GPU */

void rl_hw_gpu_facts(rl_hw *h, const rl_hw_gpu_in *g)
{
    h->vendor_id = g->vendor_id;
    h->device_id = g->device_id;
    snprintf(h->gpu, sizeof h->gpu, "%s", g->name);
    uint32_t v = g->driver_version;
    if (g->vendor_id == RL_HW_NVIDIA)
        snprintf(h->driver, sizeof h->driver, "%u.%u", v >> 22, (v >> 14) & 0xff);
    else
        snprintf(h->driver, sizeof h->driver, "%u.%u.%u", v >> 22, (v >> 12) & 0x3ff, v & 0xfff);
    /* VkPhysicalDeviceType: 1 integrated, 2 discrete, 3 virtual, 4 CPU. Anything but discrete shares memory. */
    h->shared_memory = g->device_type != 2;
    uint64_t best = 0;
    for (uint32_t i = 0; i < g->heap_count; i++)
        if ((g->heap_flags[i] & 1u) && g->heap_size[i] > best)
            best = g->heap_size[i];
    h->vram_mb = (uint32_t)(best >> 20);
    h->matrix = false;
    h->mesh = false;
    h->fp8_matrix = false;
    for (uint32_t i = 0; i < g->ext_count; i++) {
        const char *e = g->exts[i];
        if (!strcmp(e, "VK_KHR_cooperative_matrix") || !strcmp(e, "VK_NV_cooperative_matrix"))
            h->matrix = true;
        else if (!strcmp(e, "VK_EXT_mesh_shader"))
            h->mesh = true;
        else if (!strcmp(e, "VK_EXT_shader_float8"))
            h->fp8_matrix = g->vendor_id == RL_HW_AMD;
    }
    h->dlss_ready = g->vendor_id == RL_HW_NVIDIA && h->matrix && g->dlss_installed;
    h->fsr4_ready = g->vendor_id == RL_HW_AMD && g->fsr4_provider;
    h->xess_ready = g->xess_ready;
}

/* ------------------------------------------------------------------ the profile file and the settings */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_hw g_hw;
static bool g_known;

bool rl_hwprofile_get(rl_hw *out)
{
    pthread_mutex_lock(&g_lock);
    bool k = g_known;
    if (k)
        *out = g_hw;
    pthread_mutex_unlock(&g_lock);
    return k;
}

static bool profile_path(char *out, size_t size)
{
    const char *e = getenv("RELIFT_PROFILE_FILE");
    if (e && *e) {
        snprintf(out, size, "%s", e);
        return true;
    }
    char dir[4096];
    if (!rl_settings_user_dir(dir, sizeof dir, "relift"))
        return false;
#if defined(_WIN32)
    _mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
    int n = snprintf(out, size, "%s/profile.json", dir);
    return n > 0 && (size_t)n < size;
}

/** @brief The fingerprint stored in the profile file, or 0. */
static uint64_t stored_fingerprint(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    const char *p = strstr(buf, "\"fingerprint\"");
    if (!p || !(p = strchr(p, ':')) || !(p = strchr(p, '"')))
        return 0;
    return strtoull(p + 1, NULL, 16);
}

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            fputc('\\', f);
        if ((unsigned char)*s >= 0x20)
            fputc(*s, f);
    }
    fputc('"', f);
}

static void save(const char *path, const rl_hw *h, const rl_hw_choice *c, uint64_t fp)
{
    char tmp[4200];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    fprintf(f, "{\n  \"fingerprint\": \"%016llx\",\n  \"gpu\": ", (unsigned long long)fp);
    json_str(f, h->gpu);
    fprintf(f, ",\n  \"driver\": ");
    json_str(f, h->driver);
    fprintf(f,
            ",\n  \"vendor_id\": %u,\n  \"device_id\": %u,\n  \"shared_memory\": %s,\n  \"vram_mb\": %u,\n"
            "  \"matrix\": %s,\n  \"mesh\": %s,\n  \"dlss_ready\": %s,\n"
            "  \"fsr4_ready\": %s,\n  \"xess_ready\": %s,\n  \"cpu\": ",
            h->vendor_id, h->device_id, h->shared_memory ? "true" : "false", h->vram_mb, h->matrix ? "true" : "false",
            h->mesh ? "true" : "false", h->dlss_ready ? "true" : "false",
            h->fsr4_ready ? "true" : "false", h->xess_ready ? "true" : "false");
    json_str(f, h->cpu);
    fprintf(f,
            ",\n  \"cores\": %u,\n  \"big_cores\": %u,\n  \"threads\": %u,\n  \"ram_mb\": %u,\n  \"tier\": %d,\n"
            "  \"upscaler\": \"%s\",\n  \"upscale_quality\": %u,\n  \"upscale_scale\": %d,\n  \"why\": ",
            h->cores, h->big_cores, h->threads, h->ram_mb, c->tier, rl_upscale_name(c->upscaler), c->quality,
            c->upscale_scale);
    json_str(f, c->why);
    fprintf(f, "\n}\n");
    bool ok = !ferror(f);
    ok = !fclose(f) && ok;
    if (ok) {
#if defined(_WIN32)
        if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            remove(tmp);
#else
        rename(tmp, path);
#endif
    } else {
        remove(tmp);
    }
}

static const char *const g_quality_names[] = { "game", "native", "quality", "balanced", "performance",
                                               "ultra_performance" };

void rl_hwprofile_apply(const rl_hw *h)
{
    rl_hw_choice c;
    rl_hw_choose(h, &c);
    pthread_mutex_lock(&g_lock);
    g_hw = *h;
    g_known = true;
    pthread_mutex_unlock(&g_lock);
    char line[768];
    rl_hw_describe(h, line, sizeof line);
    if (!rl_setting_bool("profile")) {
        rl_log(RL_LOG_INFO, "profile", "off (profile=false): relift's own defaults; it would choose: %s (%s)", c.why,
               line);
        return;
    }
    rl_settings_profile("picture.upscaler", rl_upscale_name(c.upscaler));
    rl_settings_profile("picture.upscale_quality", g_quality_names[c.quality]);
    char scale[16];
    snprintf(scale, sizeof scale, "%d", c.upscale_scale);
    rl_settings_profile("picture.upscale_scale", scale);
    rl_settings_profile("gpu.math", c.native_math ? "native" : "exact");
    uint64_t fp = rl_hw_fingerprint(h);
    char path[4200];
    uint64_t was = profile_path(path, sizeof path) ? stored_fingerprint(path) : 0;
    rl_log(RL_LOG_INFO, "profile", "%s: %s (%s)",
           !path[0] ? "this run" : !was ? "first start" : was != fp ? "the hardware changed" : "the same hardware", c.why,
           line);
    if (path[0] && was != fp)
        save(path, h, &c, fp);
}

void rl_hwprofile_device(const rl_hw_gpu_in *g)
{
    rl_hw h;
    memset(&h, 0, sizeof h);
    rl_hw_cpu(&h);
    rl_hw_gpu_facts(&h, g);
    h.fsr4_ready = rl_vendor_ready(RL_VENDOR_FSR4, g->device, NULL, 0);
    h.xess_ready = rl_vendor_ready(RL_VENDOR_XESS, g->device, NULL, 0);
    const char *vram = getenv("RELIFT_PROFILE_VRAM_MB");
    if (vram) {
        uint64_t value;
        char error[160];
        if (!rl_number_u64("RELIFT_PROFILE_VRAM_MB", vram, 10, 0, UINT32_MAX, &value, error, sizeof error)) {
            fprintf(stderr, "%s\n", error);
            exit(2);
        }
        h.vram_mb = (uint32_t)value;
    }
    rl_hwprofile_apply(&h);
}

bool rl_hw_dlss_installed(char *why, size_t size) { return rl_dlss_installed(why, size); }
