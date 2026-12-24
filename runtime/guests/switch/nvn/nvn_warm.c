#include "nvn_memory.h"
/**
 * @file nvn_warm.c
 * @brief The shader warm-up: the host driver's compile of the programs a game
 * uses, done by worker threads ahead of the draws that need them.
 *
 * A draw's pipeline depends on state the game sets as it draws, but the
 * expensive part of it, the driver lowering each shader stage to GPU code,
 * depends only on the stage's module and specialization constants. The
 * warm-up makes that part (nvn_pipe.h: a pre-raster library of a vertex
 * program, a fragment library of a fragment program, a compute pipeline of a
 * compute program, whose workgroup size the game's control section holds), so
 * a draw only links libraries.
 *
 * Three things feed it:
 *
 * - The programs the game registers (nvnProgramSetShaders), as it registers
 *   them: a game builds its programs when it loads, well before the first
 *   draw that uses them, so the compile runs beside the loading.
 * - The programs and pipelines earlier launches recorded (nvn_pipe.h), made
 *   from the first submit on, so a later launch has every program of a play
 *   ready before the game asks for any (and finds them in the driver's
 *   pipeline cache). The first submit waits before taking the replay lock: otherwise a cold replay can run
 *   ahead of the workers and compile hundreds of missing pipelines while holding that lock.
 *
 * - The rest of the build's shader table, after the recorded pipelines: in
 *   the background, behind the draws (all workers run at lower priority), and
 *   neither counted on the compile screen nor waited for by the first submit.
 *   A combat or scene the record has not seen then finds its programs made.
 *
 * RELIFT_PIPELINE_WARM is "registered" (the default: all of the above), "recorded" (as "registered" without the
 * background pass over the rest of the table, so a measured window sees no compile of its own making),
 * "all" (the table counted and waited for like the record), "all-background"
 * (as "all", and the first submit does not wait at all) or "off".
 *
 * A draw that needs a library or pipeline a worker is making waits for it;
 * one nobody has started it makes itself.
 *
 * The compile screen (relift/warmup.h) shows the launch warm-up's own counters, the programs finished and refused of
 * the total, once it has run for SCREEN_NS: a warm-up the driver's pipeline cache answers ends before that and shows
 * nothing. RELIFT_PIPELINE_WARM_WAIT=0 opts out of waiting, showing a corner card over the running game.
 */
#include "nvn_module.h"
#include "place.h"
#include <relift/hwprofile.h>
#include <relift/thread_name.h>
#include "nvn_pipe.h"

#include <relift/warmup.h>

#include "core.h"
#include "prefetch.h"
#include "nvn_vk.h"
#include "vkdev.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif
#if defined(__linux__)
#include <errno.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

/** @brief A program to warm: its key, stage and, for a compute program, workgroup size. */
typedef struct job {
    char key[65];
    uint32_t stage;
    uint32_t wg[3];
} job;

/** @brief The launch workers whose items the warm-up watches for slow compiles. */
#define WARM_SLOTS 256u

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cv;
    job *queue;
    uint32_t nqueue, capqueue, active;
    bool pool_started;
    bool launched, all, trained;
    uint32_t total, done, nrecorded, nshader, failed, started, exited;
    uint32_t *records;
    nvn_warm_cursor cursor;
    /** @brief The table programs made after the counted items (nvn_warm_plan.extra), and whether the counted ones are done. */
    uint32_t extra;
    bool counted_done;
    /** @brief The launch items the driver refused: how many, and the keys of the first MAX_FAIL_KEYS for the report. */
    uint32_t lfailed, nfailkeys;
    /** @brief Each refused item's key and why, tab separated. */
    char (*failkeys)[270];
    /** @brief The counted pass has published its pipelines and finished saving. */
    bool ready;
    /** @brief The RELIFT_WARM_THREADS count, 0 when unset. */
    uint32_t forced;
    /** @brief The counted items the warm-up stopped waiting for because the driver took past the slow limit. */
    uint32_t slow;
    /** @brief Per launch worker, the counted item it is making: when it began (0: none), its key, and whether the
     * warm-up stopped waiting for it. */
    struct {
        uint64_t start;
        bool released;
        char key[65];
    } busy[WARM_SLOTS];
    uint64_t t0, last_log;
} W = { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

/** @brief The calling launch worker's place in W.busy. */
static _Thread_local uint32_t t_busy;
static _Atomic uint32_t g_busy_next;

/** @brief How long the launch warm-up runs before the compile screen shows: a warm start never shows it. */
#define SCREEN_NS (1000ull * 1000000ull)

/** @brief The refused programs the report names. */
#define MAX_FAIL_KEYS 4096

/** @brief Why the calling worker's last item failed, for the report and the log. */
static _Thread_local char t_fail[200];

/** @brief Notes why the calling worker's item failed. */
static void fail_why(const char *why)
{
    snprintf(t_fail, sizeof t_fail, "%s", why);
}

static const nvn_pipe_rec *launch_record(uint32_t i)
{
    return nvn_pipe_recorded_at(W.records ? W.records[i] : i);
}

/**
 * @brief Notes a refused launch item for the report (W.lock held): the key of its program, or of its pipeline's first
 * stage, with why it failed (t_fail).
 */
static void note_failed(uint32_t i, const char failed_key[65])
{
    const char *key = failed_key;
    char tablekey[65] = "";
    if (!key[0] && i < W.nrecorded) {
        const nvn_pipe_rec *rec = launch_record(i);
        for (uint32_t k = 0; rec && k < 6 && !key[0]; k++)
            key = rec->keys[k];
    } else if (i >= W.nrecorded && nvn_shader_key_at(i - W.nrecorded, tablekey)) {
        key = tablekey;
    }
    rl_log(RL_LOG_INFO, "nvn", "warm-up: item %u (%s %s) failed: %s", i, i < W.nrecorded ? "recorded" : "table",
           key[0] ? key : "with no key", t_fail[0] ? t_fail : "no reason was noted");
    if (!key[0] || W.nfailkeys >= MAX_FAIL_KEYS)
        return;
    if (!W.failkeys && !(W.failkeys = calloc(MAX_FAIL_KEYS, sizeof *W.failkeys)))
        return;
    snprintf(W.failkeys[W.nfailkeys++], sizeof *W.failkeys, "%.64s\t%s", key, t_fail[0] ? t_fail : "no reason was noted");
}

/** @brief Writes the report of the programs the driver refused and tells the screen where it is (W.lock held). */
static void write_failed_report(void)
{
    if (!W.lfailed && !W.slow)
        return;
    size_t cap = 512 + (size_t)W.nfailkeys * 275;
    char *text = malloc(cap);
    if (!text)
        return;
    int n = snprintf(text, cap,
                     "relift shader report\n\nThe GPU driver turned down %u and took minutes over %u of %u shaders while "
                     "relift prepared the graphics at launch. The game can still run, but some effects may be missing "
                     "or look wrong, or a scene may wait for its shaders. Updating the GPU driver may fix this.\n\n%u "
                     "shader%s, by their keys in the build's shader table%s, each with why:\n",
                     W.lfailed, W.slow, W.total, W.lfailed + W.slow, W.lfailed + W.slow == 1 ? "" : "s",
                     W.nfailkeys < W.lfailed + W.slow ? " (the first ones)" : "");
    for (uint32_t i = 0; i < W.nfailkeys && n > 0 && (size_t)n + 275 < cap; i++)
        n += snprintf(text + n, cap - (size_t)n, "%s\n", W.failkeys[i]);
    char path[1300];
    if (n > 0 && rl_report_write("relift-shaders", text, (size_t)n, path, sizeof path) == 0)
        rl_warmup_set_report(path);
    free(text);
}

/** @brief Memory one compile may take: a driver compile of a large translated program was measured at 2.4 GiB. */
#define COMPILE_MEMORY (4ull << 30)

/**
 * @brief The workers to start: one per processor, and no more than the
 * memory available (Linux) or installed (elsewhere) holds at COMPILE_MEMORY
 * each, so that a worker per processor of a big machine does not run it out
 * of memory. RELIFT_WARM_THREADS can lower this ceiling: more compiles at once also
 * use up the process's memory mappings faster (a driver compile maps many
 * blocks), which maps_check watches.
 */
uint32_t nvn_warm_workers(uint32_t cpus, uint64_t ram, uint32_t big, bool measured)
{
    uint32_t limit = cpus > 1 ? cpus - 1 : 1;
    if (measured)
        return big && big < limit ? big : limit;
    uint64_t by_memory = ram / COMPILE_MEMORY;
#if defined(__linux__)
    if (!by_memory)
        by_memory = 1;
#endif
    return by_memory && by_memory < limit ? (uint32_t)by_memory : limit;
}

static uint32_t worker_count(bool measured)
{
    uint64_t ram = 0;
#if defined(__linux__)
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t cpus = n > 0 ? (uint32_t)n : 1u;
    ram = rl_linux_memory_available();
#elif defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uint32_t cpus = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1u;
    MEMORYSTATUSEX ms = { .dwLength = sizeof ms };
    if (GlobalMemoryStatusEx(&ms))
        ram = ms.ullTotalPhys;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t cpus = n > 0 ? (uint32_t)n : 1u;
    long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && size > 0)
        ram = (uint64_t)pages * (uint64_t)size;
    FILE *f = fopen("/proc/meminfo", "r");
    char line[128];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long long kib;
        if (sscanf(line, "MemAvailable: %llu kB", &kib) == 1) {
            ram = kib << 10;
            break;
        }
    }
    if (f)
        fclose(f);
