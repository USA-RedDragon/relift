#include "nvn_memory.h"
/**
 * @file nvn_shader.c
 * @brief The game's SM86 (NVN2) and SM53 (NVN1) programs and their SPIR-V
 * translations.
 *
 * An NVN2 program is its shader program header (when it has one) and its
 * code through the first BRA to itself, read at the GPU address
 * nvnProgramSetShaders names; an NVN1 program is what follows its code
 * header there (nvn_v1_program); its key is the SHA-256 of those bytes.
 * Translations come from the tables relift build wrote, table.rlspv (the
 * SPIR-V, read a module at a time) and table.rlspi (what each translation's
 * interface needs), both sorted by key, in the table folder. table.rlspv is
 * "RLSPV002" (each module a Zstandard frame; entries of the key, the frame's
 * u64 offset, its u32 length and the module's u32 length in words) or the older
 * uncompressed "RLSPV001" (entries of the key, a u32 offset and the length in
 * words).
 *
 * The table folder's table.stamp names the translator that made the tables;
 * the build hands the program the stamp it expects (rl_nvn_set_table_stamp),
 * and nvn_shader_stamp_check refuses tables of another translator. With the
 * gpu.math setting at native the run reads table-native.rlspv,
 * table-native.rlspi and table-native.stamp instead, translated with the
 * host GPU's own float math, whose stamp is the expected one with -native
 * after it. pick_tables is the one place that choice is made. The folder's
 * table.device, the device.json of the device the tables were made for, must
 * offer nothing this run's device lacks (nvn_fit.c): a table made for one
 * driver can use features another driver of the same GPU does not have.
 *
 * With the translator linked (nvn_xlate.c), tables that do not fit the device and translator are made again on the
 * device, and every read of a table waits for that first.
 *
 * A program the game sets that the table lacks (one it makes at run time, or keeps where the build's scan cannot read)
 * is queued on a worker after nvnProgramSetShaders copies the bytes and control. A first use waits only if the
 * translation is still outstanding. The worker uses the active math mode and writes a one-program table to
 * <shader folder>/added[-native]/<key>/ and its bytes to <shader folder>/programs, so later runs
 * read it (the added tables, below) and the next relift build puts it in the table. The added tables are read only
 * after the table: the table stays the source of truth, and an added table of another translator or device is never
 * read.
 *
 */
#include "nvn_priv.h"
#include "nvn_capture.h"

#include "driver_cache.h"
#include <relift/appinfo.h>
#include <relift/datacheck.h>
#include <relift/settings.h>
#if defined(__ANDROID__) && defined(RL_HOST_VIDEO)
#include <relift/android.h>
#endif

#include "zstd.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define SPH_BYTES 0x80u
#define MAX_PROGRAM_BYTES (4u << 20)

static const uint8_t bra_self[12] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char *g_device;

void nvn_shader_set_device(const char *json)
{
    pthread_mutex_lock(&g_lock);
    free(g_device);
    g_device = json ? strdup(json) : NULL;
    pthread_mutex_unlock(&g_lock);
}

char *nvn_shader_device(void)
{
    pthread_mutex_lock(&g_lock);
    char *copy = g_device ? strdup(g_device) : NULL;
    pthread_mutex_unlock(&g_lock);
    return copy;
}

#define TABLE_HEAD 12u
#define TABLE_HEAD_DICT 16u
#define TABLE_ENTRY 40u
#define TABLE_ENTRY_ZSTD 48u
#define MAX_TABLE_DICT (256u << 10)

static char g_default_dir[900], g_shipped_dir[1100];
static pthread_once_t g_default_once = PTHREAD_ONCE_INIT;
static pthread_once_t g_shipped_once = PTHREAD_ONCE_INIT;

static void default_dir(void)
{
#if defined(__ANDROID__)
#if defined(RL_HOST_VIDEO)
    const char *files = rl_android_files_dir();
    if (files && *files && snprintf(g_default_dir, sizeof g_default_dir, "%s/shaders", files) >= (int)sizeof g_default_dir)
        g_default_dir[0] = 0;
#endif
#else
    char user[sizeof g_default_dir];
    const char *game = rl_driver_cache_game();
    if (rl_settings_local_user_dir(user, sizeof user, "relift") &&
        snprintf(g_default_dir, sizeof g_default_dir, "%s/%s/shaders", user, game ? game : "switch") >=
            (int)sizeof g_default_dir)
        g_default_dir[0] = 0;
#endif
}

static void shipped_dir(void)
{
    char exe[1024];
    if (rl_exe_dir(exe, sizeof exe))
        snprintf(g_shipped_dir, sizeof g_shipped_dir, "%s/shaders", exe);
    else
        snprintf(g_shipped_dir, sizeof g_shipped_dir, "shaders");
}

const char *nvn_shader_dir(void)
{
    const char *d = getenv("RELIFT_NVN_SHADERS");
    if (d && *d)
        return d;
    pthread_once(&g_default_once, default_dir);
    return g_default_dir[0] ? g_default_dir : NULL;
}

const char *nvn_shader_legacy_dir(void)
{
#if defined(__ANDROID__)
    return NULL;
#else
    const char *override = getenv("RELIFT_NVN_SHADERS");
    if (override && *override)
        return NULL;
    pthread_once(&g_shipped_once, shipped_dir);
    return strcmp(g_shipped_dir, "shaders") ? g_shipped_dir : NULL;
#endif
}

const char *nvn_shader_table_dir(void)
{
    const char *made = nvn_xlate_table_dir();
    return made ? made : nvn_shader_base_dir();
}

const char *nvn_shader_base_dir(void)
{
    const char *d = getenv("RELIFT_NVN_TABLES");
    if (d && *d)
        return d;
    d = getenv("RELIFT_NVN_SHADERS");
    if (d && *d)
        return d;
    pthread_once(&g_shipped_once, shipped_dir);
    return g_shipped_dir;
}

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

/** @brief An interface table in memory or a mapped, prefaulted module table. */
typedef struct table {
    bool tried;
    uint8_t *head;
    uint32_t n;
    /** @brief Interface records in memory, or a read-only mapping of the SPIR-V table. */
    uint8_t *all;
    size_t len;
    /**
     * @brief For the SPIR-V table: each entry's offset in 64 bits. The file
     * keeps 32 (relift-gpu-sm86's Table::to_bytes) and lays the modules out
     * back to back in entry order, so the offsets are the running sum of the
     * lengths; each stored offset must equal the sum's low 32 bits.
     */
    uint64_t *at;
    /** @brief Frame order for warm-up, and its inverse for early registration credits. */
    uint32_t *order, *rank;
    uint32_t trained;
    bool scoped;
    /** @brief Bytes per entry: 48 for a compressed table, else 40. */
    uint32_t entry;
    uint32_t header;
    size_t body;
    ZSTD_DDict *dictionary;
    bool zstd;
} table;

static table g_spv, g_iface;

static bool seek(FILE *f, uint64_t at)
{
#if defined(_WIN32)
    return _fseeki64(f, (long long)at, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)at, SEEK_SET) == 0;
#endif
}

/** @brief The tables the run reads (pick_tables). */
static struct {
    bool native;
    /** @brief The file names' stem: "table" or "table-native". */
    char base[16];
} g_tables;
static pthread_mutex_t g_tables_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_tables_picked;
static rl_nvn_table_maker g_table_maker;

static const char *g_expected_stamp;
/** @brief 0 not checked yet, 1 the stamp is accepted, 2 it is not. */
static int g_stamp_state;
static char g_stamp_why[3072];

void rl_nvn_set_table_stamp(const char *stamp)
{
    pthread_mutex_lock(&g_lock);
    g_expected_stamp = stamp;
    g_stamp_state = 0;
    pthread_mutex_unlock(&g_lock);
}

void rl_nvn_set_table_maker(rl_nvn_table_maker make) { g_table_maker = make; }

static bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/**
 * @brief Picks the tables the run reads, once: the native-math ones when
 * gpu.math is native, else the exact ones. A native table that is missing goes
 * to the table maker (rl_nvn_set_table_maker) when one is set. When it makes
 * none: native that only the hardware profile chose (the setting's source is
 * the default layer) reads the exact tables, which a device can make itself;
 * native the player or the environment chose stops the run at the stamp check,
 * with the reason.
 */
