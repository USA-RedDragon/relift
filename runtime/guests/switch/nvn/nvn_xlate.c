#include "nvn_memory.h"
/**
 * @file nvn_xlate.c
 * @brief Shader tables made on the player's device: the NVIDIA program translator (gpus/xlate, rlx.h) linked into
 * the program translates the game's programs for this device when no table fits it.
 *
 * A table fits when its table.stamp is the translator stamp the build expects and its table.device describes the
 * same device as the device.json this run wrote: the same translator key (rlx_device_key), so another driver, another
 * GPU or a changed device probe the translator reads makes the tables again, and a change to what it does not read
 * (sample locations, framebuffer sample counts) keeps them. nvn_xlate_start runs right after device.json is written: it keeps the table folder when its tables fit,
 * else uses <shader folder>/tables when those fit, else translates the game's programs into <shader folder>/tables
 * on a worker thread. The programs are programs.rlsp (the program pack that goes with the game data) in the folder
 * of the build's tables (nvn_shader_table_dir) or in the shader folder, or, in a development build, the shader
 * folder's programs/ and meshes.json.
 *
 * Everything that reads a table waits for the translation first (nvn_xlate_wait). The wait shows the compile screen
 * (relift/warmup.h) after SCREEN_NS, counting the programs translated: the same "Compiling shaders" card the warm-up
 * shows next, so the player sees one compile step in two passes.
 *
 * Without the translator (no RL_NVN_XLATE) every function here does nothing, and the tables are the ones the build
 * made, as before. RELIFT_NVN_XLATE=off pins the base table for deliberate comparisons, but still translates
 * programs absent from it; a hit on the supplied table always takes precedence over a supplement.
 * The translator is used only when its stamp is the one the build expects: a table it made for another stamp would
 * be refused anyway. A trace-mode table (relift shaders --trace, nvn_tables_traced) in the table folder is never
 * replaced: the stamp and device checks (nvn_shader_stamp_check) either take it or stop the run naming why.
 */
#include "nvn_priv.h"
#include <relift/thread_name.h>
#include "nvn_vk.h"

#include <relift/warmup.h>

#include "core.h"

#include <relift/datacheck.h>

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef RL_NVN_XLATE
#include "rlx.h"
#endif