#endif
    uint32_t big = 0;
#if defined(__ANDROID__)
    rl_hw hw;
    if (measured && rl_hwprofile_get(&hw))
        big = hw.big_cores;
#endif
    uint32_t limit = nvn_warm_workers(cpus, ram, big, measured);
    const char *want = getenv("RELIFT_WARM_THREADS");
    if (want && atoi(want) > 0) {
        cpus = (uint32_t)atoi(want);
        W.forced = cpus;
    }
    return cpus < limit ? cpus : limit;
}

bool nvn_warm_maps_note(uint64_t count, uint64_t limit, uint32_t forced, char *buf, size_t n)
{
    if (!limit || count * 4 < limit * 3)
        return false;
    char why[128] = "";
    if (forced)
        snprintf(why, sizeof why, "; RELIFT_WARM_THREADS=%u runs that many compiles at once and skips the memory rule",
                 forced);
    snprintf(buf, n,
             "the process holds %llu memory mappings of the %llu vm.max_map_count allows: the driver's shader compiles "
             "use them up, and at the limit allocations and thread creation fail%s",
             (unsigned long long)count, (unsigned long long)limit, why);
    return true;
}

/** @brief Logs nvn_warm_maps_note's warning once when this process's mappings run high (Linux and Android). */
static void maps_check(void)
{
#if defined(__linux__)
    static bool warned;
    if (warned)
        return;
    unsigned long long limit = 0, count = 0;
    FILE *f = fopen("/proc/sys/vm/max_map_count", "r");
    if (f) {
        if (fscanf(f, "%llu", &limit) != 1)
            limit = 0;
        fclose(f);
    }
    f = limit ? fopen("/proc/self/maps", "r") : NULL;
    if (!f)
        return;
    char chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, f)) > 0)
        for (size_t i = 0; i < got; i++)
            count += chunk[i] == '\n';
    fclose(f);
    char msg[512];
    if (nvn_warm_maps_note(count, limit, W.forced, msg, sizeof msg)) {
        warned = true;
        rl_log(RL_LOG_WARN, "nvn", "%s", msg);
    }
#endif
}

/** @brief The key of a draw that uses module m alone in its stage with the specialization constants it starts with. */
void nvn_warm_key(nvn_pipe_key *k, nvn_module *m, uint32_t stage)
{
    nvn_gfx st;
    memset(&st, 0, sizeof st);
    nvn_gfx_init(&st);
    memset(k, 0, sizeof *k);
    k->mods[stage] = stage == 0 ? nvn_module_vertex_default(m) : m->id;
    nvn_module_default_spec(m, &k->nspec[stage], k->spec_map[stage], k->spec[stage]);
    if (stage == 1 && m->alpha_test && k->nspec[stage] < NVN_MAX_SPECS) {
        k->spec_map[stage][k->nspec[stage]] = (VkSpecializationMapEntry){ ALPHA_FUNC_SPEC, 4 * k->nspec[stage], 4 };
        k->spec[stage][k->nspec[stage]++] = NVN_ALPHA_ALWAYS;
    }
    /* Like a2c_spec on the first draw: disabled coverage still writes a full sample mask. */
    if (stage == 1 && m->a2c && k->nspec[stage] < NVN_MAX_SPECS) {
        k->spec_map[stage][k->nspec[stage]] = (VkSpecializationMapEntry){ A2C_SPEC, 4 * k->nspec[stage], 4 };
        k->spec[stage][k->nspec[stage]++] = nvn_a2c_spec_value(0, false);
    }
    nvn_spec_sort(&k->nspec[stage], k->spec_map[stage], k->spec[stage]);
    k->polygon = VK_POLYGON_MODE_FILL;
    k->negative_one_to_one = nvn_device_depth_mode() == 0;
    k->sample_mask = st.sample_mask & 1u;
    k->viewport_swizzle = st.viewport_swizzle[0];
    k->depth_clamp = st.depth_clamp;
}