static void pick_tables_locked(void)
{
    if (g_tables_picked)
        return;
    g_tables_picked = true;
    g_tables.native = rl_setting_enum("gpu.math") == 1;
    snprintf(g_tables.base, sizeof g_tables.base, "%s", g_tables.native ? "table-native" : "table");
    char want[96];
    const char *expected = g_expected_stamp;
    bool stamped = expected != NULL;
    snprintf(want, sizeof want, "%s-native", stamped ? expected : "");
    const char *dir = nvn_shader_table_dir();
    char path[1100];
    snprintf(path, sizeof path, "%s/%s.rlspv", dir, g_tables.base);
    if (g_tables.native && !file_exists(path)) {
        rl_log(RL_LOG_WARN, "nvn", "gpu.math is native but %s has no native-math shader table (%s)", dir, path);
        if (g_table_maker && g_table_maker(dir, g_tables.base, "native", stamped ? want : NULL))
            rl_log(RL_LOG_INFO, "nvn", "native-math shader table made in %s", dir);
        else if (rl_setting_source_of("gpu.math") == RL_SOURCE_DEFAULT) {
            g_tables.native = false;
            snprintf(g_tables.base, sizeof g_tables.base, "table");
            rl_log(RL_LOG_INFO, "nvn",
                   "the hardware profile chose native math, but this build carries no native-math table: exact math");
        }
    }
    rl_log(RL_LOG_INFO, "nvn", "shader tables: %s float math (%s/%s.*)", g_tables.native ? "native" : "exact", dir,
           g_tables.base);
}

static void pick_tables(void)
{
    pthread_mutex_lock(&g_tables_lock);
    pick_tables_locked();
    pthread_mutex_unlock(&g_tables_lock);
}

void nvn_shader_tables_repick(void)
{
    pthread_mutex_lock(&g_tables_lock);
    g_tables_picked = false;
    pthread_mutex_unlock(&g_tables_lock);
    pthread_mutex_lock(&g_lock);
    g_stamp_state = 0;
    pthread_mutex_unlock(&g_lock);
}

/** @brief The path of the picked tables' file with extension ext. */
static void table_path(char *out, size_t n, const char *ext)
{
    pick_tables();
    snprintf(out, n, "%s/%s.%s", nvn_shader_table_dir(), g_tables.base, ext);
}

bool nvn_shader_math_native(void)
{
    pick_tables();
    return g_tables.native;
}

const char *nvn_shader_table_base(void)
{
    pick_tables();
    return g_tables.base;
}

const char *nvn_shader_expected_stamp(void)
{
    pthread_mutex_lock(&g_lock);
    const char *s = g_expected_stamp;
    pthread_mutex_unlock(&g_lock);
    return s;
}

/** @brief Reads the table folder's table.stamp (trimmed) into out; false
 * without one. */
static bool read_stamp(char *out, size_t size)
{
    char path[1100];
    table_path(path, sizeof path, "stamp");
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    size_t n = fread(out, 1, size - 1, f);
    fclose(f);
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' '))
        n--;
    out[n] = 0;
    return n > 0;
}

bool nvn_shader_table_stamp(char *out, size_t n) { return n && read_stamp(out, n); }

/** @brief The text of file path (malloc'd, NUL-terminated), or NULL when it cannot be read. */
static char *read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t len = 0, cap = 4096;
    char *b = malloc(cap);
    while (b) {
        len += fread(b + len, 1, cap - len - 1, f);
        if (len < cap - 1)
            break;
        char *nb = realloc(b, cap * 2);
        if (!nb) {
            free(b);
            b = NULL;
            break;
        }
        b = nb;
        cap *= 2;
    }
    fclose(f);
    if (b)
        b[len] = 0;
    return b;
}

static bool device_check_locked(const char *dir)
{
    char path[1200];
    /* The native-math table has its own record (table-native.device): it can be made apart from the exact one, for
     * another device. Tables made before the record existed are taken for the exact table's device. */
    const char *record = "table.device";
    if (g_tables.native) {
        snprintf(path, sizeof path, "%s/table-native.device", dir);
        if (file_exists(path))
            record = "table-native.device";
    }
    snprintf(path, sizeof path, "%s/%s", dir, record);
    char *theirs = read_text(path);
    if (!theirs) {
        rl_log(RL_LOG_INFO, "nvn", "the shader tables in %s do not name the device they were made for (no %s)", dir,
               record);
        return true;
    }
    const char *mine = g_device;
    if (!mine) {
        free(theirs);
        return true;
    }
    nvn_fit *fit = calloc(1, sizeof *fit);
    bool ok = true;
    if (fit)
        nvn_fit_compare(theirs, mine, fit);
    if (!fit || fit->layout_mismatch) {
        snprintf(g_stamp_why, sizeof g_stamp_why,
                 "cannot use the shader tables in %s: %s. Rebuild them with relift shaders for this run's device.json",
                 dir, fit ? fit->missing : "not enough memory to check the descriptor layout");
        rl_log(RL_LOG_ERROR, "nvn", "%s", g_stamp_why);
        ok = false;
    } else if (fit->missing_count) {
        snprintf(g_stamp_why, sizeof g_stamp_why,
                 "the shader tables in %s (%s) were made for %s, which offers what this device, %s, lacks: %s. The "
                 "driver refuses or crashes on programs that use it. Make the tables for this run's device.json (relift "
                 "shaders, or the on-device translation), or run on the driver the tables were made for; "
                 "RELIFT_NVN_TABLE_DEVICE=allow runs them anyway, for a deliberate test",
                 dir, record, fit->table_device, fit->this_device, fit->missing);
        const char *allow = getenv("RELIFT_NVN_TABLE_DEVICE");
        if (allow && !strcmp(allow, "allow"))
            rl_log(RL_LOG_WARN, "nvn", "%s (allowed by RELIFT_NVN_TABLE_DEVICE=allow)", g_stamp_why);
        else {
            rl_log(RL_LOG_ERROR, "nvn", "%s", g_stamp_why);
            ok = false;
        }
    } else if (fit->other_count) {
        rl_log(RL_LOG_INFO, "nvn", "the shader tables were made for %s; this device is %s, which offers all they use "
               "(%u other differences: %s)", fit->table_device, fit->this_device, fit->other_count, fit->other);
    }
    free(fit);
    free(theirs);
    return ok;
}

