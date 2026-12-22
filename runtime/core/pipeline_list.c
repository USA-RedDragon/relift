/**
 * @file pipeline_list.c
 * @brief Save my pipeline list (the action video.save_pipeline_list): the pipelines this player's play built, as the
 * guest records them for its next start (their keys: shader hashes and draw state, no game data), saved with a report
 * as a zip in the Downloads folder, to share so the game's next build can make them before play. Nothing is uploaded.
 * A guest that records its pipelines registers where (rl_pipeline_list_register).
 */
#include <relift/appinfo.h>
#include <relift/settings.h>

#include "core.h"
#include "gpucaps.h"
#include "pipeline_list.h"
#include "zip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/** @brief The action's key. */
#define SAVE_KEY "video.save_pipeline_list"

char *rl_pipeline_report(const char *program, const char *relift, const char *gpu, const char *stamp, size_t size)
{
    static const char format[] =
        "Pipeline list\n"
        "Program: %s\nrelift: %s\nGPU: %s\nSaved: %s\nFile: pipeline-keys.bin, %zu bytes\n\n"
        "The pipelines this play built: their keys (shader hashes and draw state), no game data. Send "
        "the zip to the game's maintainers so its next build can make them before play. Nothing was "
        "uploaded.\n";
    if (!program)
        program = "(unknown)";
    if (!relift)
        relift = "(unknown)";
    if (!gpu)
        gpu = "(not known)";
    int n = snprintf(NULL, 0, format, program, relift, gpu, stamp, size);
    if (n < 0)
        return NULL;
    char *report = malloc((size_t)n + 1);
    if (report && snprintf(report, (size_t)n + 1, format, program, relift, gpu, stamp, size) != n) {
        free(report);
        return NULL;
    }
    return report;
}

static rl_pipeline_list_fn g_fn;

void rl_pipeline_list_register(rl_pipeline_list_fn fn) { __atomic_store_n(&g_fn, fn, __ATOMIC_RELEASE); }

bool rl_pipeline_list_available(void) { return __atomic_load_n(&g_fn, __ATOMIC_ACQUIRE) != NULL; }

/** @brief The folder a saved file goes to: XDG_DOWNLOAD_DIR, else Downloads in the home folder, else the home folder. */
static bool downloads(char *out, size_t n)
{
    const char *x = getenv("XDG_DOWNLOAD_DIR");
    if (x && *x)
        return snprintf(out, n, "%s", x) < (int)n;
#if defined(_WIN32)
    const char *home = getenv("USERPROFILE");
#else
    const char *home = getenv("HOME");
#endif
    if (!home || !*home)
        return false;
    struct stat st;
    if (snprintf(out, n, "%s/Downloads", home) < (int)n && stat(out, &st) == 0 && S_ISDIR(st.st_mode))
        return true;
    return snprintf(out, n, "%s", home) < (int)n;
}

/** @brief The bytes of the file at path (malloc'd, *size set), or NULL. */
static uint8_t *slurp(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *d = NULL;
    size_t cap = 0, len = 0, got;
    do {
        if (len == cap) {
            cap = cap ? cap * 2 : 65536;
            uint8_t *m = realloc(d, cap);
            if (!m) {
                free(d);
                fclose(f);
                return NULL;
            }
            d = m;
        }
        got = fread(d + len, 1, cap - len, f);
        len += got;
    } while (got);
    fclose(f);
    *size = len;
    return d;
}

bool rl_pipeline_list_save(char *out, size_t n)
{
    rl_pipeline_list_fn fn = __atomic_load_n(&g_fn, __ATOMIC_ACQUIRE);
    char keys[1200], dir[1024];
    if (!fn || !fn(keys, sizeof keys)) {
        rl_log(RL_LOG_WARN, "settings", "save my pipeline list: this game records no pipeline list");
        return false;
    }
    size_t size = 0;
    uint8_t *data = slurp(keys, &size);
    if (!data || !size) {
        free(data);
        rl_log(RL_LOG_WARN, "settings", "save my pipeline list: no list yet (%s): play a little first", keys);
        return false;
    }
    if (!downloads(dir, sizeof dir)) {
        free(data);
        rl_log(RL_LOG_WARN, "settings", "save my pipeline list: no Downloads or home folder");
        return false;
    }
    const char *program = rl_report_info_value("program"), *relift = rl_report_info_value("relift");
    char gpu[1][128] = { "" };
    bool known = rl_gpu_names(gpu, 1) > 0;
    time_t now = time(NULL);
    struct tm tm;
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    char *report = rl_pipeline_report(program, relift, known ? gpu[0] : NULL, stamp, size);
    if (!report) {
        free(data);
        return false;
    }
    const rl_zip_entry e[] = { { "pipeline-keys.bin", data, size },
                               { "report.txt", (const uint8_t *)report, strlen(report) } };
    char path[1200];
    snprintf(path, sizeof path, "%s/%s-pipelines-%s.zip", dir, program && *program ? program : "game", stamp);
    for (char *c = strrchr(path, '/') + 1; *c; c++)
        if (*c == ' ' || *c == ':' || *c == '\\')
            *c = '_';
    bool ok = rl_zip_write(path, e, 2);
    free(report);
    free(data);
    rl_log(ok ? RL_LOG_INFO : RL_LOG_WARN, "settings", "save my pipeline list: %s %s", path,
           ok ? "saved (nothing uploaded)" : "could not be written");
    if (ok && out)
        snprintf(out, n, "%s", path);
    return ok;
}

static void watched(void *user, const char *key)
{
    (void)user;
    if (key && !strcmp(key, SAVE_KEY))
        rl_pipeline_list_save(NULL, 0);
}

void rl_pipeline_list_start(void) { rl_settings_watch(watched, NULL); }