/** @brief The system's samples for the compile gate: /proc/meminfo and /proc/self/status (Linux and Android). */
static uint64_t proc_kib(const char *path, const char *field)
{
    FILE *f = fopen(path, "r");
    char line[256];
    unsigned long long kib = 0;
    size_t n = strlen(field);
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, field, n) && line[n] == ':') {
            kib = strtoull(line + n + 1, NULL, 10);
            break;
        }
    if (f)
        fclose(f);
    return (uint64_t)kib << 10;
}

static uint64_t sys_avail(void)
{
#if defined(__linux__)
    uint64_t available = rl_linux_memory_available();
    return available ? available : 1;
#else
    return proc_kib("/proc/meminfo", "MemAvailable");
#endif
}

static uint64_t sys_peak(void) { return proc_kib("/proc/self/status", "VmHWM"); }

static uint64_t sys_rss(void) { return proc_kib("/proc/self/status", "VmRSS"); }

/** @brief Writes 5 to clear_refs: the kernel restarts VmHWM at the current RSS. */
static void sys_reset_peak(void)
{
    FILE *f = fopen("/proc/self/clear_refs", "w");
    if (f) {
        fputs("5", f);
        fclose(f);
    }
}

/** @brief The compiles whose start the gate keeps; more run without one and never count as slow. */
#define GATE_PLACES 128u

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cv;
    nvn_gate_src src;
    uint32_t wanted, running, high;
    uint64_t reserve, est, idle_rss;
    /** @brief The most compiles in flight at once since the gate was last idle. */
    uint32_t busy_max;
    /** @brief How long a lone compile waits for memory before it runs anyway, and how many ran so. */
    uint32_t lone_wait_ms, lone_runs;
    uint64_t lone_level;
    /** @brief When each compile in the gate entered (0: a free place), and how long one runs before it counts as slow. */
    uint64_t since[GATE_PLACES];
    uint32_t slow_ms;
} G = { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .wanted = 0xffffffffu, .lone_wait_ms = 2000 };

/** @brief The place in G.since of the calling thread's compile, plus one (0: none). */
static _Thread_local uint32_t t_gate_place;

uint32_t nvn_warm_gate_fit(uint64_t avail, uint64_t reserve, uint64_t est, uint64_t in_use, uint32_t running, uint32_t wanted)
{
    if (running >= wanted || avail < reserve)
        return 0;
    if (!est)
        return running ? 0 : 1;
    uint64_t committed = (uint64_t)running * est;
    uint64_t remaining = committed > in_use ? committed - in_use : 0;
    if (avail < reserve + remaining)
        return 0;
    uint64_t n = (avail - reserve - remaining) / est;
    return n < wanted - running ? (uint32_t)n : wanted - running;
}

void nvn_gate_init(const nvn_gate_src *src, uint32_t wanted, uint64_t reserve)
{
    pthread_mutex_lock(&G.lock);
    G.src = src ? *src : (nvn_gate_src){ sys_avail, sys_peak, sys_rss, sys_reset_peak };
    G.wanted = wanted ? wanted : 1u;
    G.reserve = reserve;
    G.est = 0;
    /* Compiles already inside (the replay worker's of the first submit, made before the warm-up launches) stay
     * counted: zeroing the count let their leaves take it below zero, and every later compile waited for good. */
    G.high = G.busy_max = G.running;
    G.lone_runs = 0;
    G.lone_level = 0;
    pthread_mutex_unlock(&G.lock);
}

/** @brief The compiles this thread has open at the gate: one made inside another (a warm-up item that makes libraries) is the outer's. */
static _Thread_local uint32_t t_gate_depth;

void nvn_gate_set_lone_wait(uint32_t ms) { G.lone_wait_ms = ms; }

void nvn_gate_set_slow_ms(uint32_t ms)
{
    pthread_mutex_lock(&G.lock);
    G.slow_ms = ms;
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.lock);
}

/** @brief How long a compile runs before it counts as slow, in nanoseconds. */
static uint64_t slow_ns(void)
{
    if (G.slow_ms)
        return (uint64_t)G.slow_ms * 1000000ull;
    const char *s = getenv("RELIFT_WARM_SLOW_S");
    uint64_t secs = s && atoi(s) > 0 ? (uint64_t)atoi(s) : 30;
    return secs * 1000000000ull;
}

/**
 * @brief The compiles in the gate that have run past the slow limit (G.lock held). While the game presents the
 * warm-up compiles one program at a time, but one of these no longer holds the rest: it may run for minutes (or never
 * end), and every other program would wait behind it.
 */
static uint32_t slow_running(uint64_t now)
{
    uint32_t n = 0;
    uint64_t limit = slow_ns();
    for (uint32_t i = 0; i < GATE_PLACES; i++)
        n += G.since[i] && now - G.since[i] >= limit;
    return n;
}

uint32_t nvn_gate_lone_runs(void) { return G.lone_runs; }

uint64_t nvn_warm_reserve_mb(uint64_t total_mb)
{
    if (!total_mb)
        return 2048;
    return total_mb / 8 < 4096 ? total_mb / 8 : 4096;
}

static int64_t replay_until;

void nvn_warm_activity(bool presenting)
{
    if (!presenting && !__atomic_load_n(&replay_until, __ATOMIC_RELAXED))
        return;
    int64_t until = (int64_t)rl_clock_ns() + 250000000;
    __atomic_store_n(&replay_until, presenting ? until : -until, __ATOMIC_RELAXED);
}

static bool replay_active(bool in_frame)
{
    int64_t until = __atomic_load_n(&replay_until, __ATOMIC_RELAXED);
    return (!in_frame || until < 0) && (int64_t)rl_clock_ns() < (until < 0 ? -until : until);
}