/** @brief How long a translation runs before the compile screen shows (ns). */
#define SCREEN_NS (1000ull * 1000000ull)

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cv;
    /** @brief A translation is running. */
    bool busy;
    bool screen;
    /** @brief The folder the tables are read from, when it is not nvn_shader_table_dir's default. */
    char dir[1100];
    bool have_dir;
    uint32_t done, total;
} X = { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

bool nvn_tables_traced(const char *dir)
{
    char path[1200], head[128] = "";
    snprintf(path, sizeof path, "%s/table.stamp", dir);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    size_t n = fread(head, 1, sizeof head - 1, f);
    fclose(f);
    head[n] = 0;
    return strstr(head, " trace ") != NULL;
}

const char *nvn_xlate_table_dir(void)
{
    pthread_mutex_lock(&X.lock);
    const char *d = X.have_dir ? X.dir : NULL;
    pthread_mutex_unlock(&X.lock);
    return d;
}

void nvn_xlate_wait(void)
{
    pthread_mutex_lock(&X.lock);
    uint64_t t0 = rl_clock_ns();
    while (X.busy) {
        if (!X.screen && rl_clock_ns() - t0 >= SCREEN_NS) {
            X.screen = true;
            pthread_mutex_unlock(&X.lock);
            (void)nvn_vk_window_early();
            pthread_mutex_lock(&X.lock);
            continue;
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t ns = (uint64_t)ts.tv_nsec + 250000000ull;
        ts.tv_sec += (time_t)(ns / 1000000000ull);
        ts.tv_nsec = (long)(ns % 1000000000ull);
        pthread_cond_timedwait(&X.cv, &X.lock, &ts);
    }
    pthread_mutex_unlock(&X.lock);
}

/** @brief The bytes of file path (malloc'd, *n long), or NULL when it cannot be read. */
static uint8_t *slurp(const char *path, size_t *n)
{
    *n = 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *b = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        if (len == cap) {
            cap = cap ? cap * 2 : 4096;
            uint8_t *nb = realloc(b, cap);
            if (!nb) {
                free(b);
                fclose(f);
                return NULL;
            }
            b = nb;
        }
        size_t got = fread(b + len, 1, cap - len, f);
        len += got;
        if (!got)
            break;
    }
    fclose(f);
    *n = len;
    return b;
}

/** @brief Whether dir/name holds exactly the n bytes at want. */
static bool same_file(const char *dir, const char *name, const uint8_t *want, size_t n)
{
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    size_t have_n;
    uint8_t *have = slurp(path, &have_n);
    bool same = have && have_n == n && !memcmp(have, want, n);
    free(have);
    return same;
}

/**
 * @brief Whether the table file dir/table.device describes the device (n bytes of device.json) the tables of this run
 * are for: the same bytes, or the same translator key (rlx_device_key), which leaves out what the translator does not
 * read. Without a readable table.device, false.
 */
static bool same_device_file(const char *dir, const char *name, const uint8_t *device, size_t n)
{
    if (same_file(dir, name, device, n))
        return true;
#ifdef RL_NVN_XLATE
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    size_t have_n;
    uint8_t *have = slurp(path, &have_n);
    uint8_t a[32], b[32];
    bool same = have && rlx_device_key(have, have_n, a) == 0 && rlx_device_key(device, n, b) == 0 && !memcmp(a, b, 32);
    free(have);
    return same;
#else
    return false;
#endif
}

/** @brief Native tables carry their own device record. Older tables share the exact one. */
static const char *device_record(const char *dir, bool native)
{
    if (native) {
        char path[1400];
        snprintf(path, sizeof path, "%s/table-native.device", dir);
        if (access(path, F_OK) == 0)
            return "table-native.device";
    }
    return "table.device";
}

static bool same_device(const char *dir, const uint8_t *device, size_t n, bool native)
{
    return same_device_file(dir, device_record(dir, native), device, n);
}

/**
 * @brief The device description the loaded table was made for (its table.device), else this run's device.json;
 * malloc'd, *n long, or NULL.
 */
static uint8_t *table_device(size_t *n)
{
    char path[1200];
    const char *dir = nvn_shader_table_dir();
    snprintf(path, sizeof path, "%s/%s", dir, device_record(dir, nvn_shader_math_native()));
    uint8_t *d = slurp(path, n);
    if (d)
        return d;
    snprintf(path, sizeof path, "%s/device.json", nvn_shader_dir());
    return slurp(path, n);
}

/** @brief Whether the added table matches both the translator and the active math mode. */
static bool stamped(const char *dir, const char *stamp)
{
    char line[32];
    bool native = nvn_shader_math_native();
    snprintf(line, sizeof line, "%s%s\n", stamp, native ? "-native" : "");
    return same_file(dir, native ? "table-native.stamp" : "table.stamp", (const uint8_t *)line, strlen(line));
}

static struct {
    pthread_mutex_t lock;
    bool loaded;
    uint32_t translated, refused;
    uint64_t longest_ns;
} A = { .lock = PTHREAD_MUTEX_INITIALIZER };

void nvn_xlate_added_load(void)
{
    pthread_mutex_lock(&A.lock);
    if (A.loaded) {
        pthread_mutex_unlock(&A.lock);
        return;
    }
    A.loaded = true;
    pthread_mutex_unlock(&A.lock);
    nvn_xlate_wait();
    const char *stamp = nvn_shader_expected_stamp();
    if (!stamp)
        return;
    char root[1200];
    snprintf(root, sizeof root, "%s/%s", nvn_shader_dir(), nvn_shader_math_native() ? "added-native" : "added");
    DIR *d = opendir(root);
    if (!d)
        return;
    size_t dn;
    uint8_t *device = table_device(&dn);
    uint32_t used = 0, other = 0;
    struct dirent *e;
    while (device && (e = readdir(d))) {
        if (strlen(e->d_name) != 64)
            continue;
        char dir[1300];
        snprintf(dir, sizeof dir, "%s/%s", root, e->d_name);
        if (stamped(dir, stamp) && same_device(dir, device, dn, nvn_shader_math_native()) &&
            nvn_shader_added_read(dir) >= 0)
            used++;
        else
            other++;
    }
    closedir(d);
    free(device);
    if (used || other)
        rl_log(RL_LOG_INFO, "nvn",
               "programs translated on this device in earlier runs: %u read from %s (%u made for another translator "
               "or device, left alone)",
               used, root, other);
}

static void forget_translator(void);
#ifdef RL_NVN_XLATE
static void drain_missing(void);
#endif

void nvn_xlate_added_reset(void)
{
#ifdef RL_NVN_XLATE
    drain_missing();
#endif
    forget_translator();
    pthread_mutex_lock(&A.lock);
    A.loaded = false;
    A.translated = A.refused = 0;
    A.longest_ns = 0;
    pthread_mutex_unlock(&A.lock);
    nvn_shader_added_reset();
}

void nvn_xlate_added_stats(uint32_t *translated, uint32_t *refused, uint64_t *longest_ns)
{
    pthread_mutex_lock(&A.lock);
    *translated = A.translated;
    *refused = A.refused;
    *longest_ns = A.longest_ns;
    pthread_mutex_unlock(&A.lock);
}

#ifdef RL_NVN_XLATE

/**
 * @brief Whether the tables in dir fit: the stamp is stamp and the device record is the device (n bytes), with a
 * table. native: the native-math tables (table-native.*, stamp "<stamp>-native", their own device record when they
 * have one, else the exact table's).
 */
static bool fits(const char *dir, const char *stamp, const uint8_t *device, size_t n, bool native)
{
    char line[96];
    snprintf(line, sizeof line, "%s%s\n", stamp, native ? "-native" : "");
    char path[1200];
    snprintf(path, sizeof path, "%s/%s.rlspv", dir, native ? "table-native" : "table");
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fclose(f);
    if (!same_file(dir, native ? "table-native.stamp" : "table.stamp", (const uint8_t *)line, strlen(line)))
        return false;
    return same_device(dir, device, n, native);
}

static int on_progress(void *user, uint32_t done, uint32_t total)
{
    (void)user;
    pthread_mutex_lock(&X.lock);
    X.done = done;
    X.total = total;
    pthread_mutex_unlock(&X.lock);
    rl_warmup_progress(done, 0);
    return 1;
}

/** @brief What the worker translates. */
typedef struct job {
    rlx *x;
    char out[1100];
} job;

static void *translate(void *arg)
{
    job *j = arg;
    char why[512] = "";
    rlx_built b = { 0 };
    uint64_t t0 = rl_clock_ns();
    int rc = rlx_write_tables(j->x, j->out, 0, on_progress, NULL, &b, why, sizeof why);
    double s = (double)(rl_clock_ns() - t0) / 1e9;
    rlx_free(j->x);
    if (rc)
        rl_log(RL_LOG_ERROR, "nvn", "cannot translate the shader tables into %s: %s", j->out, why);
    else
        rl_log(RL_LOG_INFO, "nvn", "shader tables made on this device in %s: %u of %u programs translated (%u refused) in %.1f s",
               j->out, b.translated, b.programs, b.refused, s);
    rl_warmup_end();
    pthread_mutex_lock(&X.lock);
    if (!rc) {
        snprintf(X.dir, sizeof X.dir, "%s", j->out);
        X.have_dir = true;
    }
    pthread_mutex_unlock(&X.lock);
    if (!rc)
        nvn_shader_tables_reopen();
    pthread_mutex_lock(&X.lock);
    X.busy = false;
    pthread_cond_broadcast(&X.cv);
    pthread_mutex_unlock(&X.lock);
    free(j);
    return NULL;
}

static void *worker(void *arg)
{
    rl_thread_name("relift-xlate");
    return translate(arg);
}

/** @brief Whether dir holds the program pack or a programs folder; the path to give rlx_new goes to out. */
static bool programs_in(const char *dir, char *out, size_t n)
{
    snprintf(out, n, "%s/programs.rlsp", dir);
    FILE *f = fopen(out, "rb");
    if (f) {
        fclose(f);
        return true;
    }
    char sub[1200];
    snprintf(sub, sizeof sub, "%s/programs", dir);
    struct stat st;
    if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
        snprintf(out, n, "%s", dir);
        return true;
    }
    return false;
}

