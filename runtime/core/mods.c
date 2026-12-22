/**
 * @file mods.c
 * @brief Bundled code mods: the choice at start, the on-flag snapshots, the data
 * writes and the live switch at frame boundaries (relift/mods.h).
 */
#include "core.h"
#include "mod_file.h"

#include <stdarg.h>

#include <relift/appinfo.h>
#include <relift/mods.h>
#include <relift/settings.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

bool rl_mods_default_dir(char *out, size_t cap)
{
    struct stat st;
    if (rl_settings_mod_count() || getenv("RELIFT_MODS") || !rl_exe_dir(out, cap))
        return false;
    size_t len = strlen(out);
    if (cap - len < sizeof "/mods")
        return false;
    memcpy(out + len, "/mods", sizeof "/mods");
    return stat(out, &st) == 0 && S_ISDIR(st.st_mode);
}

/** @brief One published set of on flags: immutable once published. */
struct rl_mod_snapshot {
    size_t refs;
    uint32_t count;
    uint64_t words[];
};

/** @brief The newest snapshot. Every change publishes a new one with one atomic swap; readers take the pointer once. */
static struct rl_mod_snapshot *_Atomic g_snap;

static pthread_mutex_t g_pub = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_key_t g_public, g_lifted;
static bool g_keys_ready;

static void unpin(rl_mod_snapshot *s)
{
    if (s && !--s->refs)
        free(s);
}

static void thread_unpin(void *ptr)
{
    pthread_mutex_lock(&g_pub);
    unpin(ptr);
    pthread_mutex_unlock(&g_pub);
}

static void create_keys(void)
{
    if (pthread_key_create(&g_public, thread_unpin))
        return;
    if (pthread_key_create(&g_lifted, thread_unpin)) {
        pthread_key_delete(g_public);
        return;
    }
    g_keys_ready = true;
}

static const rl_mod_snapshot *pin(pthread_key_t *key)
{
    pthread_once(&g_once, create_keys);
    if (!g_keys_ready)
        return NULL;
    rl_mod_snapshot *held = pthread_getspecific(*key);
    if (held == atomic_load_explicit(&g_snap, memory_order_acquire))
        return held;
    pthread_mutex_lock(&g_pub);
    rl_mod_snapshot *next = atomic_load_explicit(&g_snap, memory_order_relaxed);
    if (pthread_setspecific(*key, next)) {
        pthread_mutex_unlock(&g_pub);
        return NULL;
    }
    if (next)
        ++next->refs;
    unpin(held);
    pthread_mutex_unlock(&g_pub);
    return next;
}

/** @brief The mods of rl_mods_attach, the guest layer's memory access and the game's own bytes under each data. */
static struct {
    pthread_mutex_t lock;
    const rl_mods *m;
    rl_mod_read_fn *read;
    rl_mod_write_fn *write;
    void *user;
    uint8_t **orig;
    bool *on;
    const rl_mod_requirement *last_missing;
} g_live = { .lock = PTHREAD_MUTEX_INITIALIZER };

const rl_mod_snapshot *rl_mods_snapshot(void) { return pin(&g_public); }

bool rl_mod_snapshot_on(const rl_mod_snapshot *s, uint32_t index)
{
    return s && index < s->count && ((s->words[index >> 6] >> (index & 63u)) & 1u);
}

uint32_t rl_mod_snapshot_count(const rl_mod_snapshot *s) { return s ? s->count : 0; }

bool rl_mod_on(uint32_t index)
{
    pthread_mutex_lock(&g_pub);
    bool on = rl_mod_snapshot_on(atomic_load_explicit(&g_snap, memory_order_relaxed), index);
    pthread_mutex_unlock(&g_pub);
    return on;
}

const uint64_t *rl_mods_words(void)
{
    const rl_mod_snapshot *s = pin(&g_lifted);
    return s ? s->words : NULL;
}

/** @brief Publishes the flags of on (count of them) as a new snapshot, swapped in at once. Callers hold g_live.lock or run at start. */
static int publish_flags(uint32_t count, const bool *on)
{
    uint32_t words = count / 64u + (count % 64u != 0);
    struct rl_mod_snapshot *n = calloc(1, sizeof *n + (words ? words : 1) * sizeof n->words[0]);
    if (!n)
        return -1;
    n->refs = 1;
    n->count = count;
    for (uint32_t i = 0; i < count; i++)
        if (on && on[i])
            n->words[i >> 6] |= UINT64_C(1) << (i & 63u);
    pthread_mutex_lock(&g_pub);
    struct rl_mod_snapshot *old = atomic_exchange_explicit(&g_snap, n, memory_order_acq_rel);
    unpin(old);
    pthread_mutex_unlock(&g_pub);
    return 0;
}