static void gate_enter(bool background)
{
    if (t_gate_depth++)
        return;
    pthread_mutex_lock(&G.lock);
    struct timespec until = { 0, 0 };
    bool timed = false;
    while (background) {
        if (G.running > slow_running(rl_clock_ns()) && replay_active(false)) {
            struct timespec step;
            clock_gettime(CLOCK_REALTIME, &step);
            step.tv_nsec += 50 * 1000000L;
            if (step.tv_nsec >= 1000000000L) {
                step.tv_sec++;
                step.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&G.cv, &G.lock, &step);
            continue;
        }
        /* The process's size is read before the free memory: what running compiles take between the two reads then
         * lowers the free memory and is still counted as owed. Read the other way round, it was counted as taken
         * (not owed) and as free at once, and one compile too many got in (the gate test failed 1 run in ~130). */
        uint64_t rss = G.src.rss ? G.src.rss() : 0;
        uint64_t avail = G.src.avail ? G.src.avail() : 0;
        uint32_t may;
        if (!avail) {
            may = G.running < G.wanted;
        } else {
            uint64_t in_use = G.running && rss > G.idle_rss ? rss - G.idle_rss : 0;
            may = nvn_warm_gate_fit(avail, G.reserve, G.est, in_use, G.running, G.wanted);
        }
        if (may) {
            if (!G.running && avail)
                G.lone_level = 0;
            break;
        }
        if (!G.running) {
            if (G.lone_level && avail >= G.lone_level)
                break;
            /* Nothing runs that could give memory back: wait for it a while, then go on, since the draw (or the
             * warm-up) that asked would stall for good otherwise. */
            struct timespec now;
            clock_gettime(CLOCK_REALTIME, &now);
            if (!timed) {
                timed = true;
                until = now;
                until.tv_sec += G.lone_wait_ms / 1000;
                until.tv_nsec += (long)(G.lone_wait_ms % 1000) * 1000000L;
                if (until.tv_nsec >= 1000000000L) {
                    until.tv_sec++;
                    until.tv_nsec -= 1000000000L;
                }
            }
            if (now.tv_sec > until.tv_sec || (now.tv_sec == until.tv_sec && now.tv_nsec >= until.tv_nsec)) {
                G.lone_runs++;
                G.lone_level = avail;
                rl_log(RL_LOG_WARN, "nvn",
                       "a shader compile runs with %llu MiB available (%llu MiB kept free, a compile of this size takes "
                       "%llu MiB): nothing else is compiling, so waiting longer would stall",
                       (unsigned long long)(avail >> 20), (unsigned long long)(G.reserve >> 20),
                       (unsigned long long)(G.est >> 20));
                break;
            }
            struct timespec step = now;
            step.tv_nsec += 20 * 1000000L;
            if (step.tv_nsec >= 1000000000L) {
                step.tv_sec++;
                step.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&G.cv, &G.lock, &step);
            continue;
        }
        pthread_cond_wait(&G.cv, &G.lock);
    }
    if (!G.running) {
        if (G.src.reset_peak)
            G.src.reset_peak();
        G.idle_rss = G.src.rss ? G.src.rss() : 0;
        G.busy_max = 0;
    }
    G.running++;
    if (G.running > G.high)
        G.high = G.running;
    if (G.running > G.busy_max)
        G.busy_max = G.running;
    for (uint32_t i = 0; i < GATE_PLACES && !t_gate_place; i++)
        if (!G.since[i]) {
            G.since[i] = rl_clock_ns();
            t_gate_place = i + 1;
        }
    pthread_mutex_unlock(&G.lock);
}

/** @brief Frees the calling thread's place in G.since (G.lock held). */
static void gate_free_place(void)
{
    if (t_gate_place)
        G.since[t_gate_place - 1] = 0;
    t_gate_place = 0;
}

void nvn_gate_enter(void) { gate_enter(nvn_pipe_is_warm_worker()); }

void nvn_gate_enter_warm(void) { gate_enter(true); }

void nvn_gate_leave(void)
{
    if (--t_gate_depth)
        return;
    pthread_mutex_lock(&G.lock);
    if (G.src.peak && G.busy_max) {
        /* What the process held at its peak since the last compile left and no longer holds: the compile's scratch.
         * Memory the rest of the process took meanwhile and still holds (a scene's textures loaded during a long
         * warm-up) is in both and cancels; growth since the busy period began counted it as one compile's. Several
         * compiles at the peak: the whole difference is one compile's, since one big program beside small ones
         * cannot be told from equal shares. */
        uint64_t peak = G.src.peak(), rss = G.src.rss ? G.src.rss() : G.idle_rss;
        uint64_t each = peak > rss ? peak - rss : 0;
        if (each > G.est)
            G.est = each;
        if (G.src.reset_peak)
            G.src.reset_peak();
    }
    G.running--;
    gate_free_place();
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.lock);
}

uint32_t nvn_gate_pause(void)
{
    uint32_t depth = t_gate_depth;
    if (!depth)
        return 0;
    t_gate_depth = 0;
    pthread_mutex_lock(&G.lock);
    G.running--;
    gate_free_place();
    pthread_cond_broadcast(&G.cv);
    pthread_mutex_unlock(&G.lock);
    return depth;
}

void nvn_gate_resume(uint32_t depth)
{
    if (!depth)
        return;
    nvn_gate_enter();
    t_gate_depth = depth;
}

uint64_t nvn_gate_footprint(void) { return G.est; }

uint32_t nvn_gate_high_water(void) { return G.high; }


bool nvn_warm_translate_missing(const char *key, char *why, size_t why_n)
{
    char xwhy[700];
    if (nvn_xlate_missing(key, xwhy, sizeof xwhy))
        return true;
    snprintf(why, why_n, "program %s is not in the build's shader table; %s", key, xwhy);
    return false;
}

nvn_module *nvn_warm_lookup(nvn_module *(*get)(const char key[65], int stage, char *why, size_t why_n), const char *key,
                            int stage, char *why, size_t why_n)
{
    nvn_module *m = get(key, stage, why, why_n);
    if (!m && strstr(why, "is not in the build's shader table") && nvn_warm_translate_missing(key, why, why_n))
        return get(key, stage, why, why_n);
    return m;
}

nvn_module *nvn_warm_module_get(const char *key, int stage, char *why, size_t why_n)
{
    return nvn_warm_lookup(nvn_module_get, key, stage, why, why_n);
}

/**
 * @brief Makes what the driver compiles of the program with key and stage
 * (negative: the stage its translation names; wg: a compute program's
 * workgroup size, all zero when the game has not said). A graphics program
 * takes the stage its translation names, whatever the record says: launches
 * before nvn_program_stage recorded task and mesh programs as vertex
 * programs, whose pre-raster libraries the driver refused (VkResult -13).
 */
static bool warm_program_inner(const char *key, int stage, const uint32_t wg[3], bool registered)
{
    static _Atomic bool ready;
    if (!ready) {
        if (!nvn_vk_ready())
            return false;
        ready = true;
    }
    char why[200];
    nvn_module *m = nvn_warm_module_get(key, stage == (int)NVN_STAGE_COMPUTE ? stage : -1, why, sizeof why);
    if (!m && strstr(why, "the run has not kept the program's bytes")) {
        /* the game has not set this program yet, so its bytes are unknown: not a refusal. The draw that first needs it
         * translates it (nvn_draw.c), and nothing is compiled here for a program that is not known. */
        rl_log(RL_LOG_INFO, "nvn", "warm-up: %s; left to the draw that first needs it", why);
        return true;
    }
    if (!m) {
        rl_log(RL_LOG_ERROR, "nvn", "warm-up: %s", why);
        fail_why(why);
        return false;
    }
    bool recorded = !registered && stage >= 0;
    stage = m->stage;
    nvn_pipe_key k;
    if (stage == (int)NVN_STAGE_COMPUTE) {
        if (!wg[0] || !wg[1] || !wg[2])
            return true;
        VkSpecializationMapEntry map[NVN_MAX_SPECS];
        uint32_t vals[NVN_MAX_SPECS], n = 3;
        for (uint32_t i = 0; i < 3; i++) {
            map[i] = (VkSpecializationMapEntry){ i, 4 * i, 4 };
            vals[i] = wg[i];
        }
        nvn_module_default_spec(m, &n, map, vals);
        nvn_spec_sort(&n, map, vals);
        rl_log(RL_LOG_DEBUG, "nvn", "warm-up: compute program %s, workgroup %ux%ux%u", key, wg[0], wg[1], wg[2]);
        VkPipeline p = nvn_pipe_compute(m->id, n, map, vals);
        rl_log(RL_LOG_DEBUG, "nvn", "warm-up: compute program %s %s", key, p ? "made" : "refused");
        if (p)
            return true;
        fail_why(nvn_pipe_why());
        return false;
    }
    if (!nvn_pipe_uses_libraries() || (stage != 0 && stage != 1))
        return true;
    nvn_warm_key(&k, m, stage);
    bool stage_ready;
    if (registered)
        stage_ready = nvn_pipe_warm_registered(&k, (uint32_t)stage);
    else if (recorded)
        stage_ready = nvn_pipe_register_stage(&k, (uint32_t)stage);
    else
        stage_ready = stage == 0 ? nvn_pipe_warm_vertex(&k) : nvn_pipe_cache_fragment(&k);
    if (stage_ready)
        return true;
    fail_why(nvn_pipe_why());
    return false;
}

