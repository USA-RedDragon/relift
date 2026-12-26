#include "nvn_memory.h"
/**
 * @file nvn_guard.c
 * @brief The programs that crashed the GPU driver's shader compiler (nvn_priv.h, nvn_guard_open_at).
 *
 * NVIDIA's compiler crashed a launch's warm-up on one translated program, the same place in two launches. A crash
 * in the driver cannot be caught and survived in the process, so the guard makes the next launch safe instead: the
 * program each thread compiles sits in a journal file mapped shared (compiles-in-flight, one place per compile), a
 * SIGSEGV or SIGBUS on a thread with a noted compile marks that thread's place before the crash report and default
 * action run, and the next launch moves the marked programs to driver-crashes.txt and refuses them with the reason.
 * Only the crashing thread's program is blamed, not the others in flight. Each entry names the driver (device and
 * version) and translator stamp it crashed with, and refuses the program only while both are the same, so a driver
 * update or a translator fix tries it again.
 */
#include "nvn_priv.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32) && !defined(__wasi__)
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/** @brief The compiles the journal notes at once. */
#define GUARD_PLACES 256u

/** @brief One place of the journal: the program and its state (0 free, 1 compiling, 2 the driver crashed). */
typedef struct place {
    char key[65];
    _Atomic uint8_t state;
    uint8_t pad[6];
} place;

/** @brief The journal file: the driver and translator the compiles of its places ran with, then the places. */
typedef struct journal {
    char driver[128];
    char stamp[64];
    place places[GUARD_PLACES];
} journal;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static journal *g_journal;
static char g_driver[128], g_stamp[64];
static char g_dir[1024];
static bool g_opened;
static char (*g_bad)[65];
static uint32_t g_nbad;
static struct sigaction g_old_segv, g_old_bus;
static bool g_handler;

/** @brief The calling thread's place in the journal, plus one (0: none). */
static _Thread_local uint32_t t_place;

static void put(const char *s) { (void)!write(STDERR_FILENO, s, strlen(s)); }

static bool resend_after_default(const siginfo_t *si)
{
#ifdef __APPLE__
    (void)si;
    return true;
#else
    return si && si->si_code <= 0;
#endif
}

static void on_crash(int sig, siginfo_t *si, void *uc)
{
    place *j = g_journal ? g_journal->places : NULL;
    uint32_t p = t_place;
    if (j && p) {
        atomic_store_explicit(&j[p - 1].state, 2, memory_order_relaxed);
        put("[relift crash] the GPU driver crashed while compiling shader program ");
        put(j[p - 1].key);
        put("; the next launch on this device refuses it\n");
    }
    struct sigaction *old = sig == SIGBUS ? &g_old_bus : &g_old_segv;
    if (old->sa_flags & SA_SIGINFO) {
        if (old->sa_sigaction)
            old->sa_sigaction(sig, si, uc);
        return;
    }
    if (old->sa_handler == SIG_IGN)
        return;
    if (old->sa_handler != SIG_DFL) {
        old->sa_handler(sig);
        return;
    }
    signal(sig, SIG_DFL);
    if (resend_after_default(si))
        raise(sig);
}

/** @brief Puts on_crash in front of the handlers already installed (the runtime's crash report), once. */
static void install(void)
{
    if (g_handler)
        return;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, &g_old_segv) || sigaction(SIGBUS, &sa, &g_old_bus))
        return;
    g_handler = true;
}

/** @brief Adds key to the refused programs (g_lock held). */
static void add_bad(const char *key)
{
    for (uint32_t i = 0; i < g_nbad; i++)
        if (!memcmp(g_bad[i], key, 64))
            return;
    char (*grown)[65] = realloc(g_bad, (size_t)(g_nbad + 1) * sizeof *g_bad);
    if (!grown)
        return;
    g_bad = grown;
    memcpy(g_bad[g_nbad], key, 64);
    g_bad[g_nbad++][64] = 0;
}