bool nvn_shader_stamp_check(char *why, size_t why_n)
{
    pick_tables();
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    if (!g_stamp_state) {
        char have[96], wantbuf[96];
        bool stamped = read_stamp(have, sizeof have);
        const char *want = NULL;
        if (g_expected_stamp) {
            snprintf(wantbuf, sizeof wantbuf, "%s%s", g_expected_stamp, g_tables.native ? "-native" : "");
            want = wantbuf;
        }
        const char *dir = nvn_shader_table_dir();
        const char *allow = getenv("RELIFT_NVN_TABLE_STAMP");
        bool allowed = allow && !strcmp(allow, "allow");
        g_stamp_state = 1;
        rl_log(RL_LOG_INFO, "nvn", "shader tables loaded: %s math, %s/%s.*, stamp %s (this build expects %s)",
               g_tables.native ? "native" : "exact", dir, g_tables.base, stamped ? have : "none", want ? want : "none");
        char path[1100], magic[8] = { 0 };
        table_path(path, sizeof path, "rlspi");
        FILE *spi = fopen(path, "rb");
        bool valid = spi && fread(magic, 1, 8, spi) == 8 && !memcmp(magic, "RLSPI006", 8);
        bool present = spi != NULL;
        if (spi)
            fclose(spi);
        table_path(path, sizeof path, "rlspv");
        if (!valid && (present || file_exists(path))) {
            const char *project = rl_report_info_value("project");
            if (!project || !*project)
                project = rl_app_title(NULL, 0);
            const char *reason = "unknown or missing interface";
            if (!memcmp(magic, "RLSPI001", 8))
                reason = "lacks storage image array records";
            else if (!memcmp(magic, "RLSPI002", 8))
                reason = "numbers two record kinds alike";
            else if (!memcmp(magic, "RLSPI003", 8))
                reason = "lacks affine store records";
            else if (!memcmp(magic, "RLSPI004", 8))
                reason = "lacks load range records";
            else if (!memcmp(magic, "RLSPI005", 8))
                reason = "cannot guarantee A2C_SPEC 0xffffffff passes all samples";
            snprintf(g_stamp_why, sizeof g_stamp_why,
                     "shader table ABI mismatch (%.8s, need RLSPI006): %s; run relift build in project %s. Tables: %s",
                     magic[0] ? magic : "missing", reason, project ? project : dir, dir);
            g_stamp_state = 2;
            rl_log(RL_LOG_ERROR, "nvn", "%s", g_stamp_why);
        } else if (want && (!stamped || strcmp(have, want))) {
            char made[128];
            if (stamped && nvn_tables_traced(dir))
                snprintf(made, sizeof made, "are a trace-mode table (relift shaders --trace) made by translator %.16s",
                         have);
            else if (stamped)
                snprintf(made, sizeof made, "were made by translator %s", have);
            else if (g_tables.native)
                snprintf(made, sizeof made,
                         "have no native-math table (gpu.math is native; no translator "
                         "stamp in table-native.stamp)");
            else
                snprintf(made, sizeof made, "have no translator stamp (made by an older relift)");
            snprintf(g_stamp_why, sizeof g_stamp_why,
                     "shader table stamp mismatch: the tables in %s %s, but this "
                     "program was built by translator %s; "
                     "run relift shaders and relink with one relift, or set "
                     "RELIFT_NVN_TABLE_STAMP=allow for a "
                     "deliberate A/B run%s",
                     dir, made, want,
                     g_tables.native ? " (the native-math tables are made by relift shaders --math native, not by the "
                                       "on-device translation, which makes exact tables only: gpu.math exact reads "
                                       "those)"
                                     : "");
            if (allowed)
                rl_log(RL_LOG_WARN, "nvn", "%s (allowed by RELIFT_NVN_TABLE_STAMP=allow)", g_stamp_why);
            else {
                g_stamp_state = 2;
                rl_log(RL_LOG_ERROR, "nvn", "%s", g_stamp_why);
            }
        }
        if (g_stamp_state == 1 && !device_check_locked(dir))
            g_stamp_state = 2;
    }
    bool ok = g_stamp_state == 1;
    if (!ok && why && why_n)
        snprintf(why, why_n, "%s", g_stamp_why);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

typedef struct warm_frame {
    uint64_t offset;
    uint32_t index;
} warm_frame;

static int compare_frame(const void *a, const void *b)
{
    const warm_frame *x = a, *y = b;
    return (x->offset > y->offset) - (x->offset < y->offset);
}

/** @brief The sorted directory remains searchable. Walk its payloads in disk order, which puts the
 * project's likely programs first. Older tables already store their frames in key order. */
static bool warm_order(table *t, uint32_t n)
{
    uint32_t i = 1;
    while (i < n && t->at[i - 1] <= t->at[i])
        i++;
    if (i >= n)
        return true;
    warm_frame *frames = calloc(n, sizeof *frames);
    uint32_t *order = calloc(n, 2 * sizeof *order);
    if (!frames || !order) {
        free(frames);
        free(order);
        return false;
    }
    for (i = 0; i < n; i++)
        frames[i] = (warm_frame){ t->at[i], i };
    qsort(frames, n, sizeof *frames, compare_frame);
    t->order = order;
    t->rank = order + n;
    for (i = 0; i < n; i++) {
        t->order[i] = frames[i].index;
        t->rank[frames[i].index] = i;
    }
    free(frames);
    return true;
}

static void warm_scope(table *t, size_t head, uint32_t n)
{
    if (!t->zstd || t->len - head < 12)
        return;
    size_t end = t->len - 12;
    const uint8_t *tail = t->all + end;
    bool scoped = !memcmp(tail, "RLWARM01", 8);
    if (!scoped && memcmp(tail, "RLPREF01", 8))
        return;
    uint64_t last = head;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = t->head + t->header + (size_t)i * t->entry;
        uint64_t size = ((uint64_t)le32(e + 40) + 3) & ~UINT64_C(3);
        if (t->at[i] < head || t->at[i] > end || size > end - t->at[i])
            return;
        if (t->at[i] + size > last)
            last = t->at[i] + size;
    }
    uint32_t trained = le32(tail + 8);
    if (last == end && trained <= n) {
        t->scoped = scoped;
        t->trained = trained;
    }
}

/** @brief Opens the picked table file with extension ext (magic) once; whole
 * reads all of it into memory. */
static table *open_table(table *t, const char *ext, const char *magic, bool whole)
{
    if (t->tried)
        return t->head ? t : NULL;
    t->tried = true;
    char path[1100];
    table_path(path, sizeof path, ext);
    FILE *f = fopen(path, "rb");
    uint8_t h[TABLE_HEAD_DICT];
    if (!f)
        return NULL;
    bool read = fread(h, 1, TABLE_HEAD, f) == TABLE_HEAD;
    bool spv = read && !strcmp(magic, "RLSPV001");
    bool dict_version = spv && !memcmp(h, "RLSPV003", 8);
    bool zstd = dict_version || (spv && !memcmp(h, "RLSPV002", 8));
    if (!read || (!zstd && memcmp(h, magic, 8))) {
        rl_log(RL_LOG_ERROR, "nvn", "%s is not a shader table", path);
        fclose(f);
        return NULL;
    }
    uint32_t n = le32(h + 8);
    uint32_t dictionary_len = 0;
    t->header = dict_version ? TABLE_HEAD_DICT : TABLE_HEAD;
    if (dict_version) {
        if (fread(h + TABLE_HEAD, 1, 4, f) != 4 || (dictionary_len = le32(h + TABLE_HEAD)) > MAX_TABLE_DICT) {
            rl_log(RL_LOG_ERROR, "nvn", "%s has an invalid shader table dictionary length", path);
            fclose(f);
            return NULL;
        }
    }
    t->zstd = zstd;
    t->entry = zstd ? TABLE_ENTRY_ZSTD : TABLE_ENTRY;
    size_t padded_dict = (dictionary_len + 3u) & ~3u;
    if (n > (SIZE_MAX - t->header - padded_dict) / t->entry) {
        fclose(f);
        return NULL;
    }
    size_t directory_end = t->header + (size_t)n * t->entry;
    size_t hb = directory_end + padded_dict;
    t->body = hb;
    if (whole) {
        if (!seek(f, 0) || fseek(f, 0, SEEK_END) != 0) {
            fclose(f);
            return NULL;
        }
        long end = ftell(f);
        t->len = end > 0 ? (size_t)end : 0;
        t->all = t->len >= hb ? malloc(t->len) : NULL;
        if (!t->all || !seek(f, 0) || fread(t->all, 1, t->len, f) != t->len) {
            free(t->all);
            t->all = NULL;
            fclose(f);
            rl_log(RL_LOG_ERROR, "nvn", "cannot read %s", path);
            return NULL;
        }
        fclose(f);
        t->head = t->all;
    } else {
        t->head = malloc(hb);
        if (!t->head || !seek(f, 0) || fread(t->head, 1, hb, f) != hb) {
            free(t->head);
            t->head = NULL;
            fclose(f);
            rl_log(RL_LOG_ERROR, "nvn", "cannot read %s", path);
            return NULL;
        }
        t->at = malloc(((size_t)n + 1) * sizeof *t->at);
        uint64_t at = hb;
        for (uint32_t i = 0; t->at && zstd && i < n; i++)
            t->at[i] = le64(t->head + t->header + (size_t)i * t->entry + 32);
        for (uint32_t i = 0; t->at && !zstd && i < n; i++) {
            const uint8_t *e = t->head + TABLE_HEAD + (size_t)i * TABLE_ENTRY;
            if (le32(e + 32) != (uint32_t)at) {
                rl_log(RL_LOG_ERROR, "nvn", "%s: entry %u is not where the entries before it end", path, i);
                free(t->at);
                t->at = NULL;
                break;
            }
            t->at[i] = at;
            at += 4ull * le32(e + 36);
        }
        if (!t->at) {
            free(t->head);
            t->head = NULL;
            fclose(f);
            return NULL;
        }
        if (dictionary_len) {
            const uint8_t *dictionary = t->head + directory_end;
            if (ZSTD_getDictID_fromDict(dictionary, dictionary_len))
                t->dictionary = ZSTD_createDDict(dictionary, dictionary_len);
            if (!t->dictionary) {
                free(t->at);
                free(t->head);
                t->at = NULL;
                t->head = NULL;
                fclose(f);
                rl_log(RL_LOG_ERROR, "nvn", "%s has an invalid shader table dictionary", path);
                return NULL;
            }
        }
        /* Map the immutable table once. File-backed pages are reclaimable; a heap copy would keep even
         * multi-gigabyte tables in anonymous memory. Fault them in before the first draw, not on a shader miss. */
#if defined(_WIN32)
        HANDLE file = (HANDLE)_get_osfhandle(_fileno(f));
        LARGE_INTEGER size;
        if (GetFileSizeEx(file, &size) && size.QuadPart >= (int64_t)hb && (uint64_t)size.QuadPart <= SIZE_MAX) {
            t->len = (size_t)size.QuadPart;
            HANDLE map = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
            if (map) {
                t->all = MapViewOfFile(map, FILE_MAP_READ, 0, 0, t->len);
                CloseHandle(map);
            }
        }
#else
        struct stat st;
        if (!fstat(fileno(f), &st) && st.st_size >= (off_t)hb && (uint64_t)st.st_size <= SIZE_MAX) {
            t->len = (size_t)st.st_size;
            void *map = mmap(NULL, t->len, PROT_READ, MAP_PRIVATE, fileno(f), 0);
            if (map != MAP_FAILED)
                t->all = map;
        }
#endif
        fclose(f);
        if (!t->all) {
            ZSTD_freeDDict(t->dictionary);
            t->dictionary = NULL;
            free(t->at);
            free(t->head);
            t->at = NULL;
            t->head = NULL;
            rl_log(RL_LOG_ERROR, "nvn", "cannot map %s", path);
            return NULL;
        }
        warm_scope(t, hb, n);
        if (!t->scoped)
            for (size_t pos = 0; pos < t->len; pos += 4096)
                (void)((volatile const uint8_t *)t->all)[pos];
        if (!warm_order(t, n))
            t->trained = 0;
    }
    t->n = n;
    return t;
}