/** @brief [`warm_program_inner`] under the compile gate, so the compiles in flight never outgrow the memory. */
static bool warm_program(const char *key, int stage, const uint32_t wg[3], bool registered)
{
    nvn_gate_enter_warm();
    uint32_t noted = nvn_guard_begin(key);
    bool ok = warm_program_inner(key, stage, wg, registered);
    nvn_guard_end(noted);
    nvn_gate_leave();
    return ok;
}

bool nvn_warm_check(const char *key, char *why, size_t why_n)
{
    if (why_n)
        why[0] = 0;
    if (!nvn_vk_ready()) {
        snprintf(why, why_n, "no host Vulkan device");
        return false;
    }
    char reason[200] = "";
    if (!nvn_warm_module_get(key, -1, reason, sizeof reason)) {
        snprintf(why, why_n, "module: %s", reason);
        return false;
    }
    uint32_t wg[3] = { 0, 0, 0 };
    if (warm_program(key, -1, wg, false))
        return true;
    snprintf(why, why_n, "the driver refused the pipeline: VkResult %d", nvn_pipe_last_result());
    return false;
}

static bool make_recorded(const nvn_pipe_rec *rec, char failed_key[65]);

bool nvn_warm_check_recorded_key(uint32_t i, char *why, size_t why_n, char failed_key[65])
{
    if (why_n)
        why[0] = 0;
    if (!nvn_vk_ready()) {
        snprintf(why, why_n, "no host Vulkan device");
        return false;
    }
    const nvn_pipe_rec *rec = nvn_pipe_recorded_at(i);
    if (!rec) {
        snprintf(why, why_n, "no record %u", i);
        return false;
    }
    t_fail[0] = 0;
    if (make_recorded(rec, failed_key))
        return true;
    snprintf(why, why_n, "%s", t_fail[0] ? t_fail : "no reason was noted");
    return false;
}

bool nvn_warm_check_recorded(uint32_t i, char *why, size_t why_n)
{
    return nvn_warm_check_recorded_key(i, why, why_n, NULL);
}

nvn_warm_plan nvn_warm_plan_for(const char *mode, uint32_t nrecorded, uint32_t nshader, uint32_t prefix)
{
    nvn_warm_plan p = { 0 };
    if (mode && !strcmp(mode, "off"))
        return p;
    bool all = mode && (!strcmp(mode, "all") || !strcmp(mode, "all-background"));
    bool trained = mode && !strcmp(mode, "trained");
    p.table_counted = all || trained || !nrecorded;
    p.total = nrecorded + (p.table_counted ? nshader : 0);
    bool recorded_only = mode && !strcmp(mode, "recorded") && nrecorded;
    p.extra = p.table_counted || recorded_only ? 0 : nshader;
    if (!nrecorded && !all && !trained && prefix && prefix < nshader) {
        p.total = prefix;
        p.extra = nshader - prefix;
    }
    const char *wait = getenv("RELIFT_PIPELINE_WARM_WAIT");
    p.hold = !(mode && !strcmp(mode, "all-background")) && !(wait && !strcmp(wait, "0"));
    return p;
}

void nvn_warm_yield_to_draws(void)
{
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    id_t tid = (id_t)syscall(SYS_gettid);
    errno = 0;
    int cur = getpriority(PRIO_PROCESS, tid);
    if (cur == -1 && errno)
        cur = 0;
    (void)setpriority(PRIO_PROCESS, tid, cur + 10 > 19 ? 19 : cur + 10);
#endif
}

/** @brief Makes the pipeline of a record the earlier launches kept. */
static bool make_recorded(const nvn_pipe_rec *rec, char failed_key[65])
{
    char why[200];
    if (rec->kind == NVN_REC_PROGRAM)
        return warm_program(rec->keys[5], (int)rec->k.topology, rec->k.spec[0], false);
    if (rec->kind == NVN_REC_COMPUTE) {
        nvn_module *m = nvn_warm_module_get(rec->keys[5], (int)NVN_STAGE_COMPUTE, why, sizeof why);
        if (!m) {
            if (strstr(why, "the run has not kept the program's bytes"))
                return true;
            fail_why(why);
            return false;
        }
        VkSpecializationMapEntry map[NVN_MAX_SPECS];
        uint32_t vals[NVN_MAX_SPECS], n = rec->k.nspec[0];
        memcpy(map, rec->k.spec_map[0], n * sizeof map[0]);
        memcpy(vals, rec->k.spec[0], n * sizeof vals[0]);
        if (nvn_pipe_compute(m->id, n, map, vals))
            return true;
        fail_why(nvn_pipe_why());
        return false;
    }
    nvn_pipe_key k = rec->k;
    nvn_module *mods[5] = { NULL };
    bool deferred = false;
    for (uint32_t s = 0; s < 5; s++) {
        if (!rec->keys[s][0])
            continue;
        if (!(mods[s] = nvn_warm_module_get(rec->keys[s], (int)s, why, sizeof why))) {
            if (strstr(why, "the run has not kept the program's bytes")) {
                deferred = true;
                continue;
            }
            if (failed_key)
                memcpy(failed_key, rec->keys[s], 65);
            char stage_why[220];
            snprintf(stage_why, sizeof stage_why, "stage %u: %s", s, why);
            fail_why(stage_why);
            return false;
        }
        k.mods[s] = mods[s]->id;
    }
    if (deferred)
        return true;
    if (mods[0] && !nvn_module_link(mods, k.mods)) {
        fail_why("the pre-raster and fragment programs could not be linked");
        return false;
    }
    if (nvn_pipe_graphics(&k)) {
        /* A program registration doesn't imply a draw. Only retain fallbacks for
         * observed graphics state, with the recorded module links and coverage. */
        if (nvn_pipe_uses_libraries() && mods[1] && !mods[2] && !mods[3] && !mods[4] && !k.mesh_mode &&
            !k.capture_stats && k.shading_rate != 2 && nvn_spec_at_run_time(k.nspec[1], k.spec_map[1], k.spec[1]))
            (void)nvn_pipe_warm_fragment(&k);
        return true;
    }
    fail_why(nvn_pipe_why());
    return false;
}