/**
 * @brief The programs to translate: in the folder the build's tables are read from (where a package or relift push
 * puts the pack beside them), else in the shader folder; false for none.
 */
static bool programs_path(const char *shaders, char *out, size_t n)
{
    return programs_in(nvn_shader_table_dir(), out, n) || programs_in(shaders, out, n);
}

void nvn_xlate_start(void)
{
    const char *mode = getenv("RELIFT_NVN_XLATE");
    if ((mode && !strcmp(mode, "off")) || nvn_generation() != 2)
        return;
    if (nvn_tables_traced(nvn_shader_table_dir())) {
        rl_log(RL_LOG_INFO, "nvn", "the shader tables in %s are a trace-mode table: used as they are, never replaced",
               nvn_shader_table_dir());
        return;
    }
    if (rlx_abi() != RLX_ABI) {
        rl_log(RL_LOG_ERROR, "nvn", "the shader translator's ABI is %u, the runtime's %u", rlx_abi(), RLX_ABI);
        return;
    }
    const char *want = nvn_shader_expected_stamp();
    const char *stamp = rlx_stamp();
    if (want && strcmp(want, stamp)) {
        rl_log(RL_LOG_WARN, "nvn", "the linked shader translator is %s, the build expects %s: not translating", stamp,
               want);
        return;
    }
    const char *shaders = nvn_shader_dir();
    char path[1200];
    snprintf(path, sizeof path, "%s/device.json", shaders);
    size_t dn;
    uint8_t *device = slurp(path, &dn);
    if (!device) {
        rl_log(RL_LOG_WARN, "nvn", "no %s: not translating", path);
        return;
    }
    char local[1100];
    snprintf(local, sizeof local, "%s/tables", shaders);
    const bool native = nvn_shader_math_native();
    if (fits(nvn_shader_table_dir(), stamp, device, dn, native)) {
        free(device);
        return;
    }
    if (fits(local, stamp, device, dn, native)) {
        pthread_mutex_lock(&X.lock);
        snprintf(X.dir, sizeof X.dir, "%s", local);
        X.have_dir = true;
        pthread_mutex_unlock(&X.lock);
        nvn_shader_tables_reopen();
        rl_log(RL_LOG_INFO, "nvn", "shader tables made on this device earlier: %s", local);
        free(device);
        return;
    }
    if (native) {
        /* The translation makes exact tables only; making them would take minutes for tables this run does not read
         * and leave the native ones as stale as they were. The stamp check refuses at load, naming them. */
        rl_log(RL_LOG_ERROR, "nvn",
               "gpu.math is native but the native-math shader tables in %s do not fit translator %s and this device, "
               "and the on-device translation makes exact tables only: not translating (relift shaders --math native "
               "makes them; gpu.math exact reads the exact tables)",
               nvn_shader_table_dir(), stamp);
        free(device);
        return;
    }
    char programs[1200];
    if (!programs_path(shaders, programs, sizeof programs)) {
        rl_log(RL_LOG_WARN, "nvn",
               "the shader tables in %s were not made for this device and translator, and neither it nor %s has a "
               "programs.rlsp to make them from",
               nvn_shader_table_dir(), shaders);
        free(device);
        return;
    }
    char why[512] = "";
    rlx *x = rlx_new(programs, device, dn, why, sizeof why);
    free(device);
    if (!x) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot open the programs at %s: %s", programs, why);
        return;
    }
    uint32_t total = rlx_programs(x);
    job *j = calloc(1, sizeof *j);
    if (!j) {
        rlx_free(x);
        return;
    }
    j->x = x;
    snprintf(j->out, sizeof j->out, "%s", local);
    rl_log(RL_LOG_INFO, "nvn", "making the shader tables for this device: %u programs from %s into %s", total, programs,
           local);
    pthread_mutex_lock(&X.lock);
    X.busy = true;
    X.screen = false;
    X.done = 0;
    X.total = total;
    pthread_mutex_unlock(&X.lock);
    rl_warmup_begin(total, RL_WARMUP_BACKGROUND);
    pthread_t t;
    if (pthread_create(&t, NULL, worker, j) == 0) {
        pthread_detach(t);
        return;
    }
    translate(j);
}