/** @brief The entry of key (hex) in t (sorted 40-byte entries of a 32-byte key
 * and two u32), or NULL. */
static const uint8_t *table_find(const table *t, const char *key)
{
    uint8_t k[32];
    for (int i = 0; i < 32; i++) {
        int hi = hexv(key[2 * i]), lo = hexv(key[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return NULL;
        k[i] = (uint8_t)(hi << 4 | lo);
    }
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t *e = t->head + t->header + (size_t)mid * t->entry;
        int c = memcmp(e, k, 32);
        if (!c)
            return e;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

/**
 * @brief The added tables (nvn_xlate_missing): the translations made on this device for programs the table lacks,
 * each module decompressed, with its interface records, or the translator's refusal. Entries are never changed or
 * freed once listed, so a pointer to one stays good.
 */
typedef struct added {
    char key[65];
    uint32_t *words;
    size_t n;
    nvn_iface_rec *recs;
    uint32_t nrecs;
    char *refused;
} added;

static struct {
    pthread_mutex_t mu;
    added **v;
    uint32_t n, cap;
} g_added = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0 };

static const added *added_find(const char *key)
{
    nvn_xlate_added_load();
    pthread_mutex_lock(&g_added.mu);
    const added *a = NULL;
    for (uint32_t i = 0; i < g_added.n && !a; i++)
        if (!memcmp(g_added.v[i]->key, key, 64))
            a = g_added.v[i];
    pthread_mutex_unlock(&g_added.mu);
    return a;
}

/** @brief Lists a (taking it) unless its key is listed; false when it was. */
static bool added_put(added *a)
{
    pthread_mutex_lock(&g_added.mu);
    bool fresh = true;
    for (uint32_t i = 0; i < g_added.n && fresh; i++)
        fresh = memcmp(g_added.v[i]->key, a->key, 64) != 0;
    if (fresh && g_added.n == g_added.cap) {
        uint32_t cap = g_added.cap ? g_added.cap * 2 : 64;
        added **v = realloc(g_added.v, cap * sizeof *v);
        if (v) {
            g_added.v = v;
            g_added.cap = cap;
        }
    }
    if (fresh && g_added.n < g_added.cap)
        g_added.v[g_added.n++] = a;
    else
        fresh = false;
    pthread_mutex_unlock(&g_added.mu);
    if (!fresh) {
        free(a->words);
        free(a->recs);
        free(a->refused);
        free(a);
    }
    return fresh;
}

static void hex_of(const uint8_t *k, char out[65])
{
    static const char hx[] = "0123456789abcdef";
    for (int j = 0; j < 32; j++) {
        out[2 * j] = hx[k[j] >> 4];
        out[2 * j + 1] = hx[k[j] & 15];
    }
    out[64] = 0;
}

/** @brief The bytes of path (malloc'd, *n long), or NULL. */
static uint8_t *read_all(const char *path, size_t *n)
{
    *n = 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    struct stat st;
    uint8_t *b = NULL;
    if (fstat(fileno(f), &st) == 0 && st.st_size >= 0) {
        b = malloc((size_t)st.st_size + 1);
        if (b && fread(b, 1, (size_t)st.st_size, f) != (size_t)st.st_size) {
            free(b);
            b = NULL;
        }
        *n = (size_t)st.st_size;
    }
    fclose(f);
    return b;
}

int nvn_shader_added_read(const char *dir)
{
    char path[1200];
    size_t vn = 0, in = 0;
    bool native = nvn_shader_math_native();
    const char *base = native ? "table-native" : "table";
    snprintf(path, sizeof path, "%s/%s.rlspv", dir, base);
    uint8_t *v = read_all(path, &vn);
    snprintf(path, sizeof path, "%s/%s.rlspi", dir, base);
    uint8_t *ifc = read_all(path, &in);
    int listed = 0;
    bool dict_version = v && vn >= TABLE_HEAD_DICT && !memcmp(v, "RLSPV003", 8);
    size_t header = dict_version ? TABLE_HEAD_DICT : TABLE_HEAD;
    bool ok = v && ifc && vn >= header && in >= TABLE_HEAD && (dict_version || !memcmp(v, "RLSPV002", 8)) &&
              !memcmp(ifc, "RLSPI006", 8);
    uint32_t nv = ok ? le32(v + 8) : 0, ni = ok ? le32(ifc + 8) : 0;
    ok = ok && nv <= (vn - header) / TABLE_ENTRY_ZSTD && ni <= (in - TABLE_HEAD) / TABLE_ENTRY;
    size_t directory_end = ok ? header + (size_t)nv * TABLE_ENTRY_ZSTD : 0;
    size_t recs = TABLE_HEAD + (size_t)ni * TABLE_ENTRY;
    size_t body = directory_end;
    ZSTD_DDict *dict = NULL;
    ZSTD_DCtx *ctx = NULL;
    if (ok && dict_version) {
        uint32_t bytes = le32(v + TABLE_HEAD);
        size_t pad = ((size_t)bytes + 3) & ~(size_t)3;
        ok = bytes <= MAX_TABLE_DICT && pad <= vn - body;
        if (ok && bytes) {
            if (ZSTD_getDictID_fromDict(v + directory_end, bytes))
                dict = ZSTD_createDDict(v + directory_end, bytes);
            ctx = dict ? ZSTD_createDCtx() : NULL;
            ok = ctx != NULL;
        }
        if (ok)
            body += pad;
    }
    for (uint32_t i = 0; ok && i < nv; i++) {
        const uint8_t *e = v + header + (size_t)i * TABLE_ENTRY_ZSTD;
        uint64_t at = le64(e + 32);
        uint32_t stored = le32(e + 40), words = le32(e + 44);
        uint64_t bytes = 4ull * words;
        added *a = calloc(1, sizeof *a);
        if (!a)
            break;
        hex_of(e, a->key);
        bool fits = bytes <= SIZE_MAX - 4 && at >= body && at <= vn && stored <= vn - at;
        a->words = fits ? malloc((size_t)bytes + 4) : NULL;
        size_t got = 0;
        if (a->words)
            got = dict ? ZSTD_decompress_usingDDict(ctx, a->words, (size_t)bytes, v + at, stored, dict)
                       : ZSTD_decompress(a->words, (size_t)bytes, v + at, stored);
        if (!a->words || ZSTD_isError(got) || got != bytes) {
            rl_log(RL_LOG_ERROR, "nvn", "%s/table.rlspv: translation %s does not read", dir, a->key);
            free(a->words);
            free(a);
            ok = false;
            break;
        }
        a->n = words;
        const uint8_t *ie = NULL;
        for (uint32_t j = 0; j < ni && !ie; j++)
            if (!memcmp(ifc + TABLE_HEAD + (size_t)j * TABLE_ENTRY, e, 32))
                ie = ifc + TABLE_HEAD + (size_t)j * TABLE_ENTRY;
        if (ie) {
            uint32_t first = le32(ie + 32), count = le32(ie + 36);
            if (recs + 16 * ((size_t)first + count) <= in) {
                a->recs = calloc(count ? count : 1, sizeof *a->recs);
                for (uint32_t k = 0; a->recs && k < count; k++) {
                    const uint8_t *r = ifc + recs + 16 * ((size_t)first + k);
                    a->recs[k] = (nvn_iface_rec){ le32(r), le32(r + 4), le32(r + 8), le32(r + 12) };
                }
                a->nrecs = a->recs ? count : 0;
            }
        }
        listed += added_put(a);
    }
    ZSTD_freeDCtx(ctx);
    ZSTD_freeDDict(dict);
    free(v);
    free(ifc);
    snprintf(path, sizeof path, "%s/%s", dir, native ? "failed-native.txt" : "failed.txt");
    FILE *f = fopen(path, "r");
    char line[1024];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strlen(line) < 66 || line[64] != '\t')
            continue;
        added *a = calloc(1, sizeof *a);
        if (!a)
            break;
        memcpy(a->key, line, 64);
        a->refused = strdup(line + 65);
        listed += added_put(a);
    }
    if (f)
        fclose(f);
    return ok ? listed : -1;
}