static _Atomic(const rl_mods *) file_mods;

const char *rl_mod_file_key(uint32_t index)
{
    const rl_mods *m = atomic_load(&file_mods);
    return m && index < m->count ? m->mods[index].key : NULL;
}

static int publish_on(const rl_mods *m, const bool *on)
{
    int rc = publish_flags(m->count, on);
    if (!rc)
        atomic_store(&file_mods, m);
    return rc;
}

/** @brief Report the settings of an enabled mod after resolving every settings layer. */
static void log_mod(const rl_mod *mod)
{
    rl_log(RL_LOG_INFO, "mods", "bundled mod %s is on", mod->key);
    for (const char *const *hook = mod->hooks; hook && *hook; hook++)
        rl_log(RL_LOG_INFO, "mods", "%s hook %s", mod->key, *hook);
    size_t count = rl_settings_count();
    for (size_t i = 0; i < count; i++) {
        const rl_setting_def *def = rl_settings_def_at(i);
        if (!def || !def->owner || strcmp(mod->key + sizeof("mod.") - 1, def->owner) != 0)
            continue;
        char value[1024];
        if (rl_setting_text(def->key, RL_SOURCE_ENV, value, sizeof value))
            rl_log(RL_LOG_INFO, "mods", "%s setting %s = %s", mod->key, def->key, value);
    }
}

bool rl_mods_valid_layout(const rl_mods *m)
{
    if (m->abi == RL_MODS_ABI_V2 && m->mod_size == sizeof(rl_mod) && (!m->count || m->mods) &&
        (!m->exclusive_count || m->exclusive) && (!m->requirement_count || m->requirements)) {
        for (uint32_t k = 0; k < m->exclusive_count; k++) {
            uint16_t x = m->exclusive[2 * k], y = m->exclusive[2 * k + 1];
            if (x >= m->count || y >= m->count || x == y) {
                rl_log(RL_LOG_ERROR, "mods", "invalid bundled mod exclusive pair; rebuild with relift build");
                return false;
            }
        }
        for (uint32_t k = 0; k < m->requirement_count; k++) {
            const rl_mod_requirement *r = &m->requirements[k];
            if (r->mod >= m->count || r->dependency >= m->count || r->mod == r->dependency) {
                rl_log(RL_LOG_ERROR, "mods", "invalid bundled mod requirement; rebuild with relift build");
                return false;
            }
        }
        return true;
    }
    /* Legacy tables have no identity field. Use the executable that contains the stale object. */
    char path[4096];
    const char *name = rl_exe_path(path, sizeof path) ? path : rl_app_title(NULL, 0);
    const char *base = name ? strrchr(name, '/') : NULL;
    rl_log(RL_LOG_ERROR, "mods", "bundled mod ABI mismatch; rebuild project '%s' with relift build",
           base ? base + 1 : (name ? name : "unknown"));
    return false;
}

/* Check every direct edge against the complete candidate set, not declaration order. */
static bool requirements_met(const rl_mods *m, const bool *on, const rl_mod_requirement **last)
{
    for (uint32_t k = 0; k < m->requirement_count; k++) {
        const rl_mod_requirement *r = &m->requirements[k];
        if (on[r->mod] && !on[r->dependency]) {
            /* A rejected live request stays pending until the player fixes it. Log once, not every frame. */
            if (!last || *last != r)
                rl_log(RL_LOG_ERROR, "mods", "%s requires %s; enable the dependency or disable the mod",
                       m->mods[r->mod].key, m->mods[r->dependency].key);
            if (last)
                *last = r;
            return false;
        }
    }
    return true;
}