/** @brief Logs progress at most every two seconds, or at once when force is set; W.lock held. */
static void progress(bool force, const char *what)
{
    uint64_t now = rl_clock_ns();
    if (!force && now - W.last_log < 2000000000ull)
        return;
    W.last_log = now;
    rl_log(RL_LOG_INFO, "nvn", "shader warm-up (%s): %u of %u programs, %.1f s", what, W.done, W.total,
           (now - W.t0) / 1e9);
    maps_check();
}

/**
 * @brief Takes the program the game set most recently of those still queued (W.lock held): a game sets a program
 * just before it draws with it, so the newest is the one a draw is about to need.
 */
static bool take_set(job *j)
{
    if (!W.nqueue || (W.nrecorded && !W.all && !W.ready))
        return false;
    *j = W.queue[--W.nqueue];
    W.active++;
    return true;
}

bool nvn_warm_credit(nvn_warm_cursor *cursor, uint32_t i)
{
    if (!cursor->credited || i < cursor->next || i >= cursor->total || cursor->credited[i])
        return false;
    cursor->credited[i] = true;
    return true;
}

uint32_t nvn_warm_next(nvn_warm_cursor *cursor)
{
    while (cursor->credited && cursor->next < cursor->total && cursor->credited[cursor->next])
        cursor->next++;
    if (cursor->next >= cursor->recorded && replay_active(true))
        return UINT32_MAX;
    return cursor->next++;
}

static void counted_finished(void);

/** @brief Makes a program take_set gave and accounts for it. */
static void make_set(const job *j)
{
    bool ok = warm_program(j->key, (int)j->stage, j->wg, true);
    pthread_mutex_lock(&W.lock);
    W.active--;
    if (!ok)
        W.failed++;
    /* Both pools drain registrations before the launch workers walk the table. On a cold launch that can be
     * minutes of real compiles. Credit each successful match now, leaving failures for the usual table report. */
    uint32_t index;
    bool finish = false;
    if (ok && W.cursor.credited && nvn_shader_index(j->key, &index) &&
        nvn_warm_credit(&W.cursor, W.nrecorded + index)) {
        W.done++;
        rl_warmup_done(1, 0);
        progress(false, "registered");
        finish = W.done == W.total;
    }
    pthread_mutex_unlock(&W.lock);
    if (finish)
        counted_finished();
}

/**
 * @brief Notes that a launch worker is done; the last one logs the warm-up's end and tells the pipelines module, and
 * wakes the first submit if it still waits.
 */
static void launch_exit(void)
{
    pthread_mutex_lock(&W.lock);
    bool last = ++W.exited == W.started;
    bool finish = last && !W.counted_done;
    if (last) {
        free(W.records);
        W.records = NULL;
    }
    if (last && W.extra)
        rl_log(RL_LOG_INFO, "nvn", "shader warm-up: the %u other table programs are made too, %.1f s after launch", W.extra,
               (rl_clock_ns() - W.t0) / 1e9);
    pthread_cond_broadcast(&W.cv);
    pthread_mutex_unlock(&W.lock);
    if (finish)
        counted_finished();
}

/**
 * @brief Ends the counted part of the warm-up once: logs it, writes the report, tells the pipelines module and the
 * screen, and wakes the first submit. Later compiles count as late from here.
 */
static void counted_finished(void)
{
    pthread_mutex_lock(&W.lock);
    if (W.counted_done) {
        pthread_mutex_unlock(&W.lock);
        return;
    }
    W.counted_done = true;
    uint32_t background = W.extra ? worker_count(false) : 0;
    pthread_mutex_lock(&G.lock);
    if (background && G.reserve)
        G.wanted = background;
    pthread_mutex_unlock(&G.lock);
    if (W.cursor.next < W.total)
        W.cursor.next = W.total;
    free(W.cursor.credited);
    W.cursor.credited = NULL;
    progress(true, "done");
    pthread_cond_broadcast(&W.cv);
    write_failed_report();
    pthread_mutex_unlock(&W.lock);
    uint64_t made, made_ns, late, late_ns;
    nvn_pipe_stats(&made, &made_ns, &late, &late_ns);
    rl_log(RL_LOG_INFO, "nvn",
           "shader warm-up done in %.1f s: %u of %u programs, %u refused; the driver compiled %llu in %.1f s of thread "
           "time",
           (rl_clock_ns() - W.t0) / 1e9, W.done, W.total, W.failed, (unsigned long long)made, made_ns / 1e9);
    rl_warmup_saving();
    nvn_pipe_warmed();
    rl_warmup_end();
    pthread_mutex_lock(&W.lock);
    W.ready = true;
    pthread_cond_broadcast(&W.cv);
    pthread_mutex_unlock(&W.lock);
}

/**
 * @brief A launch worker: takes the next table program or recorded pipeline until none is left, first making any
 * program the game has set meanwhile (take_set).
 */