void nvn_shader_added_reset(void)
{
    pthread_mutex_lock(&g_added.mu);
    /* Kept allocated: a reader may hold an entry. Only tests call this. */
    g_added.v = NULL;
    g_added.n = g_added.cap = 0;
    pthread_mutex_unlock(&g_added.mu);
}

bool nvn_shader_added_has(const char *key) { return added_find(key) != NULL; }

/**
 * @brief The program bytes (and GLSLC control section) the run saw for programs the table lacks, kept for
 * nvn_xlate_missing: only programs missing from the table are kept.
 */
typedef struct pending {
    char key[65];
    uint8_t *bytes, *ctl;
    size_t n, ctl_n;
} pending;

static struct {
    pthread_mutex_t mu;
    pending *v;
    uint32_t n, cap;
} g_pending = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0 };

static pending *pending_find_locked(const char *key)
{
    for (uint32_t i = 0; i < g_pending.n; i++)
        if (!memcmp(g_pending.v[i].key, key, 64))
            return &g_pending.v[i];
    return NULL;
}

void nvn_shader_pending_note(const char *key, const uint8_t *bytes, size_t n)
{
    pthread_mutex_lock(&g_pending.mu);
    if (!pending_find_locked(key)) {
        if (g_pending.n == g_pending.cap) {
            uint32_t cap = g_pending.cap ? g_pending.cap * 2 : 32;
            pending *v = realloc(g_pending.v, cap * sizeof *v);
            if (v) {
                g_pending.v = v;
                g_pending.cap = cap;
            }
        }
        uint8_t *copy = malloc(n ? n : 1);
        if (copy && g_pending.n < g_pending.cap) {
            memcpy(copy, bytes, n);
            pending *p = &g_pending.v[g_pending.n++];
            memset(p, 0, sizeof *p);
            memcpy(p->key, key, 65);
            p->bytes = copy;
            p->n = n;
        } else {
            free(copy);
        }
    }
    pthread_mutex_unlock(&g_pending.mu);
}

bool nvn_shader_pending(const char *key, uint8_t **bytes, size_t *n, uint8_t **ctl, size_t *ctl_n)
{
    *bytes = *ctl = NULL;
    *n = *ctl_n = 0;
    pthread_mutex_lock(&g_pending.mu);
    pending *p = pending_find_locked(key);
    if (p) {
        *bytes = malloc(p->n ? p->n : 1);
        if (*bytes)
            memcpy(*bytes, p->bytes, p->n), *n = p->n;
        if (p->ctl && (*ctl = malloc(p->ctl_n)))
            memcpy(*ctl, p->ctl, p->ctl_n), *ctl_n = p->ctl_n;
    }
    pthread_mutex_unlock(&g_pending.mu);
    return *bytes != NULL;
}

bool nvn_shader_refusal(const char *key, char *why, size_t why_n)
{
    char path[1200], line[1024];
    snprintf(path, sizeof path, "%s/failed.txt", nvn_shader_table_dir());
    FILE *f = fopen(path, "r");
    bool found = false;
    while (f && !found && fgets(line, sizeof line, f)) {
        if (strncmp(line, key, 64) || line[64] != '\t')
            continue;
        line[strcspn(line, "\r\n")] = 0;
        snprintf(why, why_n, "%s", line + 65);
        found = true;
    }
    if (f)
        fclose(f);
    const added *a = found ? NULL : added_find(key);
    if (a && a->refused) {
        snprintf(why, why_n, "%s", a->refused);
        found = true;
    }
    return found;
}

void nvn_shader_tables_reopen(void)
{
    pthread_mutex_lock(&g_lock);
    /* What was read of the old tables stays allocated: a lookup that began before may still hold a pointer into it. */
    memset(&g_spv, 0, sizeof g_spv);
    memset(&g_iface, 0, sizeof g_iface);
    g_stamp_state = 0;
    pthread_mutex_unlock(&g_lock);
}

static const uint8_t *spirv_entry(const char *key, table *snapshot)
{
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    table *t = open_table(&g_spv, "rlspv", "RLSPV001", false);
    const uint8_t *entry = t ? table_find(t, key) : NULL;
    if (entry && snapshot)
        *snapshot = *t;
    pthread_mutex_unlock(&g_lock);
    return entry;
}

static bool has_sph(const uint8_t *b)
{
    uint32_t w;
    memcpy(&w, b, 4);
    uint32_t kind = w & 0x1f, version = (w >> 5) & 0x1f, stage = (w >> 10) & 0xf;
    return (kind == 1 || kind == 2) && version == 4 && stage >= 1 && stage <= 5;
}

/* The end is itself guest data. Validate before the first header, memo comparison or
 * instruction scan, not after deriving a length from potentially obsolete bytes. The
 * NVN1 compute header is the longest prefix before the bounded instruction walk. */
static bool shader_readable(uint64_t code)
{
    return nvn_worker_read(code, MAX_PROGRAM_BYTES + 0x100u);
}

int nvn_shader_stage(const uint8_t *mem, uint64_t code)
{
    if (!shader_readable(code))
        return -1;
    if (nvn_generation() == 1) {
        int stage = 5;
        uint64_t start, len;
        if (nvn_v1_program(mem, code, &start, &len))
            nvn_v1_sph(mem + start, &stage);
        return stage;
    }
    const uint8_t *b = mem + code;
    if (!has_sph(b))
        return 5;
    uint32_t w;
    memcpy(&w, b, 4);
    static const int map[] = { -1, 0, 3, 4, 2, 1 };
    return map[(w >> 10) & 0xf];
}

uint64_t nvn_shader_extent(const uint8_t *mem, uint64_t code)
{
    const uint8_t *b = mem + code;
    uint64_t at = has_sph(b) ? SPH_BYTES : 0;
    for (; at + 16 <= MAX_PROGRAM_BYTES; at += 16)
        if (!memcmp(b + at, bra_self, sizeof bra_self))
            return at + 16;
    return 0;
}

static void make_dir(const char *p)
{
#if defined(_WIN32)
    _mkdir(p);
#else
    mkdir(p, 0777);
#endif
}

void nvn_mkdirs(const char *dir)
{
    char p[1024];
    int n = snprintf(p, sizeof p, "%s", dir);
    if (n <= 0 || n >= (int)sizeof p)
        return;
#if defined(_WIN32)
    for (char *s = p; *s; s++)
        if (*s == '\\')
            *s = '/';
#endif
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
#if defined(_WIN32)
            if ((s == p + 2 && p[1] == ':') || (s == p + 1 && p[0] == '/'))
                continue;
#endif
            *s = 0;
            make_dir(p);
            *s = '/';
        }
    make_dir(p);
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

void nvn_shader_mark_arch(const char *dir)
{
    if (nvn_generation() != 1)
        return;
    char path[1100];
    snprintf(path, sizeof path, "%s/arch.txt", dir);
    if (exists(path))
        return;
    nvn_mkdirs(dir);
    FILE *f = fopen(path, "wb");
    if (!f) {
        rl_log(RL_LOG_ERROR, "nvn", "cannot write %s: %s", path, strerror(errno));
        return;
    }
    fputs("sm53", f);
    fclose(f);
}

/** @brief Where the bytes of the program at code start and how many there are;
 * false when it has no end. */
static bool program_span(const uint8_t *mem, uint64_t code, uint64_t *start, uint64_t *len)
{
    if (nvn_generation() == 1)
        return nvn_v1_program(mem, code, start, len);
    *start = code;
    *len = nvn_shader_extent(mem, code);
    return *len != 0;
}

/** @brief The bytes of constant bank 1 a key covers when its program has a BRX (the first of them; see nvn_prog.c). */
#define BANK_WINDOW 0x200u
#define BANK_TAG "RLBANK01"

static struct {
    pthread_mutex_t mu;
    struct {
        uint64_t code, bank, size;
    } *v;
    uint32_t n, cap;
} g_banks = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0 };

void nvn_shader_bank_note(uint64_t code, uint64_t bank, uint64_t size)
{
    pthread_mutex_lock(&g_banks.mu);
    uint32_t i = 0;
    while (i < g_banks.n && g_banks.v[i].code != code)
        i++;
    if (i == g_banks.n && g_banks.n == g_banks.cap) {
        uint32_t cap = g_banks.cap ? g_banks.cap * 2 : 64;
        void *v = realloc(g_banks.v, cap * sizeof *g_banks.v);
        if (v) {
            g_banks.v = v;
            g_banks.cap = cap;
        }
    }
    if (i < g_banks.cap) {
        g_banks.v[i].code = code;
        g_banks.v[i].bank = bank;
        g_banks.v[i].size = size;
        if (i == g_banks.n)
            g_banks.n++;
    }
    pthread_mutex_unlock(&g_banks.mu);
}