int rl_mods_choose(const rl_mods *m, bool *on)
{
    if (!m)
        return 0;
    if (!rl_mods_valid_layout(m))
        return -1;
    bool *local = calloc(m->count ? m->count : 1, sizeof *local);
    if (!local) {
        rl_log(RL_LOG_ERROR, "mods", "no memory for %u bundled mods", m->count);
        return -1;
    }
    for (uint32_t i = 0; i < m->count; i++)
        local[i] = rl_setting_bool(m->mods[i].key);
    for (uint32_t k = 0; k < m->exclusive_count; k++) {
        uint16_t x = m->exclusive[2 * k], y = m->exclusive[2 * k + 1];
        if (local[x] && local[y]) {
            rl_log(RL_LOG_ERROR, "mods", "%s and %s are exclusive; turn one of them off", m->mods[x].key,
                   m->mods[y].key);
            free(local);
            return -1;
        }
    }
    if (!requirements_met(m, local, NULL) || publish_on(m, local) != 0) {
        free(local);
        return -1;
    }
    char set[256];
    size_t k = 0;
    set[0] = 0;
    for (uint32_t i = 0; i < m->count; i++) {
        if (local[i]) {
            log_mod(&m->mods[i]);
            int w = snprintf(set + k, sizeof set - k, "%s%s", k ? " " : "", m->mods[i].key);
            if (w > 0 && (size_t)w < sizeof set - k)
                k += (size_t)w;
        }
        if (on)
            on[i] = local[i];
    }
    rl_report_info("mods", k ? set : "none");
    free(local);
    return 0;
}

void rl_mods_each_data(const rl_mods *m, const bool *on, rl_mod_write_fn *write, void *user)
{
    if (!m || !on || !write || !rl_mods_valid_layout(m))
        return;
    for (uint32_t i = 0; i < m->count; i++) {
        if (!on[i])
            continue;
        for (uint32_t d = 0; d < m->mods[i].data_count; d++) {
            const rl_mod_data *x = &m->mods[i].data[d];
            write(user, x->addr, x->bytes, x->size);
        }
    }
}

static void forget(void)
{
    if (g_live.m && g_live.orig) {
        size_t n = 0;
        for (uint32_t i = 0; i < g_live.m->count; i++)
            n += g_live.m->mods[i].data_count;
        for (size_t j = 0; j < n; j++)
            free(g_live.orig[j]);
    }
    free(g_live.orig);
    g_live.orig = NULL;
    free(g_live.on);
    g_live.on = NULL;
    g_live.m = NULL;
    g_live.last_missing = NULL;
}

int rl_mods_attach(const rl_mods *m, rl_mod_read_fn *read, rl_mod_write_fn *write, void *user)
{
    if (!m)
        return rl_mods_choose(m, NULL);
    if (!rl_mods_valid_layout(m))
        return -1;
    bool *on = calloc(m->count ? m->count : 1, sizeof *on);
    if (!on || rl_mods_choose(m, on) != 0) {
        free(on);
        return -1;
    }
    pthread_mutex_lock(&g_live.lock);
    forget();
    g_live.on = on;
    size_t n = 0;
    for (uint32_t i = 0; i < m->count; i++)
        n += m->mods[i].data_count;
    g_live.orig = n ? calloc(n, sizeof *g_live.orig) : NULL;
    size_t j = 0;
    for (uint32_t i = 0; i < m->count && read; i++)
        for (uint32_t d = 0; d < m->mods[i].data_count; d++, j++) {
            const rl_mod_data *x = &m->mods[i].data[d];
            if (g_live.orig && m->mods[i].live && (g_live.orig[j] = malloc(x->size)) != NULL)
                read(user, x->addr, g_live.orig[j], x->size);
        }
    g_live.m = m;
    g_live.read = read;
    g_live.write = write;
    g_live.user = user;
    pthread_mutex_unlock(&g_live.lock);
    rl_mods_each_data(m, on, write, user);
    return 0;
}