static void *launch_worker(void *arg)
{
    t_busy = atomic_fetch_add(&g_busy_next, 1) % WARM_SLOTS;
    if (arg) {
        rl_thread_number("rl-warm", (unsigned)(uintptr_t)arg);
        rl_place_compile_thread();
        nvn_warm_yield_to_draws();
    }
    nvn_pipe_screen_quiet();
    for (;;) {
        pthread_mutex_lock(&W.lock);
        job j;
        while (!W.all && W.cursor.next >= W.total && !W.ready)
            pthread_cond_wait(&W.cv, &W.lock);
        if (!W.trained && (W.all || W.extra) && take_set(&j)) {
            pthread_mutex_unlock(&W.lock);
            make_set(&j);
            continue;
        }
        uint32_t i = nvn_warm_next(&W.cursor);
        if (i == UINT32_MAX) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 50000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_nsec -= 1000000000L;
                ts.tv_sec++;
            }
            pthread_cond_timedwait(&W.cv, &W.lock, &ts);
            pthread_mutex_unlock(&W.lock);
            continue;
        }
        pthread_mutex_unlock(&W.lock);
        if (i >= W.total && i < W.nrecorded) {
            (void)make_recorded(launch_record(i), NULL);
            continue;
        }
        if (i >= (W.all ? W.total : W.nrecorded) + W.extra) {
            launch_exit();
            return NULL;
        }
        if (i >= W.total) {
            char key[65];
            uint32_t wg[3] = { 0, 0, 0 };
            if (nvn_shader_key_at(i - W.nrecorded, key))
                (void)warm_program(key, -1, wg, false);
            continue;
        }
        bool ok = true;
        char failed_key[65] = "", key[65] = "";
        t_fail[0] = 0;
        bool recorded = i < W.nrecorded;
        const nvn_pipe_rec *rec = recorded ? launch_record(i) : NULL;
        for (uint32_t s = 0; rec && s < 6 && !key[0]; s++)
            memcpy(key, rec->keys[(s + 5) % 6], 65);
        bool in_table = !recorded && nvn_shader_key_at(i - W.nrecorded, key);
        pthread_mutex_lock(&W.lock);
        W.busy[t_busy].start = rl_clock_ns();
        W.busy[t_busy].released = false;
        memcpy(W.busy[t_busy].key, key, 65);
        pthread_mutex_unlock(&W.lock);
        if (recorded) {
            ok = make_recorded(rec, failed_key);
        } else if (in_table) {
            uint32_t wg[3] = { 0, 0, 0 };
            ok = warm_program(key, -1, wg, false);
        }
        pthread_mutex_lock(&W.lock);
        bool counted_out = W.busy[t_busy].released;
        W.busy[t_busy].start = 0;
        if (!counted_out)
            W.done++;
        W.failed += !ok;
        if (!ok) {
            W.lfailed++;
            note_failed(i, failed_key);
        }
        if (!counted_out)
            rl_warmup_done(1, ok ? 0u : 1u);
        progress(false, i < W.nrecorded ? "recorded" : "table");
        bool counted = W.done == W.total;
        pthread_mutex_unlock(&W.lock);
        if (counted)
            counted_finished();
    }
}

/**
 * @brief Stops waiting for each counted item a launch worker has made for longer than the slow limit (W.lock held):
 * it counts as made, its compile goes on in the background (a draw that needs it waits for it), and the report names
 * it. One translated program kept the NVIDIA compiler busy for ten minutes and the counter stood still that long.
 */
static void count_out_slow(uint64_t now)
{
    uint64_t limit = slow_ns();
    for (uint32_t s = 0; s < WARM_SLOTS; s++) {
        if (!W.busy[s].start || W.busy[s].released || now - W.busy[s].start < limit)
            continue;
        W.busy[s].released = true;
        W.done++;
        W.slow++;
        rl_warmup_done(1, 0);
        const char *key = W.busy[s].key[0] ? W.busy[s].key : "with no key";
        rl_log(RL_LOG_WARN, "nvn",
               "shader warm-up: the GPU driver has compiled program %s for %.0f s; the warm-up goes on without it (it "
               "is made in the background, and a draw that needs it waits for it)",
               key, (now - W.busy[s].start) / 1e9);
        if (W.nfailkeys < MAX_FAIL_KEYS && (W.failkeys || (W.failkeys = calloc(MAX_FAIL_KEYS, sizeof *W.failkeys))))
            snprintf(W.failkeys[W.nfailkeys++], sizeof *W.failkeys,
                     "%.64s\tthe GPU driver took more than %.0f s to compile it; the warm-up did not wait for it", key,
                     limit / 1e9);
    }
}

/** @brief Watches the launch workers until the counted warm-up ends, counting out the items the driver is slow on. */
static void *warm_watch(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&W.lock);
        if (W.counted_done) {
            pthread_mutex_unlock(&W.lock);
            return NULL;
        }
        count_out_slow(rl_clock_ns());
        bool finish = W.total && W.done >= W.total;
        uint64_t step = slow_ns() / 4;
        if (step > 1000000000ull)
            step = 1000000000ull;
        if (!finish) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += (time_t)(step / 1000000000ull);
            ts.tv_nsec += (long)(step % 1000000000ull);
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&W.cv, &W.lock, &ts);
        }
        pthread_mutex_unlock(&W.lock);
        if (finish)
            counted_finished();
    }
}

/** @brief A pool worker: makes the programs the game sets, newest first (take_set). */
static void *pool_worker(void *arg)
{
    if (arg)
        rl_thread_number("rl-cc", (unsigned)(uintptr_t)arg);
    nvn_warm_yield_to_draws();
    nvn_pipe_screen_quiet();
    for (;;) {
        pthread_mutex_lock(&W.lock);
        job j;
        while (!take_set(&j))
            pthread_cond_wait(&W.cv, &W.lock);
        pthread_mutex_unlock(&W.lock);
        make_set(&j);
    }
}

static uint32_t select_records(uint32_t n)
{
    if (!W.trained || !n)
        return n;
    W.records = calloc(n, sizeof *W.records);
    if (!W.records) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot allocate the launch record selection; warming all recorded pipelines");
        return n;
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; i++) {
        const nvn_pipe_rec *rec = nvn_pipe_recorded_at(i);
        uint32_t index;
        if (rec && (rec->kind != NVN_REC_PROGRAM ||
                    (nvn_shader_index(rec->keys[5], &index) && index < W.nshader)))
            W.records[count++] = i;
    }
    return count;
}

static nvn_warm_plan launch_plan(const char *mode)
{
    nvn_warm_plan plan = nvn_warm_plan_for(mode, W.nrecorded, W.nshader, nvn_shader_prefix());
    if (!plan.table_counted && W.nrecorded) {
        uint32_t draws = 0;
        for (uint32_t i = 0; i < W.nrecorded; i++)
            draws += nvn_pipe_recorded_at(i)->kind != NVN_REC_PROGRAM;
        if (draws && draws < W.nrecorded) {
            W.records = calloc(W.nrecorded, sizeof *W.records);
            if (W.records) {
                uint32_t first = 0, later = draws;
                for (uint32_t i = 0; i < W.nrecorded; i++) {
                    bool registration = nvn_pipe_recorded_at(i)->kind == NVN_REC_PROGRAM;
                    W.records[registration ? later++ : first++] = i;
                }
                plan.total = draws;
            }
        }
    }
    W.all = plan.table_counted;
    W.total = plan.total;
    W.cursor.total = W.total;
    W.cursor.recorded = W.nrecorded;
    W.extra = plan.extra;
    return plan;
}