/** @brief The bank of the program at code; 0 when none is known or it is larger than the window the key covers (logged: the program then has no translation to find, which stops the run with its name). */
static uint64_t bank_of_code(uint64_t code)
{
    uint64_t b = 0, size = 0;
    pthread_mutex_lock(&g_banks.mu);
    for (uint32_t i = 0; i < g_banks.n; i++)
        if (g_banks.v[i].code == code) {
            b = g_banks.v[i].bank;
            size = g_banks.v[i].size;
        }
    pthread_mutex_unlock(&g_banks.mu);
    if (b && size > BANK_WINDOW) {
        NVN_OWNER_LOG(RL_LOG_ERROR, "nvn", "the program at 0x%llx has a constant bank of 0x%llx bytes, larger than the 0x%x its key covers: refused",
               (unsigned long long)code, (unsigned long long)size, BANK_WINDOW);
        return 0;
    }
    return b;
}

/** @brief Whether the Maxwell code of [start, start + len) holds a BRX (the top 12 bits of an instruction are 0xe25). */
static bool v1_has_brx(const uint8_t *mem, uint64_t start, uint64_t len)
{
    uint64_t sph = nvn_v1_sph(mem + start, NULL) ? 0x50 : 0;
    for (uint64_t at = start + sph; at + 32 <= start + len; at += 32)
        for (unsigned k = 1; k < 4; k++) {
            uint64_t w;
            memcpy(&w, mem + at + 8 * k, 8);
            if (w >> 52 == 0xe25)
                return true;
        }
    return false;
}

/**
 * @brief The bytes a program's key hashes: its span, and for an NVN1 program with a BRX the window of its bank
 * after it as the build's scan appends it (so a program whose bank differs has another key). *owned is what the
 * caller frees (or NULL when the bytes are in guest memory).
 */
static const uint8_t *key_bytes(const uint8_t *mem, uint64_t code, uint64_t start, uint64_t len, size_t *n,
                                uint8_t **owned)
{
    *owned = NULL;
    *n = (size_t)len;
    uint64_t bank;
    if (nvn_generation() != 1 || !v1_has_brx(mem, start, len) || !(bank = bank_of_code(code)))
        return mem + start;
    if (bank >= start && bank - start >= len && bank - start <= MAX_PROGRAM_BYTES)
        len += (bank - start - len) / 32 * 32;
    if (!nvn_worker_read(start, len) || !nvn_worker_read(bank, BANK_WINDOW))
        return NULL;
    uint8_t *b = malloc((size_t)len + BANK_WINDOW + 12);
    if (!b)
        return mem + start;
    memcpy(b, mem + start, (size_t)len);
    memcpy(b + len, mem + bank, BANK_WINDOW);
    uint32_t w = BANK_WINDOW;
    memcpy(b + len + BANK_WINDOW, &w, 4);
    memcpy(b + len + BANK_WINDOW + 4, BANK_TAG, 8);
    *owned = b;
    *n = (size_t)len + BANK_WINDOW + 12;
    return b;
}

/**
 * @brief A program's key kept by its GPU address, so a draw does not hash the
 * program again: valid while the program's bytes equal the copy kept with it (a
 * compare runs many times faster than SHA-256 and is exact).
 */
typedef struct key_entry {
    uint64_t code, start, len;
    char key[65];
    uint8_t *bytes;
} key_entry;

static struct {
    pthread_mutex_t mu;
    key_entry *slots;
    uint32_t cap, n;
} g_keys = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0 };

static uint32_t key_slot(uint64_t code, uint32_t cap)
{
    return (uint32_t)((code >> 4) * 0x9E3779B97F4A7C15ull >> 32) & (cap - 1);
}

static key_entry *key_find(uint64_t code)
{
    if (!g_keys.cap)
        return NULL;
    for (uint32_t i = key_slot(code, g_keys.cap);; i = (i + 1) & (g_keys.cap - 1)) {
        key_entry *e = &g_keys.slots[i];
        if (!e->code || e->code == code)
            return e;
    }
}

static bool key_grow(void)
{
    uint32_t cap = g_keys.cap ? g_keys.cap * 2 : 1024;
    key_entry *slots = calloc(cap, sizeof *slots);
    if (!slots)
        return false;
    for (uint32_t i = 0; i < g_keys.cap; i++) {
        key_entry *e = &g_keys.slots[i];
        if (!e->code)
            continue;
        uint32_t j = key_slot(e->code, cap);
        while (slots[j].code)
            j = (j + 1) & (cap - 1);
        slots[j] = *e;
    }
    free(g_keys.slots);
    g_keys.slots = slots;
    g_keys.cap = cap;
    return true;
}

/**
 * @brief RELIFT_NVN_STAGE_MEMO=1: a program whose kept copy still equals the bytes at its address takes its key and
 * length from the copy without the end scan: equal bytes hold the same first self-branch, so the same end.
 */
bool nvn_stage_memo_on(void)
{
    static int on = -1;
    static int8_t is_ab = -1;
    return nvn_flag("RELIFT_NVN_STAGE_MEMO", &on, &is_ab);
}

bool nvn_shader_key(const uint8_t *mem, uint64_t code, char key[65], uint64_t *len)
{
    return nvn_shader_key_stage(mem, code, key, len, NULL);
}

bool nvn_shader_key_stage(const uint8_t *mem, uint64_t code, char key[65], uint64_t *len, int *stage)
{
    if (!shader_readable(code))
        return false;
    uint64_t start;
    if (stage && nvn_generation() != 1)
        *stage = nvn_shader_stage(mem, code);
    if (nvn_stage_memo_on() && code && nvn_generation() != 1) {
        pthread_mutex_lock(&g_keys.mu);
        key_entry *e = key_find(code);
        if (e && e->code && e->start == code && e->len && memcmp(e->bytes, mem + code, e->len) == 0) {
            memcpy(key, e->key, 65);
            *len = e->len;
            pthread_mutex_unlock(&g_keys.mu);
            return true;
        }
        pthread_mutex_unlock(&g_keys.mu);
    }
    if (!program_span(mem, code, &start, len))
        return false;
    if (stage && nvn_generation() == 1) {
        *stage = 5;
        nvn_v1_sph(mem + start, stage);
    }
    uint8_t *owned;
    size_t n;
    const uint8_t *bytes = key_bytes(mem, code, start, *len, &n, &owned);
    if (!bytes)
        return false;
    pthread_mutex_lock(&g_keys.mu);
    key_entry *e = key_find(code);
    if (e && e->code && e->start == start && e->len == n && memcmp(e->bytes, bytes, n) == 0) {
        memcpy(key, e->key, 65);
        pthread_mutex_unlock(&g_keys.mu);
        free(owned);
        return true;
    }
    rl_data_sha256(bytes, n, key);
    /* Hashing an uncached key is private. Only the owner may install it. */
    if (nvn_vk_range_worker()) {
        pthread_mutex_unlock(&g_keys.mu);
        free(owned);
        return true;
    }
    bool fresh = !e || !e->code;
    uint8_t *copy = malloc(n ? n : 1);
    if (copy && code && (!fresh || (g_keys.n + 1) * 2 <= g_keys.cap || key_grow())) {
        if (fresh) {
            e = key_find(code);
            e->code = code;
            g_keys.n++;
        }
        free(e->bytes);
        memcpy(copy, bytes, n);
        e->bytes = copy;
        e->start = start;
        e->len = n;
        memcpy(e->key, key, 65);
    } else {
        free(copy);
    }
    pthread_mutex_unlock(&g_keys.mu);
    free(owned);
    return true;
}

void nvn_shader_variant(char key[65], const char signature[65])
{
    if (!signature || !*signature)
        return;
    char pair[128];
    memcpy(pair, key, 64);
    memcpy(pair + 64, signature, 64);
    rl_data_sha256(pair, sizeof pair, key);
}

