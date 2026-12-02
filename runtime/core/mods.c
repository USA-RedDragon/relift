/**
 * @file mods.c
 * @brief Bundled code mods: the choice at start, the slot swap, the data
 * writes and the live switch at frame boundaries (relift/mods.h).
 */
#include "core.h"

#include <stdarg.h>

#include <relift/mods.h>
#include <relift/settings.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_on;

/** @brief The mods of rl_mods_attach, the guest layer's memory access and the game's own bytes under each data. */
static struct {
    pthread_mutex_t lock;
    const rl_mods *m;
    rl_mod_read_fn *read;
    rl_mod_write_fn *write;
    void *user;
    uint8_t **orig;
    bool on[RL_MODS_MAX];
} g_live = { .lock = PTHREAD_MUTEX_INITIALIZER };

bool rl_mod_on(uint32_t index) { return index < 64 && (__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) >> index & 1u); }

static void publish_on(const rl_mods *m, const bool *on)
{
    uint64_t mask = 0;
    for (uint32_t i = 0; i < m->count; i++)
        mask |= (uint64_t)on[i] << i;
    __atomic_store_n(&g_on, mask, __ATOMIC_RELEASE);
}

/** @brief Points every slot at its variant for on; -1 after logging when a combination has none. */
static int point(const rl_mods *m, const bool *on, bool apply)
{
    for (uint32_t f = 0; f < m->fn_count; f++) {
        const rl_mod_fn *fn = &m->fns[f];
        uint32_t mask = 0;
        for (uint32_t k = 0; k < fn->mod_count && k < 8; k++)
            if (fn->mods[k] < m->count && on[fn->mods[k]])
                mask |= 1u << k;
        if (!fn->variants[mask]) {
            rl_log(RL_LOG_ERROR, "mods", "no variant of 0x%llx for the mods on", (unsigned long long)fn->guest_addr);
            return -1;
        }
    }
    for (uint32_t f = 0; apply && f < m->fn_count; f++) {
        const rl_mod_fn *fn = &m->fns[f];
        uint32_t mask = 0;
        for (uint32_t k = 0; k < fn->mod_count && k < 8; k++)
            if (fn->mods[k] < m->count && on[fn->mods[k]])
                mask |= 1u << k;
        __atomic_store_n(fn->slot, fn->variants[mask], __ATOMIC_RELEASE);
    }
    return 0;
}

int rl_mods_choose(const rl_mods *m, bool *on)
{
    bool local[RL_MODS_MAX];
    if (!m)
        return 0;
    if (m->count > RL_MODS_MAX) {
        rl_log(RL_LOG_ERROR, "mods", "%u bundled mods; at most %u are supported", m->count, RL_MODS_MAX);
        return -1;
    }
    for (uint32_t i = 0; i < m->count; i++)
        local[i] = rl_setting_bool(m->mods[i].key);
    for (uint32_t k = 0; k < m->exclusive_count; k++) {
        uint16_t x = m->exclusive[2 * k], y = m->exclusive[2 * k + 1];
        if (x < m->count && y < m->count && local[x] && local[y]) {
            rl_log(RL_LOG_ERROR, "mods", "%s and %s are exclusive; turn one of them off", m->mods[x].key,
                   m->mods[y].key);
            return -1;
        }
    }
    if (point(m, local, true) != 0)
        return -1;
    publish_on(m, local);
    char set[256];
    size_t k = 0;
    set[0] = 0;
    for (uint32_t i = 0; i < m->count; i++) {
        if (local[i]) {
            rl_log(RL_LOG_INFO, "mods", "bundled mod %s is on", m->mods[i].key);
            int w = snprintf(set + k, sizeof set - k, "%s%s", k ? " " : "", m->mods[i].key);
            if (w > 0 && (size_t)w < sizeof set - k)
                k += (size_t)w;
        }
        if (on)
            on[i] = local[i];
    }
    rl_report_info("mods", k ? set : "none");
    return 0;
}

void rl_mods_each_data(const rl_mods *m, const bool *on, rl_mod_write_fn *write, void *user)
{
    if (!m || !on || !write)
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
    g_live.m = NULL;
}

int rl_mods_attach(const rl_mods *m, rl_mod_read_fn *read, rl_mod_write_fn *write, void *user)
{
    bool on[RL_MODS_MAX];
    if (rl_mods_choose(m, on) != 0)
        return -1;
    if (!m)
        return 0;
    pthread_mutex_lock(&g_live.lock);
    forget();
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
    memcpy(g_live.on, on, m->count * sizeof on[0]);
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
    bool want[RL_MODS_MAX];
    uint32_t changed = 0;
    for (uint32_t i = 0; i < m->count; i++) {
        want[i] = g_live.on[i];
        if (m->mods[i].live && rl_setting_bool(m->mods[i].key) != g_live.on[i]) {
            want[i] = !g_live.on[i];
            changed++;
        }
    }
    if (!changed) {
        pthread_mutex_unlock(&g_live.lock);
        return 0;
    }
    const char *refused[RL_MODS_MAX];
    uint32_t nrefused = 0;
    for (uint32_t k = 0; k < m->exclusive_count; k++) {
        uint16_t x = m->exclusive[2 * k], y = m->exclusive[2 * k + 1];
        if (x >= m->count || y >= m->count || !want[x] || !want[y])
            continue;
        uint16_t drop = g_live.on[x] ? y : g_live.on[y] ? x : y;
        rl_log(RL_LOG_WARN, "mods", "%s stays off: it is exclusive with %s, which is on", m->mods[drop].key,
               m->mods[drop == x ? y : x].key);
        want[drop] = false;
        refused[nrefused++] = m->mods[drop].key;
    }
    uint32_t switched = 0;
    if (point(m, want, false) == 0) {
        for (uint32_t i = 0; i < m->count; i++)
            if (want[i] != g_live.on[i])
                switched++;
    }
    if (switched) {
        point(m, want, true);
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
        rl_settings_set(refused[i], "false");
    return switched;
}

void rl_mods_reset(void)
{
    pthread_mutex_lock(&g_live.lock);
    forget();
    memset(g_live.on, 0, sizeof g_live.on);
    __atomic_store_n(&g_on, 0, __ATOMIC_RELEASE);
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