static void launch(void)
{
    const char *mode = getenv("RELIFT_PIPELINE_WARM");
    bool off = mode && !strcmp(mode, "off");
    /* Prefault the shader table before replay even with pipeline compilation off. */
    if (off)
        (void)nvn_shader_count();
    if (off || !nvn_vk_ready()) {
        nvn_pipe_warmed();
        return;
    }
    pthread_mutex_lock(&W.lock);
    W.launched = true;
    uint32_t trained = 0;
    bool scoped = nvn_shader_trained_count(&trained);
    bool all = mode && (!strcmp(mode, "all") || !strcmp(mode, "all-background"));
    if (scoped && !all)
        mode = "trained";
    W.trained = mode && !strcmp(mode, "trained");
    W.nshader = W.trained ? trained : nvn_shader_count();
    W.nrecorded = select_records(nvn_pipe_recorded());
    nvn_warm_plan plan = launch_plan(mode);
    W.t0 = W.last_log = rl_clock_ns();
    uint32_t total = W.total;
    /* The compiles in flight stay within the memory: a compile of a big program takes gigabytes of the driver's, and
     * the workers together once ran an Android app out of it. RELIFT_WARM_RESERVE_MB sets the memory kept free (0
     * lifts the cap). */
#if defined(__ANDROID__)
    long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
    uint64_t total_mb = pages > 0 && size > 0 ? ((uint64_t)pages * (uint64_t)size) >> 20 : 0;
    uint64_t reserve_mb = nvn_warm_reserve_mb(total_mb);
#else
    uint64_t reserve_mb = 2048;
#endif
    const char *rv = getenv("RELIFT_WARM_RESERVE_MB");
    if (rv && *rv)
        reserve_mb = strtoull(rv, NULL, 10);
    bool measured = plan.hold && total && reserve_mb && sys_avail() && sys_rss() && sys_peak();
    uint32_t nthreads = worker_count(measured);
    if (reserve_mb)
        nvn_gate_init(NULL, nthreads, reserve_mb << 20);
    pthread_mutex_unlock(&W.lock);
    if (nthreads > total + W.extra)
        nthreads = total + W.extra;
    if (!nthreads) {
        nvn_pipe_warmed();
        return;
    }
    const rlvk_dev *dev = rl_vkdev();
    rl_warmup_set_gpu(dev ? dev->name : "");
    rl_warmup_begin(total, plan.hold ? RL_WARMUP_BLOCKING : RL_WARMUP_BACKGROUND);
    rl_log(RL_LOG_INFO, "nvn",
           "shader warm-up: %u recorded pipelines and %u table programs on %u threads%s, then %u more table programs "
           "in the background",
           W.all ? W.nrecorded : W.total, W.all ? total - W.nrecorded : 0, nthreads, !plan.hold ? ", the game starts now" : "", W.extra);
    pthread_mutex_lock(&W.lock);
    /* Publish only after rl_warmup_begin: the registration pool may already be running. Without the bitmap the
     * sequential pass simply revisits every key. */
    if (W.all && W.nshader)
        W.cursor.credited = calloc(total, sizeof *W.cursor.credited);
    W.started = nthreads;
    pthread_mutex_unlock(&W.lock);
    uint32_t started = 0;
    for (uint32_t i = 0; i < nthreads; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, launch_worker, (void *)(uintptr_t)(i + 1)) == 0) {
            pthread_detach(t);
            started++;
        }
    }
    pthread_mutex_lock(&W.lock);
    W.started = started;
    pthread_mutex_unlock(&W.lock);
    pthread_t watch;
    if (started && total && pthread_create(&watch, NULL, warm_watch, NULL) == 0)
        pthread_detach(watch);
    if (!started) {
        pthread_mutex_lock(&W.lock);
        W.started = 1;
        W.extra = 0;
        pthread_mutex_unlock(&W.lock);
        launch_worker(NULL);
        return;
    }
    if (!plan.hold)
        return;
    /* Only delay opening the window, never hand unfinished work to replay on a timer. The window and presenter
     * threads keep drawing the workers' progress independently of the first submit. */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += SCREEN_NS / 1000000000ull;
    pthread_mutex_lock(&W.lock);
    while (!W.ready && pthread_cond_timedwait(&W.cv, &W.lock, &ts) == 0)
        ;
    bool show = !W.ready || W.failed;
    pthread_mutex_unlock(&W.lock);
    if (!show)
        return;
    (void)nvn_vk_window_early();
    if (rl_warmup_wait() == RL_WARMUP_QUIT)
        rl_log(RL_LOG_INFO, "nvn", "the player quit from the compile screen");
}

void nvn_warm_launch(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, launch);
}

int nvn_program_stage(const uint8_t *mem, uint64_t code, uint64_t control)
{
    if (control && nvn_generation() != 1) {
        uint8_t s = mem[control + NVN_GLSLC_STAGE_BYTE];
        if (s == NVN_STAGE_TASK || s == NVN_STAGE_MESH)
            return s;
    }
    return nvn_shader_stage(mem, code);
}

void nvn_warm_workgroup(const uint8_t *mem, uint64_t control, uint32_t wg[3])
{
    nvn_control_layout lay = nvn_control_layout_of(mem + control);
    for (uint32_t i = 0; i < 3; i++)
        wg[i] = rl_ld32(mem, control + lay.workgroup + 4 * i);
}

void nvn_warm_program(const uint8_t *mem, uint64_t code, uint64_t control, const char key[65])
{
    job j;
    memset(&j, 0, sizeof j);
    int stage = nvn_program_stage(mem, code, control);
    if (stage < 0 || stage > (int)NVN_STAGE_COMPUTE || (stage == (int)NVN_STAGE_COMPUTE && !control))
        return;
    memcpy(j.key, key, sizeof j.key);
    j.stage = (uint32_t)stage;
    if (stage == (int)NVN_STAGE_COMPUTE)
        nvn_warm_workgroup(mem, control, j.wg);
    const char *mode = getenv("RELIFT_PIPELINE_WARM");
    if (mode && !strcmp(mode, "off"))
        return;
    if (!nvn_pipe_record_program(j.key, j.stage, j.wg))
        return;
    pthread_mutex_lock(&W.lock);
    if (W.nqueue == W.capqueue) {
        uint32_t cap = W.capqueue ? W.capqueue * 2 : 64;
        job *q = realloc(W.queue, cap * sizeof *q);
        if (!q) {
            pthread_mutex_unlock(&W.lock);
            return;
        }
        W.queue = q;
        W.capqueue = cap;
    }
    W.queue[W.nqueue++] = j;
    if (!W.pool_started) {
        W.pool_started = true;
        uint32_t n = worker_count(false);
        for (uint32_t i = 0; i < n && i < 64; i++) {
            pthread_t t;
            if (pthread_create(&t, NULL, pool_worker, (void *)(uintptr_t)(i + 1)) == 0)
                pthread_detach(t);
        }
    }
    pthread_cond_signal(&W.cv);
    pthread_mutex_unlock(&W.lock);
}

uint32_t nvn_check_children_fit(uint64_t avail, uint64_t reserve, uint64_t footprint, uint32_t running, uint32_t wanted)
{
    if (running >= wanted || avail < reserve)
        return 0;
    if (!footprint)
        return running ? 0 : 1;
    uint64_t n = (avail - reserve) / footprint;
    return n < wanted - running ? (uint32_t)n : wanted - running;
}