static bool note_code(const uint8_t *mem, uint64_t code, char key[65], char raw[65], const char signature[65])
{
    if (!shader_readable(code))
        return false;
    uint64_t start, len;
    if (!program_span(mem, code, &start, &len))
        return false;
    uint8_t *owned;
    size_t n;
    const uint8_t *bytes = key_bytes(mem, code, start, len, &n, &owned);
    if (!bytes)
        return false;
    rl_data_sha256(bytes, n, raw);
    memcpy(key, raw, 65);
    nvn_shader_variant(key, signature);
    bool in_table = spirv_entry(key, NULL) != NULL;
    if (!in_table && !nvn_shader_added_has(key))
        nvn_shader_pending_note(key, bytes, n);
    const char *record = getenv("RELIFT_NVN_RECORD");
    const char *dir = nvn_shader_dir();
    if (!record || !*record || in_table || !dir) {
        free(owned);
        return true;
    }
    char sub[1024], bin[1100];
    snprintf(sub, sizeof sub, "%s/programs", dir);
    snprintf(bin, sizeof bin, "%s/%s.bin", sub, raw);
    pthread_mutex_lock(&g_lock);
    if (!exists(bin)) {
        nvn_mkdirs(sub);
        nvn_shader_mark_arch(dir);
        FILE *f = fopen(bin, "wb");
        if (f) {
            fwrite(bytes, 1, n, f);
            fclose(f);
        } else {
            rl_log(RL_LOG_ERROR, "nvn", "cannot write %s: %s", bin, strerror(errno));
        }
    }
    pthread_mutex_unlock(&g_lock);
    free(owned);
    return true;
}

/** @brief Bytes of a GLSLC control section a record keeps: its header (the NVN1 constant words end at 0x708). */
#define RECORD_CONTROL_BYTES 0x800u

static void copy_control(const uint8_t *mem, const char key[65], const char raw[65], uint64_t control);

static void note_control(const uint8_t *mem, const char key[65], const char raw[65], uint64_t control)
{
    copy_control(mem, key, raw, control);
#ifdef RL_NVN_XLATE
    pthread_mutex_lock(&g_pending.mu);
    bool missing = pending_find_locked(key) != NULL;
    pthread_mutex_unlock(&g_pending.mu);
    if (missing)
        nvn_xlate_prefetch(key);
#endif
}

bool nvn_shader_register(const uint8_t *mem, uint64_t code, char key[65], uint64_t control, const char signature[65])
{
    char raw[65];
    if (!note_code(mem, code, key, raw, signature))
        return false;
    note_control(mem, key, raw, control);
    return true;
}

bool nvn_shader_note(const uint8_t *mem, uint64_t code, char key[65])
{
    char raw[65];
    return note_code(mem, code, key, raw, NULL);
}

void nvn_shader_note_control(const uint8_t *mem, const char key[65], uint64_t control)
{
    note_control(mem, key, key, control);
}

static void copy_control(const uint8_t *mem, const char key[65], const char raw[65], uint64_t control)
{
    if (!control)
        return;
    pthread_mutex_lock(&g_pending.mu);
    pending *p = pending_find_locked(key);
    bool want = p && !p->ctl;
    pthread_mutex_unlock(&g_pending.mu);
    const char *record = getenv("RELIFT_NVN_RECORD");
    bool rec = record && *record;
    if (!want && !rec)
        return;
    uint32_t n = RECORD_CONTROL_BYTES;
    while (n > 0x100u && hos_cache_range(control, n) != RL_OK)
        n -= 0x100u;
    if (hos_cache_range(control, n) != RL_OK)
        return;
    if (want) {
        uint8_t *c = malloc(n);
        if (c)
            memcpy(c, mem + control, n);
        pthread_mutex_lock(&g_pending.mu);
        p = pending_find_locked(key);
        if (p && !p->ctl && c) {
            p->ctl = c;
            p->ctl_n = n;
            c = NULL;
        }
        pthread_mutex_unlock(&g_pending.mu);
        free(c);
    }
    if (!rec)
        return;
    const char *dir = nvn_shader_dir();
    if (!dir)
        return;
    char bin[1200];
    if (nvn_generation() == 1 && strcmp(raw, key))
        snprintf(bin, sizeof bin, "%s/programs/%.64s.%.64s.ctl", dir, raw, key);
    else
        snprintf(bin, sizeof bin, "%s/programs/%.64s.ctl", dir, raw);
    pthread_mutex_lock(&g_lock);
    if (!exists(bin)) {
        FILE *f = fopen(bin, "wb");
        if (f) {
            fwrite(mem + control, 1, n, f);
            fclose(f);
        } else {
            rl_log(RL_LOG_ERROR, "nvn", "cannot write %s: %s", bin, strerror(errno));
        }
    }
    pthread_mutex_unlock(&g_lock);
}

/**
 * @brief RELIFT_NVN_SPV_OVERRIDE=<dir>: a file <dir>/<key>.spv replaces that program's translation (a diagnostic, to
 * measure what a driver makes of another form of the same shader, as with spirv-opt's output).
 */
static uint32_t *spv_override(const char *key, size_t *words)
{
    const char *d = getenv("RELIFT_NVN_SPV_OVERRIDE");
    if (!d || !*d)
        return NULL;
    char path[1200];
    snprintf(path, sizeof path, "%s/%.64s.spv", d, key);
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint32_t *w = n > 0 && n % 4 == 0 ? malloc((size_t)n) : NULL;
    if (w && fread(w, 1, (size_t)n, f) != (size_t)n) {
        free(w);
        w = NULL;
    }
    fclose(f);
    if (w)
        *words = (size_t)n / 4;
    return w;
}

uint32_t *nvn_shader_spirv(const char *key, size_t *words)
{
    table t;
    const uint8_t *e = spirv_entry(key, &t);
    *words = 0;
    uint32_t *ov = spv_override(key, words);
    if (ov)
        return ov;
    if (!e) {
#ifdef RL_NVN_XLATE
        nvn_xlate_fence(key);
#endif
        const added *a = added_find(key);
        if (!a || !a->words)
            return NULL;
        uint32_t *w = malloc(a->n * 4 + 4);
        if (w) {
            memcpy(w, a->words, a->n * 4);
            *words = a->n;
        }
        return w;
    }
    uint64_t at = t.at[(size_t)(e - t.head - t.header) / t.entry];
    uint32_t n = t.zstd ? le32(e + 44) : le32(e + 36);
    uint64_t bytes = 4ull * n;
    uint64_t stored = t.zstd ? le32(e + 40) : bytes;
    bool in_bounds = bytes <= SIZE_MAX && at >= t.body && at <= t.len && stored <= t.len - at;
    uint32_t *w = in_bounds ? malloc((size_t)bytes) : NULL;
    bool ok = w != NULL;
    if (ok && t.zstd) {
        size_t got = 0;
        if (t.dictionary) {
            ZSTD_DCtx *ctx = ZSTD_createDCtx();
            if (ctx) {
                got = ZSTD_decompress_usingDDict(ctx, w, (size_t)bytes, t.all + at, (size_t)stored, t.dictionary);
                ZSTD_freeDCtx(ctx);
            } else {
                ok = false;
            }
        } else {
            got = ZSTD_decompress(w, (size_t)bytes, t.all + at, (size_t)stored);
        }
        ok = ok && !ZSTD_isError(got) && got == bytes;
    } else if (ok) {
        memcpy(w, t.all + at, (size_t)stored);
    }
    if (!ok) {
        free(w);
        char path[1100];
        table_path(path, sizeof path, "rlspv");
        rl_log(RL_LOG_ERROR, "nvn", "cannot read translation %s from %s", key, path);
        return NULL;
    }
    *words = n;
    return w;
}

bool nvn_mesh_info_of(const nvn_iface_rec *recs, uint32_t n, nvn_mesh_info *out)
{
    *out = (nvn_mesh_info){ 0 };
    for (uint32_t i = 0; i < n; i++) {
        const nvn_iface_rec *r = &recs[i];
        if (r->kind == NVN_IFACE_MESH) {
            out->present = true;
            out->stage = r->bank & 0xff;
            out->native = (r->bank >> 8 & 1) != 0;
            out->indexed = (r->bank >> 9 & 1) != 0;
            out->first_tasks = (r->bank >> 10 & 1) != 0;
            out->slots = r->offset;
            out->topology = r->spec;
        } else if (r->kind == NVN_IFACE_MESH_LIMITS) {
            out->max_vertices = r->bank;
            out->max_primitives = r->offset;
            out->payload_words = r->spec;
        } else if (r->kind == NVN_IFACE_MESH_RECORD) {
            out->record_words = r->bank;
            out->index_words = r->offset;
            out->task_lanes = r->spec & 0xffff;
            out->mesh_lanes = r->spec >> 16;
        }
    }
    return out->present;
}

void nvn_shader_gs_key(const char *name, const char *key, char gs_key[65])
{
    static const char lead[] = "relift gs input ";
    uint8_t buf[sizeof lead + 32 + 32];
    size_t n = strlen(lead), m = strlen(name);
    if (m > 32)
        m = 32;
    memcpy(buf, lead, n);
    memcpy(buf + n, name, m);
    for (uint32_t i = 0; i < 32; i++) {
        int hi = hexv(key[2 * i]), lo = hexv(key[2 * i + 1]);
        buf[n + m + i] = (uint8_t)(hi << 4 | lo);
    }
    rl_data_sha256(buf, n + m + 32, gs_key);
}