static bool is_key(const char *s)
{
    for (int i = 0; i < 64; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return false;
    return true;
}

/** @brief Copies the field of line at tab-separated column col into out; false when it has none. */
static bool field(const char *line, int col, char *out, size_t n)
{
    for (; col > 0 && line; col--)
        line = strchr(line, '\t') ? strchr(line, '\t') + 1 : NULL;
    if (!line)
        return false;
    size_t len = strcspn(line, "\t\n");
    if (len >= n)
        len = n - 1;
    memcpy(out, line, len);
    out[len] = 0;
    return true;
}

/** @brief Opens dir's journal and list for the driver and translator stamp the compiles run with (g_lock held). */
static void open_locked(const char *dir, const char *driver, const char *stamp)
{
    if (g_journal)
        munmap(g_journal, sizeof(journal));
    g_journal = NULL;
    free(g_bad);
    g_bad = NULL;
    g_nbad = 0;
    g_dir[0] = 0;
    g_opened = dir != NULL;
    snprintf(g_driver, sizeof g_driver, "%s", driver ? driver : "");
    snprintf(g_stamp, sizeof g_stamp, "%s", stamp ? stamp : "");
    if (!dir || snprintf(g_dir, sizeof g_dir, "%s", dir) >= (int)sizeof g_dir) {
        g_dir[0] = 0;
        return;
    }
    char path[1200], line[512];
    snprintf(path, sizeof path, "%s/driver-crashes.txt", g_dir);
    FILE *f = fopen(path, "r");
    char drv[128], stp[64];
    while (f && fgets(line, sizeof line, f))
        if (strlen(line) >= 64 && is_key(line) && field(line, 1, drv, sizeof drv) && field(line, 2, stp, sizeof stp) &&
            !strcmp(drv, g_driver) && !strcmp(stp, g_stamp))
            add_bad(line);
    if (f)
        fclose(f);
    char jpath[1200];
    snprintf(jpath, sizeof jpath, "%s/compiles-in-flight", g_dir);
    int fd = open(jpath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    if (ftruncate(fd, (off_t)sizeof(journal))) {
        close(fd);
        return;
    }
    journal *jr = mmap(NULL, sizeof(journal), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (jr == MAP_FAILED)
        return;
    place *j = jr->places;
    jr->driver[sizeof jr->driver - 1] = jr->stamp[sizeof jr->stamp - 1] = 0;
    bool same = !strcmp(jr->driver, g_driver) && !strcmp(jr->stamp, g_stamp);
    FILE *out = NULL;
    for (uint32_t i = 0; i < GUARD_PLACES; i++) {
        if (atomic_load(&j[i].state) != 2 || !is_key(j[i].key))
            continue;
        if (!out)
            out = fopen(path, "a");
        if (out)
            fprintf(out, "%.64s\t%s\t%s\tthe GPU driver crashed while compiling it (launch of %lld)\n", j[i].key,
                    jr->driver, jr->stamp, (long long)time(NULL));
        rl_log(RL_LOG_ERROR, "nvn",
               "shader program %.64s crashed the GPU driver's shader compiler (%s) in the last launch; it is listed in "
               "%s and not compiled again with this driver and translator",
               j[i].key, jr->driver[0] ? jr->driver : "an unnamed driver", path);
        if (same)
            add_bad(j[i].key);
    }
    if (out)
        fclose(out);
    memset(jr, 0, sizeof *jr);
    snprintf(jr->driver, sizeof jr->driver, "%s", g_driver);
    snprintf(jr->stamp, sizeof jr->stamp, "%s", g_stamp);
    g_journal = jr;
    install();
}

void nvn_guard_open_at(const char *dir, const char *driver, const char *stamp)
{
    pthread_mutex_lock(&g_lock);
    open_locked(dir, driver, stamp);
    pthread_mutex_unlock(&g_lock);
}

/** @brief The driver as the guard names it: the device and its driver version (NVIDIA packs it 10.8.8.6). */
static bool driver_name(char *out, size_t n)
{
    char name[256];
    uint32_t vendor, v;
    if (!nvn_pipe_device(name, &vendor, &v))
        return false;
    if (vendor == 0x10de)
        return snprintf(out, n, "%s driver %u.%02u.%02u", name, v >> 22, (v >> 14) & 0xff, (v >> 6) & 0xff) < (int)n;
    return snprintf(out, n, "%s driver %u.%u.%u (0x%x)", name, v >> 22, (v >> 12) & 0x3ff, v & 0xfff, v) < (int)n;
}

/** @brief Opens the device's pipeline cache folder the first time it is known (g_lock held). */
static void ensure_open(void)
{
    char dir[1024], driver[128], stamp[64] = "";
    if (!g_opened && nvn_pipe_cache_dir(dir, sizeof dir) && driver_name(driver, sizeof driver)) {
        (void)nvn_shader_table_stamp(stamp, sizeof stamp);
        open_locked(dir, driver, stamp);
    }
}

uint32_t nvn_guard_begin(const char key[65])
{
    if (t_place || !key || !key[0])
        return 0;
    pthread_mutex_lock(&g_lock);
    ensure_open();
    place *j = g_journal ? g_journal->places : NULL;
    pthread_mutex_unlock(&g_lock);
    for (uint32_t i = 0; j && i < GUARD_PLACES; i++) {
        uint8_t free_state = 0;
        if (!atomic_compare_exchange_strong(&j[i].state, &free_state, 1))
            continue;
        memcpy(j[i].key, key, 64);
        j[i].key[64] = 0;
        t_place = i + 1;
        return i + 1;
    }
    return 0;
}

void nvn_guard_end(uint32_t noted)
{
    if (!noted || noted != t_place)
        return;
    t_place = 0;
    pthread_mutex_lock(&g_lock);
    if (g_journal)
        atomic_store(&g_journal->places[noted - 1].state, 0);
    pthread_mutex_unlock(&g_lock);
}

bool nvn_guard_bad(const char key[65], char *why, size_t why_n)
{
    pthread_mutex_lock(&g_lock);
    ensure_open();
    bool bad = false;
    for (uint32_t i = 0; i < g_nbad && !bad; i++)
        bad = !strncmp(g_bad[i], key, 64);
    if (bad && why_n)
        snprintf(why, why_n,
                 "program %.64s crashed the GPU driver's shader compiler (%s) in an earlier launch, so relift does not "
                 "compile it again with this driver and translator %s; a driver update or a relift update that changes "
                 "the translator tries it again (%s/driver-crashes.txt lists it)",
                 key, g_driver[0] ? g_driver : "an unnamed driver", g_stamp[0] ? g_stamp : "(no stamp)", g_dir);
    pthread_mutex_unlock(&g_lock);
    return bad;
}

#else

void nvn_guard_open_at(const char *dir, const char *driver, const char *stamp)
{
    (void)dir;
    (void)driver;
    (void)stamp;
}

uint32_t nvn_guard_begin(const char key[65])
{
    (void)key;
    return 0;
}

void nvn_guard_end(uint32_t noted) { (void)noted; }

bool nvn_guard_bad(const char key[65], char *why, size_t why_n)
{
    (void)key;
    (void)why;
    (void)why_n;
    return false;
}

#endif