/** @brief Writes n bytes to path when it does not exist yet. */
static void write_new(const char *path, const uint8_t *b, size_t n)
{
    struct stat st;
    if (stat(path, &st) == 0)
        return;
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(b, 1, n, f);
        fclose(f);
    }
}

/** @brief The translator of run-time translations (made at the first), and the lock they take one at a time. */
static struct {
    pthread_mutex_t lock;
    rlx *x;
    bool tried;
    char why[600];
} M = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void forget_translator(void)
{
    pthread_mutex_lock(&M.lock);
    rlx_free(M.x);
    M.x = NULL;
    M.tried = false;
    pthread_mutex_unlock(&M.lock);
}

static bool translate_missing(const char *key, char *why, size_t why_n)
{
    const char *want = nvn_shader_expected_stamp(), *stamp = rlx_stamp();
    if (rlx_abi() != RLX_ABI || !want || strcmp(want, stamp)) {
        snprintf(why, why_n, "the linked translator %s is not the one the table was made by (%s)", stamp,
                 want ? want : "none");
        return false;
    }
    bool native = nvn_shader_math_native();
    const char *root = native ? "added-native" : "added";
    if (nvn_tables_traced(nvn_shader_table_dir())) {
        snprintf(why, why_n, "the table is a trace-mode table");
        return false;
    }
    uint8_t *code, *ctl;
    size_t n, ctl_n;
    const char *shaders = nvn_shader_dir();
    char path[1300];
    if (!nvn_shader_pending(key, &code, &n, &ctl, &ctl_n)) {
        snprintf(path, sizeof path, "%s/programs/%.64s.bin", shaders, key);
        code = slurp(path, &n);
        snprintf(path, sizeof path, "%s/programs/%.64s.ctl", shaders, key);
        ctl = code ? slurp(path, &ctl_n) : NULL;
    }
    char sum[65];
    if (code)
        rl_data_sha256(code, n, sum);
    if (!code || memcmp(sum, key, 64)) {
        free(code);
        free(ctl);
        snprintf(why, why_n, "the run has not kept the program's bytes");
        return false;
    }
    uint64_t t0 = rl_clock_ns();
    rl_warmup_queue(1);
    pthread_mutex_lock(&M.lock);
    bool done = nvn_shader_added_has(key);
    if (!done && !M.x && !M.tried) {
        M.tried = true;
        if (nvn_generation() == 1) {
            /* the programs folder this translation keeps its bytes in, marked Maxwell before the translator opens it:
             * unmarked, it reads every NVN1 program as SM86 and refuses it at the SPH's first word */
            snprintf(path, sizeof path, "%s/programs", shaders);
            nvn_mkdirs(path);
            nvn_shader_mark_arch(shaders);
        }
        size_t dn;
        uint8_t *device = table_device(&dn);
        char programs[1200];
        bool have = programs_path(shaders, programs, sizeof programs);
        if (device)
            M.x = rlx_new(have ? programs : NULL, device, dn, M.why, sizeof M.why);
        else
            snprintf(M.why, sizeof M.why, "no device description");
        free(device);
        if (!M.x)
            rl_log(RL_LOG_ERROR, "nvn", "cannot open the translator for run-time translation: %s", M.why);
    }
    int rc = -1;
    char xwhy[600] = "";
    char out[1300], tmp[1400];
    snprintf(out, sizeof out, "%s/%s/%.64s", shaders, root, key);
    snprintf(tmp, sizeof tmp, "%s.tmp-%d", out, (int)getpid());
    if (!done && M.x) {
        snprintf(path, sizeof path, "%s/%s", shaders, root);
        nvn_mkdirs(path);
        rc = rlx_write_one_math(M.x, code, n, ctl, ctl_n, tmp, native, xwhy, sizeof xwhy);
        if (!rc && rename(tmp, out) != 0) {
            /* another process made it first: read that one, it is the same */
            static const char *const files[] = { "table.rlspv", "table.rlspi", "table.stamp", "table.device",
                                                 "failed.txt", "table-native.rlspv", "table-native.rlspi",
                                                 "table-native.stamp", "table-native.device", "failed-native.txt" };
            for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
                snprintf(path, sizeof path, "%s/%s", tmp, files[i]);
                remove(path);
            }
            rmdir(tmp);
        }
        if (!rc && nvn_shader_added_read(out) < 0) {
            rc = -1;
            snprintf(xwhy, sizeof xwhy, "the table it wrote in %s does not read", out);
        }
        if (!rc) {
            snprintf(path, sizeof path, "%s/programs", shaders);
            nvn_mkdirs(path);
            snprintf(path, sizeof path, "%s/programs/%.64s.bin", shaders, key);
            write_new(path, code, n);
            if (ctl) {
                snprintf(path, sizeof path, "%s/programs/%.64s.ctl", shaders, key);
                write_new(path, ctl, ctl_n);
            }
        }
    } else if (!done) {
        snprintf(xwhy, sizeof xwhy, "%s", M.why);
    }
    uint64_t ns = rl_clock_ns() - t0;
    bool ok = done || (!rc && nvn_shader_added_has(key));
    char refused[600];
    bool refusal = ok && !done && nvn_shader_refusal(key, refused, sizeof refused);
    if (ok && !done) {
        pthread_mutex_lock(&A.lock);
        if (refusal)
            A.refused++;
        else
            A.translated++;
        if (ns > A.longest_ns)
            A.longest_ns = ns;
        uint32_t tn = A.translated, rn = A.refused;
        double longest = (double)A.longest_ns / 1e6;
        pthread_mutex_unlock(&A.lock);
        rl_log(RL_LOG_INFO, "nvn",
               "program %.64s is not in the table: translated on this device in %.1f ms%s%s, kept in %s (run-time "
               "translations this run: %u, %u refused, longest %.1f ms)",
               key, (double)ns / 1e6, refusal ? ", refused: " : "", refusal ? refused : "", out, tn, rn, longest);
    }
    pthread_mutex_unlock(&M.lock);
    rl_warmup_done(1, refusal ? 1 : 0);
    free(code);
    free(ctl);
    if (!ok)
        snprintf(why, why_n, "it could not be translated on this device: %s", xwhy[0] ? xwhy : "no translation");
    return ok;
}