void nvn_shader_helper_key(const char *kind, const char *key, char hkey[65])
{
    static const char scan[] = "relift mesh scan", vertex[] = "relift mesh vertex", stash[] = "relift vs stash",
                      pass[] = "relift gs pass", poscap[] = "relift vs poscap";
    const char *what = !strcmp(kind, "scan")     ? scan
                       : !strcmp(kind, "stash")  ? stash
                       : !strcmp(kind, "pass")   ? pass
                       : !strcmp(kind, "poscap") ? poscap
                                                 : vertex;
    size_t n = strlen(what);
    uint8_t buf[sizeof poscap + sizeof vertex + 32];
    memcpy(buf, what, n);
    for (uint32_t i = 0; i < 32; i++) {
        int hi = hexv(key[2 * i]), lo = hexv(key[2 * i + 1]);
        buf[n + i] = (uint8_t)(hi << 4 | lo);
    }
    rl_data_sha256(buf, n + 32, hkey);
}

uint32_t nvn_shader_iface(const char *key, nvn_iface_rec *out, uint32_t max)
{
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    table *t = open_table(&g_iface, "rlspi", "RLSPI006", true);
    pthread_mutex_unlock(&g_lock);
    const uint8_t *e = t ? table_find(t, key) : NULL;
    if (!e) {
        const added *a = spirv_entry(key, NULL) ? NULL : added_find(key);
        if (!a || !a->words)
            return 0;
        for (uint32_t i = 0; out && i < a->nrecs && i < max; i++)
            out[i] = a->recs[i];
        return a->nrecs;
    }
    uint32_t first = le32(e + 32), count = le32(e + 36);
    size_t recs = TABLE_HEAD + (size_t)t->n * TABLE_ENTRY, room = (t->len - recs) / 16;
    if (first > room || count > room - first)
        return 0;
    for (uint32_t i = 0; out && i < count && i < max; i++) {
        const uint8_t *r = t->all + recs + 16 * ((size_t)first + i);
        out[i] = (nvn_iface_rec){ le32(r), le32(r + 4), le32(r + 8), le32(r + 12) };
    }
    return count;
}

bool nvn_shader_find_kernel(const char *name, char key[65])
{
    if (!name || !*name)
        return false;
    size_t len = strlen(name);
    if (len > UINT32_MAX)
        return false;
    pthread_mutex_lock(&g_lock);
    const table *opened = open_table(&g_iface, "rlspi", "RLSPI006", true);
    const table snapshot = opened ? *opened : (table){0};
    pthread_mutex_unlock(&g_lock);
    if (!snapshot.all)
        return false;
    const table *t = &snapshot;
    const uint8_t *found = NULL;
    uint32_t name_hash = nvn_kernel_name_hash(name);
    size_t recs = TABLE_HEAD + (size_t)t->n * TABLE_ENTRY, room = (t->len - recs) / 16;
    for (uint32_t i = 0; i < t->n; i++) {
        const uint8_t *e = t->all + TABLE_HEAD + (size_t)i * TABLE_ENTRY;
        uint32_t first = le32(e + 32), count = le32(e + 36);
        if (first > room || count > room - first)
            return false;
        for (uint32_t j = 0; j < count; j++) {
            const uint8_t *r = t->all + recs + 16 * ((size_t)first + j);
            if (le32(r) != NVN_IFACE_KERNEL_NAME || le32(r + 4) != name_hash)
                continue;
            if (le32(r + 12) != 1)
                continue;
            if (le32(r + 8) != len)
                continue;
            size_t chunks = len / 12 + (len % 12 != 0);
            if (chunks > count - j - 1)
                return false;
            bool match = true;
            for (size_t n = 0; n < chunks; n++) {
                const uint8_t *part = r + 16 * (n + 1);
                if (le32(part) != NVN_IFACE_KERNEL_BYTES)
                    return false;
                size_t left = len - n * 12;
                if (memcmp(part + 4, name + n * 12, left < 12 ? left : 12))
                    match = false;
            }
            if (match) {
                if (found && memcmp(found, e, 32))
                    return false;
                found = e;
            }
        }
    }
    if (found)
        hex_of(found, key);
    return found != NULL;
}

bool nvn_shader_resolve_kernel(const char *name, char key[65], char *why, size_t why_n)
{
    if (!nvn_shader_stamp_check(why, why_n))
        return false;
    if (nvn_shader_find_kernel(name, key))
        return true;
    return nvn_xlate_missing_kernel(name, key, why, why_n);
}

bool nvn_shader_image_arrays(uint64_t *used)
{
    *used = 0;
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    table *t = open_table(&g_iface, "rlspi", "RLSPI006", true);
    pthread_mutex_unlock(&g_lock);
    if (!t)
        return false;
    size_t recs = TABLE_HEAD + (size_t)t->n * TABLE_ENTRY;
    bool any = false;
    for (size_t at = recs; at + 16 <= t->len; at += 16) {
        uint32_t b = le32(t->all + at + 4);
        if (le32(t->all + at) != NVN_IFACE_IMAGE_BINDING || b < 32 || (b - 32) % 8 >= 6 || (b - 32) / 8 >= 9)
            continue;
        *used |= 1ull << ((b - 32) / 8 * 6 + (b - 32) % 8);
        any = true;
    }
    nvn_xlate_added_load();
    pthread_mutex_lock(&g_added.mu);
    for (uint32_t i = 0; i < g_added.n; i++)
        for (uint32_t j = 0; j < g_added.v[i]->nrecs; j++) {
            uint32_t b = g_added.v[i]->recs[j].bank;
            if (g_added.v[i]->recs[j].kind != NVN_IFACE_IMAGE_BINDING || b < 32 || (b - 32) % 8 >= 6 ||
                (b - 32) / 8 >= 9)
                continue;
            *used |= 1ull << ((b - 32) / 8 * 6 + (b - 32) % 8);
            any = true;
        }
    pthread_mutex_unlock(&g_added.mu);
    return any;
}

uint32_t nvn_shader_count(void)
{
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    table *t = open_table(&g_spv, "rlspv", "RLSPV001", false);
    pthread_mutex_unlock(&g_lock);
    return t ? t->n : 0;
}

uint32_t nvn_shader_prefix(void)
{
    pthread_mutex_lock(&g_lock);
    uint32_t prefix = g_spv.scoped ? 0 : g_spv.trained;
    pthread_mutex_unlock(&g_lock);
    return prefix;
}

bool nvn_shader_trained_count(uint32_t *count)
{
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    table *t = open_table(&g_spv, "rlspv", "RLSPV001", false);
    bool scoped = t && t->scoped;
    *count = scoped ? t->trained : 0;
    pthread_mutex_unlock(&g_lock);
    return scoped;
}

bool nvn_shader_index(const char *key, uint32_t *index)
{
    pthread_mutex_lock(&g_lock);
    const uint8_t *e = g_spv.head ? table_find(&g_spv, key) : NULL;
    if (e) {
        uint32_t i = (uint32_t)((size_t)(e - (g_spv.head + g_spv.header)) / g_spv.entry);
        *index = g_spv.rank ? g_spv.rank[i] : i;
    }
    pthread_mutex_unlock(&g_lock);
    return e != NULL;
}

bool nvn_shader_key_at(uint32_t i, char key[65])
{
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    table *t = open_table(&g_spv, "rlspv", "RLSPV001", false);
    pthread_mutex_unlock(&g_lock);
    if (!t || i >= t->n)
        return false;
    static const char hex[] = "0123456789abcdef";
    if (t->order)
        i = t->order[i];
    const uint8_t *e = t->head + t->header + (size_t)i * t->entry;
    for (int j = 0; j < 32; j++) {
        key[2 * j] = hex[e[j] >> 4];
        key[2 * j + 1] = hex[e[j] & 15];
    }
    key[64] = 0;
    return true;
}

bool nvn_shader_table_hash(char hex[65])
{
    nvn_xlate_wait();
    pthread_mutex_lock(&g_lock);
    table *t = open_table(&g_spv, "rlspv", "RLSPV001", false);
    pthread_mutex_unlock(&g_lock);
    if (!t)
        return false;
    size_t hb = t->body;
    char stamp[64] = "";
    read_stamp(stamp, sizeof stamp);
    uint8_t *buf = malloc(hb + sizeof stamp);
    if (!buf)
        return false;
    memcpy(buf, t->head, hb);
    memcpy(buf + hb, stamp, sizeof stamp);
    rl_data_sha256(buf, hb + sizeof stamp, hex);
    free(buf);
    return true;
}