uint32_t rl_mods_frame(void)
{
    pthread_mutex_lock(&g_live.lock);
    const rl_mods *m = g_live.m;
    if (!m) {
        pthread_mutex_unlock(&g_live.lock);
        return 0;
    }
    bool *want = malloc((m->count ? m->count : 1) * sizeof *want);
    struct refusal {
        const char *drop, *keep;
    } *refused = malloc((m->count ? m->count : 1) * sizeof *refused);
    if (!want || !refused) {
        free(want);
        free(refused);
        pthread_mutex_unlock(&g_live.lock);
        return 0;
    }
    uint32_t changed = 0;
    for (uint32_t i = 0; i < m->count; i++) {
        want[i] = g_live.on[i];
        if (m->mods[i].live && rl_setting_bool(m->mods[i].key) != g_live.on[i]) {
            want[i] = !g_live.on[i];
            changed++;
        }
    }
    if (!changed) {
        g_live.last_missing = NULL;
        free(want);
        free(refused);
        pthread_mutex_unlock(&g_live.lock);
        return 0;
    }
    uint32_t nrefused = 0;
    for (uint32_t k = 0; k < m->exclusive_count; k++) {
        uint16_t x = m->exclusive[2 * k], y = m->exclusive[2 * k + 1];
        if (!want[x] || !want[y])
            continue;
        uint16_t drop = g_live.on[x] ? y : g_live.on[y] ? x : y;
        want[drop] = false;
        refused[nrefused++] = (struct refusal){m->mods[drop].key, m->mods[drop == x ? y : x].key};
    }
    /* Exclusive resolution can itself remove a prerequisite. Never partially apply the batch. */
    const rl_mod_requirement *previous = g_live.last_missing;
    bool valid = requirements_met(m, want, &g_live.last_missing);
    if (valid || previous != g_live.last_missing)
        for (uint32_t i = 0; i < nrefused; i++)
            rl_log(RL_LOG_WARN, "mods", "%s stays off: it is exclusive with %s, which is on", refused[i].drop,
                   refused[i].keep);
    if (!valid) {
        free(want);
        free(refused);
        pthread_mutex_unlock(&g_live.lock);
        return 0;
    }
    g_live.last_missing = NULL;
    uint32_t switched = 0;
    for (uint32_t i = 0; i < m->count; i++)
        if (want[i] != g_live.on[i])
            switched++;
    if (switched) {
        size_t j = 0;
        for (uint32_t i = 0; i < m->count; i++)
            for (uint32_t d = 0; d < m->mods[i].data_count; d++, j++)
                if (g_live.on[i] && !want[i] && g_live.write && g_live.orig && g_live.orig[j])
                    g_live.write(g_live.user, m->mods[i].data[d].addr, g_live.orig[j], m->mods[i].data[d].size);
        if (g_live.write)
            rl_mods_each_data(m, want, g_live.write, g_live.user);
        for (uint32_t i = 0; i < m->count; i++)
            if (want[i] != g_live.on[i])
                rl_log(RL_LOG_INFO, "mods", "bundled mod %s is %s", m->mods[i].key, want[i] ? "on" : "off");
        memcpy(g_live.on, want, m->count * sizeof want[0]);
        publish_on(m, want);
    }
    pthread_mutex_unlock(&g_live.lock);
    for (uint32_t i = 0; i < nrefused; i++)
        rl_settings_set(refused[i].drop, "false");
    free(want);
    free(refused);
    return switched;
}

void rl_mods_reset(void)
{
    pthread_mutex_lock(&g_live.lock);
    forget();
    publish_flags(0, NULL);
    atomic_store(&file_mods, NULL);
    pthread_mutex_unlock(&g_live.lock);
}

void relift_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    rl_vlog(RL_LOG_INFO, "mod", fmt, ap);
    va_end(ap);
}

static struct {
    pthread_mutex_t lock;
    rl_mod_memory_fn *fn;
    uint64_t at, left;
} g_memory = { .lock = PTHREAD_MUTEX_INITIALIZER };

void rl_mods_set_memory(rl_mod_memory_fn *fn)
{
    pthread_mutex_lock(&g_memory.lock);
    g_memory.fn = fn;
    g_memory.at = g_memory.left = 0;
    pthread_mutex_unlock(&g_memory.lock);
}

uint64_t relift_guest_memory(uint64_t size)
{
    const uint64_t chunk = 0x10000;
    size = (size + 15) & ~(uint64_t)15;
    if (!size || size > (UINT64_C(1) << 32))
        return 0;
    pthread_mutex_lock(&g_memory.lock);
    if (size > g_memory.left && g_memory.fn) {
        uint64_t want = size > chunk ? (size + chunk - 1) & ~(chunk - 1) : chunk;
        uint64_t a = g_memory.fn(want);
        if (a)
            g_memory.at = a, g_memory.left = want;
    }
    uint64_t got = 0;
    if (size <= g_memory.left) {
        got = g_memory.at;
        g_memory.at += size;
        g_memory.left -= size;
    }
    pthread_mutex_unlock(&g_memory.lock);
    return got;
}