/** @brief A registration starts the work. A draw that beats it waits for just its own program. The worker
 * owns a reference through publication; waiters keep the result alive after removal from the queue. */
typedef struct missing_job {
    struct missing_job *next;
    char key[65], why[700];
    unsigned refs;
    bool done, ok;
} missing_job;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cv;
    missing_job *head, *tail;
} Q = { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static void drain_missing(void)
{
    pthread_mutex_lock(&Q.lock);
    while (Q.head)
        pthread_cond_wait(&Q.cv, &Q.lock);
    pthread_mutex_unlock(&Q.lock);
}

static void *missing_worker(void *arg)
{
    (void)arg;
    rl_thread_name("relift-missing");
    pthread_mutex_lock(&Q.lock);
    while (Q.head) {
        missing_job *j = Q.head;
        pthread_mutex_unlock(&Q.lock);
        j->ok = translate_missing(j->key, j->why, sizeof j->why);
        pthread_mutex_lock(&Q.lock);
        Q.head = j->next;
        if (!Q.head)
            Q.tail = NULL;
        j->done = true;
        if (!--j->refs)
            free(j);
        pthread_cond_broadcast(&Q.cv);
    }
    pthread_mutex_unlock(&Q.lock);
    return NULL;
}

/** @brief Under Q.lock. One translator serializes the writes; move a demanded key directly behind the running one. */
static missing_job *request_missing(const char *key, bool demand, bool create)
{
    missing_job *prev = NULL;
    for (missing_job *j = Q.head; j; prev = j, j = j->next) {
        if (memcmp(j->key, key, 64))
            continue;
        if (demand && prev && prev != Q.head) {
            prev->next = j->next;
            if (Q.tail == j)
                Q.tail = prev;
            j->next = Q.head->next;
            Q.head->next = j;
        }
        return j;
    }
    if (!create)
        return NULL;
    missing_job *j = calloc(1, sizeof *j);
    if (!j)
        return NULL;
    memcpy(j->key, key, 64);
    j->refs = 1;
    if (!Q.head) {
        pthread_t th;
        if (pthread_create(&th, NULL, missing_worker, NULL)) {
            free(j);
            return NULL;
        }
        pthread_detach(th);
        Q.head = Q.tail = j;
    } else if (demand) {
        j->next = Q.head->next;
        Q.head->next = j;
        if (!j->next)
            Q.tail = j;
    } else {
        Q.tail->next = j;
        Q.tail = j;
    }
    return j;
}

void nvn_xlate_fence(const char *key)
{
    pthread_mutex_lock(&Q.lock);
    missing_job *j = request_missing(key, true, false);
    if (j) {
        j->refs++;
        while (!j->done)
            pthread_cond_wait(&Q.cv, &Q.lock);
        if (!--j->refs)
            free(j);
    }
    pthread_mutex_unlock(&Q.lock);
}

void nvn_xlate_prefetch(const char *key)
{
    if (!nvn_shader_expected_stamp() || nvn_shader_added_has(key))
        return;
    pthread_mutex_lock(&Q.lock);
    request_missing(key, false, true);
    pthread_mutex_unlock(&Q.lock);
}

bool nvn_xlate_missing(const char *key, char *why, size_t why_n)
{
    pthread_mutex_lock(&Q.lock);
    missing_job *j = request_missing(key, true, true);
    if (!j) {
        pthread_mutex_unlock(&Q.lock);
        snprintf(why, why_n, "cannot start the missing shader worker");
        return false;
    }
    j->refs++;
    while (!j->done)
        pthread_cond_wait(&Q.cv, &Q.lock);
    bool ok = j->ok;
    if (!ok)
        snprintf(why, why_n, "%s", j->why);
    if (!--j->refs)
        free(j);
    pthread_mutex_unlock(&Q.lock);
    return ok;
}

#else

void nvn_xlate_start(void) {}

static void forget_translator(void) {}

bool nvn_xlate_missing(const char *key, char *why, size_t why_n)
{
    (void)key;
    snprintf(why, why_n, "this build has no shader translator linked");
    return false;
}

#endif
